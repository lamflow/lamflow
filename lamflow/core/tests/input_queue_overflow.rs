//! Comprehensive tests for ADR-046: unified forward input-queue semantics
//! (`input_queues.{packets, overflow, ports}`, Option B direct graph-input
//! enforcement, per-port heterogeneous policies, mixed fan-out reservation,
//! `batch` + `max_wait_ms` eviction/starvation, concurrency stress, per-key
//! warning throttling, `Graph::reset()`, DOT rendering, and C ABI v6 stats).

mod common;

use std::ffi::{c_char, c_void, CStr, CString};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Barrier, Condvar, Mutex, Once};
use std::thread;
use std::time::{Duration, Instant};

use lamflow::config::{GraphConfig, GraphPlan};
use lamflow::ffi::{
    lamflow_graph_free, lamflow_graph_init_from_yaml, lamflow_graph_input_queue_stats,
    lamflow_graph_new, lamflow_set_log_callback, LamFlowInputQueueStats,
};
use lamflow::packet::{fnv1a_type_id, register_type_descriptor};
use lamflow::{
    register_kernel, DotView, Graph, Kernel, KernelContract, KernelCtx, OverflowPolicy, Packet,
    Result, Timestamp,
};

const TIMEOUT: Duration = Duration::from_secs(10);

static LOG_LOCK: Mutex<()> = Mutex::new(());
static LOG_MESSAGES: Mutex<Vec<String>> = Mutex::new(Vec::new());

unsafe extern "C" fn capture_log_cb(_user: *mut c_void, _level: i32, msg: *const c_char) {
    let message = unsafe { CStr::from_ptr(msg) }
        .to_string_lossy()
        .into_owned();
    LOG_MESSAGES
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .push(message);
}

fn capture_logs<F: FnOnce()>(f: F) -> Vec<String> {
    let _guard = LOG_LOCK.lock().unwrap_or_else(|e| e.into_inner());
    LOG_MESSAGES.lock().unwrap().clear();
    lamflow_set_log_callback(Some(capture_log_cb), std::ptr::null_mut());
    let res = std::panic::catch_unwind(std::panic::AssertUnwindSafe(f));
    lamflow_set_log_callback(None, std::ptr::null_mut());
    let logs = LOG_MESSAGES.lock().unwrap().clone();
    if let Err(payload) = res {
        std::panic::resume_unwind(payload);
    }
    logs
}

#[derive(Default)]
struct GatedState {
    release_count: usize,
    in_flight: usize,
    seen: Vec<(i64, i32)>,
}

#[derive(Default)]
struct Gate {
    mu: Mutex<GatedState>,
    cv: Condvar,
}

impl Gate {
    fn new() -> Arc<Self> {
        Arc::new(Self::default())
    }

    fn allow(&self, n: usize) {
        let mut s = self.mu.lock().unwrap();
        s.release_count += n;
        self.cv.notify_all();
    }

    fn wait_in_flight(&self, n: usize) {
        let mut s = self.mu.lock().unwrap();
        let deadline = Instant::now() + TIMEOUT;
        while s.in_flight < n {
            let rem = deadline.saturating_duration_since(Instant::now());
            assert!(!rem.is_zero(), "timed out waiting for in_flight >= {n}");
            let (guard, _) = self.cv.wait_timeout(s, rem).unwrap();
            s = guard;
        }
    }

    fn seen(&self) -> Vec<(i64, i32)> {
        self.mu.lock().unwrap().seen.clone()
    }
}

static GATES: Mutex<Option<std::collections::HashMap<String, Arc<Gate>>>> = Mutex::new(None);

fn install_gate(name: &str) -> Arc<Gate> {
    let gate = Gate::new();
    let mut map = GATES.lock().unwrap();
    map.get_or_insert_with(Default::default)
        .insert(name.to_string(), Arc::clone(&gate));
    gate
}

fn get_gate(name: &str) -> Arc<Gate> {
    GATES
        .lock()
        .unwrap()
        .as_ref()
        .and_then(|m| m.get(name))
        .cloned()
        .unwrap_or_else(|| panic!("gate `{name}` not installed"))
}

#[derive(Default)]
struct GatedConsumer {
    gate_name: String,
    hold_before_read: bool,
}

impl Kernel for GatedConsumer {
    fn get_contract(contract: &mut KernelContract) {
        contract.input_any(0);
    }

    fn initialize(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        self.gate_name = ctx.option_str("gate", "default").to_string();
        self.hold_before_read = ctx.option_bool("hold", true);
        Ok(())
    }

    fn process(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        let gate = get_gate(&self.gate_name);
        let pkt = ctx.input(0).ok_or_else(|| ctx.fail("missing input"))?;
        let ts = pkt.timestamp().0;
        let val = pkt.get::<i32>().copied().unwrap_or(-1);
        if self.hold_before_read {
            let mut s = gate.mu.lock().unwrap();
            s.in_flight += 1;
            gate.cv.notify_all();
            let deadline = Instant::now() + TIMEOUT;
            while s.release_count == 0 {
                let rem = deadline.saturating_duration_since(Instant::now());
                if rem.is_zero() {
                    break;
                }
                let (g, _) = gate.cv.wait_timeout(s, rem).unwrap();
                s = g;
            }
            if s.release_count > 0 {
                s.release_count -= 1;
            }
            s.in_flight -= 1;
            s.seen.push((ts, val));
            gate.cv.notify_all();
        } else {
            let mut s = gate.mu.lock().unwrap();
            s.seen.push((ts, val));
            gate.cv.notify_all();
        }
        Ok(())
    }
}

#[derive(Default)]
struct BurstProducer;

impl Kernel for BurstProducer {
    fn get_contract(contract: &mut KernelContract) {
        contract.input_any(0);
        contract.output_any(0);
    }

    fn process(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        let count = ctx.option_i64("burst", 1) as usize;
        let base_ts = ctx.input(0).map(|p| p.timestamp().0).unwrap_or(0);
        let base_val = ctx
            .input(0)
            .and_then(|p| p.get::<i32>().copied())
            .unwrap_or(0);
        for i in 0..count {
            ctx.emit(
                0,
                Packet::new(base_val + i as i32).at(Timestamp(base_ts + i as i64)),
            )?;
        }
        Ok(())
    }
}

#[derive(Default)]
struct GatedBurstProducer {
    gate_name: String,
    burst: usize,
}

impl Kernel for GatedBurstProducer {
    fn get_contract(contract: &mut KernelContract) {
        contract.input_any(0);
        contract.output_any(0);
    }

    fn initialize(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        self.gate_name = ctx.option_str("gate", "default").to_string();
        self.burst = ctx.option_i64("burst", 4).max(1) as usize;
        Ok(())
    }

    fn process(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        let gate = get_gate(&self.gate_name);
        let base_ts = ctx.input(0).map(|p| p.timestamp().0).unwrap_or(0);
        let base_val = ctx
            .input(0)
            .and_then(|p| p.get::<i32>().copied())
            .unwrap_or(0);
        {
            let mut s = gate.mu.lock().unwrap();
            s.in_flight += 1;
            gate.cv.notify_all();
            let deadline = Instant::now() + TIMEOUT;
            while s.release_count == 0 {
                let rem = deadline.saturating_duration_since(Instant::now());
                if rem.is_zero() {
                    break;
                }
                let (g, _) = gate.cv.wait_timeout(s, rem).unwrap();
                s = g;
            }
            if s.release_count > 0 {
                s.release_count -= 1;
            }
            s.in_flight -= 1;
            gate.cv.notify_all();
        }
        for i in 0..self.burst {
            ctx.emit(
                0,
                Packet::new(base_val + i as i32).at(Timestamp(base_ts + i as i64)),
            )?;
        }
        Ok(())
    }
}

#[derive(Default)]
struct TwoInputRecord;

impl Kernel for TwoInputRecord {
    fn get_contract(contract: &mut KernelContract) {
        contract.input_any(0);
        contract.input_any(1);
        contract.output_any(0);
    }

    fn process(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        let a = ctx
            .input(0)
            .and_then(|p| p.get::<i32>().copied())
            .unwrap_or(-1);
        let b = ctx
            .input(1)
            .and_then(|p| p.get::<i32>().copied())
            .unwrap_or(-1);
        ctx.emit(0, Packet::new((a, b)).at(ctx.input_timestamp()))
    }
}

#[derive(Default)]
struct ThreeInputRecord;

impl Kernel for ThreeInputRecord {
    fn get_contract(contract: &mut KernelContract) {
        contract.input_any(0);
        contract.input_any(1);
        contract.input_any(2);
        contract.output_any(0);
    }

    fn process(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        let a = ctx
            .input(0)
            .and_then(|p| p.get::<i32>().copied())
            .unwrap_or(-1);
        let b = ctx
            .input(1)
            .and_then(|p| p.get::<i32>().copied())
            .unwrap_or(-1);
        let c = ctx
            .input(2)
            .and_then(|p| p.get::<i32>().copied())
            .unwrap_or(-1);
        ctx.emit(0, Packet::new((a, b, c)).at(ctx.input_timestamp()))
    }
}

#[derive(Default)]
struct BatchRecordKernel;

impl Kernel for BatchRecordKernel {
    fn get_contract(contract: &mut KernelContract) {
        contract.input_any(0);
        contract.output_any(0);
    }

    fn process(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        let mut vals = Vec::new();
        for k in 0..ctx.input_count(0) {
            if let Some(v) = ctx.input_at(0, k).and_then(|p| p.get::<i32>().copied()) {
                vals.push(v);
            }
        }
        ctx.emit(0, Packet::new(vals).at(ctx.input_timestamp()))
    }
}

#[derive(Default)]
struct TwoInputBatchRecordKernel;

impl Kernel for TwoInputBatchRecordKernel {
    fn get_contract(contract: &mut KernelContract) {
        contract.input_any(0);
        contract.input_any(1);
        contract.output_any(0);
    }

    fn process(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        let mut a = Vec::new();
        for k in 0..ctx.input_count(0) {
            if let Some(v) = ctx.input_at(0, k).and_then(|p| p.get::<i32>().copied()) {
                a.push(v);
            }
        }
        let mut b = Vec::new();
        for k in 0..ctx.input_count(1) {
            if let Some(v) = ctx.input_at(1, k).and_then(|p| p.get::<i32>().copied()) {
                b.push(v);
            }
        }
        ctx.emit(0, Packet::new((a, b)).at(ctx.input_timestamp()))
    }
}

#[derive(Default)]
struct ZeroInputSource;

impl Kernel for ZeroInputSource {
    fn get_contract(contract: &mut KernelContract) {
        contract.output_any(0);
    }

    fn process(&mut self, _ctx: &mut KernelCtx) -> Result<()> {
        Ok(())
    }
}

#[derive(Default)]
struct FeedbackOnlyKernel;

impl Kernel for FeedbackOnlyKernel {
    fn get_contract(contract: &mut KernelContract) {
        contract.input_any(0);
        contract.output_any(0);
    }

    fn process(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        ctx.forward(0, 0)
    }
}

#[derive(Default)]
struct StickyTwoInputKernel;

impl Kernel for StickyTwoInputKernel {
    fn get_contract(contract: &mut KernelContract) {
        contract.input_any(0);
        contract.input_any(1);
        contract.output_any(0);
    }

    fn process(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        ctx.forward(0, 0)
    }
}

#[derive(Default)]
struct DelayRecordSink;

impl Kernel for DelayRecordSink {
    fn get_contract(contract: &mut KernelContract) {
        contract.input_any(0);
    }

    fn process(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        let delay_us = ctx.option_i64("delay_us", 0) as u64;
        if delay_us > 0 {
            thread::sleep(Duration::from_micros(delay_us));
        }
        let name = ctx.node_name().to_string();
        ctx.counter_add(&format!("{name}.seen"), 1);
        Ok(())
    }
}

#[derive(Default)]
struct BoundOnlySkipZero;

impl Kernel for BoundOnlySkipZero {
    fn get_contract(contract: &mut KernelContract) {
        contract.input_any(0);
        contract.output_any(0);
    }

    fn process(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        let ts = ctx.input_timestamp();
        if ts == Timestamp(0) {
            ctx.set_next_bound(0, ts.next_allowed_in_stream())
        } else {
            ctx.forward(0, 0)
        }
    }
}

#[derive(Default)]
struct RefCountRecordKernel;

impl Kernel for RefCountRecordKernel {
    fn get_contract(contract: &mut KernelContract) {
        contract.input_any(0);
        contract.input_any(1);
        contract.output_any(0);
    }

    fn process(&mut self, ctx: &mut KernelCtx) -> Result<()> {
        let pkt = ctx.take_input(0);
        let rc = pkt.ref_count();
        ctx.emit(0, Packet::new(rc).at(ctx.input_timestamp()))
    }
}

fn init() {
    static ONCE: Once = Once::new();
    ONCE.call_once(|| {
        common::register_test_kernels();
        register_kernel::<GatedConsumer>("Adr046GatedConsumer").unwrap();
        register_kernel::<BurstProducer>("Adr046BurstProducer").unwrap();
        register_kernel::<TwoInputRecord>("Adr046TwoInputRecord").unwrap();
        register_kernel::<ThreeInputRecord>("Adr046ThreeInputRecord").unwrap();
        register_kernel::<BatchRecordKernel>("Adr046BatchRecord").unwrap();
        register_kernel::<TwoInputBatchRecordKernel>("Adr046TwoInputBatchRecord").unwrap();
        register_kernel::<ZeroInputSource>("Adr046ZeroInputSource").unwrap();
        register_kernel::<FeedbackOnlyKernel>("Adr046FeedbackOnly").unwrap();
        register_kernel::<StickyTwoInputKernel>("Adr046StickyTwoInput").unwrap();
        register_kernel::<DelayRecordSink>("Adr046DelayRecordSink").unwrap();
        register_kernel::<BoundOnlySkipZero>("Adr046BoundOnlySkipZero").unwrap();
        register_kernel::<RefCountRecordKernel>("Adr046RefCountRecord").unwrap();
        register_kernel::<GatedBurstProducer>("Adr046GatedBurstProducer").unwrap();
        register_type_descriptor(
            fnv1a_type_id("lamflow.test.Adr046NoClonePayload"),
            "lamflow.test.Adr046NoClonePayload",
            8,
            8,
        )
        .unwrap();
    });
}

fn build_plan(yaml: &str) -> Result<GraphPlan> {
    init();
    let cfg = GraphConfig::from_yaml(yaml)?;
    GraphPlan::build(cfg)
}

#[test]
fn preflight_rejects_fixed_size_and_non_batch_policy_capacity() {
    init();

    let err = build_plan(
        r#"
nodes:
  - name: p
    kernel: PassThrough
    input_ports: [in]
    output_ports: [out]
    input_policy: { type: fixed_size, capacity: 2 }
input_ports: [in]
output_ports: [out]
"#,
    )
    .unwrap_err()
    .to_string();
    assert!(
        err.contains("unknown input_policy `fixed_size`") && err.contains("input_queues"),
        "unexpected error: {err}"
    );

    for (policy, extra) in [
        ("sync", ""),
        ("immediate", ""),
        ("sync_set", ", sets: [[in]]"),
    ] {
        let yaml = format!(
            r#"
nodes:
  - name: p
    kernel: PassThrough
    input_ports: [in]
    output_ports: [out]
    input_policy: {{ type: {policy}, capacity: 2{extra} }}
input_ports: [in]
output_ports: [out]
"#
        );
        let err = build_plan(&yaml).unwrap_err().to_string();
        assert!(
            err.contains("input_policy.capacity") && err.contains("batch"),
            "policy={policy} should reject non-zero capacity, got: {err}"
        );
    }

    // batch with capacity > 0 remains valid
    build_plan(
        r#"
nodes:
  - name: b
    kernel: Adr046BatchRecord
    input_ports: [in]
    output_ports: [out]
    input_policy: { type: batch, capacity: 4, max_wait_ms: 10 }
input_ports: [in]
output_ports: [out]
"#,
    )
    .expect("batch policy capacity must remain valid");
}

#[test]
fn preflight_enforces_overflow_truth_table_and_independent_inheritance() {
    init();

    // 1. (0, drop_oldest | drop_newest | latest) rejected
    for overflow in ["drop_oldest", "drop_newest", "latest"] {
        let yaml = format!(
            r#"
nodes:
  - name: p
    kernel: PassThrough
    input_ports: [in]
    output_ports: [out]
    input_queues: {{ packets: 0, overflow: {overflow} }}
input_ports: [in]
output_ports: [out]
"#
        );
        let err = build_plan(&yaml).unwrap_err().to_string();
        assert!(
            err.contains(overflow),
            "expected {overflow} error with packets=0, got: {err}"
        );
    }

    // 2. latest with packets != 1 rejected (including 2, and inheriting packets: 4 from node)
    let err = build_plan(
        r#"
nodes:
  - name: p
    kernel: PassThrough
    input_ports: [in]
    output_ports: [out]
    input_queues: { packets: 2, overflow: latest }
input_ports: [in]
output_ports: [out]
"#,
    )
    .unwrap_err()
    .to_string();
    assert!(err.contains("packets: 1"), "unexpected error: {err}");

    let err = build_plan(
        r#"
nodes:
  - name: p
    kernel: Adr046TwoInputRecord
    input_ports: [a, b]
    output_ports: [out]
    input_queues:
      packets: 4
      overflow: drop_oldest
      ports:
        a: { overflow: latest }
input_ports: [a, b]
output_ports: [out]
"#,
    )
    .unwrap_err()
    .to_string();
    assert!(
        err.contains("latest") && err.contains("packets: 1"),
        "inheriting packets=4 with port overflow=latest must fail, got: {err}"
    );

    // 3. Independent inheritance traps:
    // node lossy + port { packets: 0 } -> inherits lossy -> (0, drop_oldest) INVALID
    let err = build_plan(
        r#"
nodes:
  - name: p
    kernel: Adr046TwoInputRecord
    input_ports: [a, b]
    output_ports: [out]
    input_queues:
      packets: 4
      overflow: drop_oldest
      ports:
        a: { packets: 0 }
input_ports: [a, b]
output_ports: [out]
"#,
    )
    .unwrap_err()
    .to_string();
    assert!(err.contains("drop_oldest"), "unexpected error: {err}");

    // node lossy + port { packets: 0, overflow: block } -> VALID unbounded lossless port!
    let graph = Graph::from_yaml(
        r#"
nodes:
  - name: p
    kernel: Adr046TwoInputRecord
    input_ports: [a, b]
    output_ports: [out]
    input_queues:
      packets: 4
      overflow: drop_oldest
      ports:
        a: { packets: 0, overflow: block }
input_ports: [a, b]
output_ports: [out]
"#,
    )
    .expect("explicit (0, block) port override under lossy node default must be valid");
    let qa = graph.input_queue_stats(0, 0).unwrap();
    let qb = graph.input_queue_stats(0, 1).unwrap();
    assert_eq!(qa.packet_capacity, None);
    assert_eq!(qa.overflow, OverflowPolicy::Block);
    assert_eq!(qb.packet_capacity, Some(4));
    assert_eq!(qb.overflow, OverflowPolicy::DropOldest);

    // node unbounded + port { overflow: drop_newest } -> inherits packets: 0 -> INVALID
    let err = build_plan(
        r#"
nodes:
  - name: p
    kernel: PassThrough
    input_ports: [in]
    output_ports: [out]
    input_queues:
      ports:
        in: { overflow: drop_newest }
input_ports: [in]
output_ports: [out]
"#,
    )
    .unwrap_err()
    .to_string();
    assert!(err.contains("drop_newest"), "unexpected error: {err}");

    // 4. Option B: direct graph-input bounded overflow: block is REJECTED,
    // while internal bounded block and graph-input lossy policies are ACCEPTED.
    let err = build_plan(
        r#"
nodes:
  - name: p
    kernel: PassThrough
    input_ports: [in]
    output_ports: [out]
    input_queues: { packets: 2 }
input_ports: [in]
output_ports: [out]
"#,
    )
    .unwrap_err()
    .to_string();
    assert!(
        err.contains("direct graph-input") && err.contains("overflow: block"),
        "expected Option B rejection, got: {err}"
    );

    // Subgraph whose inner consumer has bounded block exposed to top-level graph input -> REJECTED!
    let err = build_plan(
        r#"
subgraphs:
  inner:
    input_ports: [x]
    output_ports: [y]
    nodes:
      - name: n
        kernel: PassThrough
        input_ports: [x]
        output_ports: [y]
        input_queues: { packets: 2, overflow: block }
nodes:
  - name: sub
    type: inner
    input_ports: [x]
    output_ports: [y]
input_ports: [x]
output_ports: [y]
"#,
    )
    .unwrap_err()
    .to_string();
    assert!(
        err.contains("direct graph-input"),
        "subgraph bounded block on direct graph input must fail, got: {err}"
    );

    // Same subgraph fed by an internal upstream node -> ACCEPTED!
    build_plan(
        r#"
subgraphs:
  inner:
    input_ports: [x]
    output_ports: [y]
    nodes:
      - name: n
        kernel: PassThrough
        input_ports: [x]
        output_ports: [y]
        input_queues: { packets: 2, overflow: block }
nodes:
  - name: src
    kernel: PassThrough
    input_ports: [in]
    output_ports: [mid]
  - name: sub
    type: inner
    input_ports: [mid]
    output_ports: [out]
input_ports: [in]
output_ports: [out]
"#,
    )
    .expect("subgraph bounded block on internal edge must be accepted");

    // Direct graph-input lossy policies are ACCEPTED
    for (packets, overflow) in [(2, "drop_oldest"), (2, "drop_newest"), (1, "latest")] {
        let yaml = format!(
            r#"
nodes:
  - name: p
    kernel: PassThrough
    input_ports: [in]
    output_ports: [out]
    input_queues: {{ packets: {packets}, overflow: {overflow} }}
input_ports: [in]
output_ports: [out]
"#
        );
        build_plan(&yaml)
            .unwrap_or_else(|e| panic!("graph-input ({packets}, {overflow}) failed: {e}"));
    }
}

#[test]
fn preflight_rejects_zero_forward_inputs_special_inputs_block_stages_and_subgraph_instances() {
    init();

    // 1. Source node (zero forward inputs) with non-default input_queues
    let err = build_plan(
        r#"
nodes:
  - name: src
    kernel: Adr046ZeroInputSource
    output_ports: [out]
    input_queues: { packets: 2, overflow: drop_oldest }
output_ports: [out]
"#,
    )
    .unwrap_err()
    .to_string();
    assert!(
        err.contains("at least one ordinary forward input port"),
        "unexpected error: {err}"
    );

    // 2. Explicit port entry on back_edges (even empty `{}` or `packets: 0`)
    for entry in [
        "{}",
        "{ packets: 0 }",
        "{ overflow: block }",
        "{ packets: 1, overflow: latest }",
    ] {
        let yaml = format!(
            r#"
nodes:
  - name: n
    kernel: Adr046TwoInputRecord
    input_ports: [in, fb]
    output_ports: [fb]
    back_edges: [fb]
    input_queues:
      ports:
        fb: {entry}
input_ports: [in]
output_ports: [fb]
"#
        );
        let err = build_plan(&yaml).unwrap_err().to_string();
        assert!(
            err.contains("back-edge"),
            "explicit back_edges port entry `{entry}` must be rejected, got: {err}"
        );
    }

    // 3. Explicit port entry on sticky_inputs (even empty `{}`)
    for entry in ["{}", "{ packets: 0 }", "{ packets: 1, overflow: latest }"] {
        let yaml = format!(
            r#"
nodes:
  - name: n
    kernel: Adr046StickyTwoInput
    input_ports: [in, cfg]
    output_ports: [out]
    sticky_inputs: [cfg]
    input_queues:
      ports:
        cfg: {entry}
input_ports: [in, cfg]
output_ports: [out]
"#
        );
        let err = build_plan(&yaml).unwrap_err().to_string();
        assert!(
            err.contains("sticky input"),
            "explicit sticky_inputs port entry `{entry}` must be rejected, got: {err}"
        );
    }

    // 4. Node whose ONLY input is a back-edge cannot set non-default input_queues
    let err = build_plan(
        r#"
nodes:
  - name: n
    kernel: Adr046FeedbackOnly
    input_ports: [fb]
    output_ports: [fb]
    back_edges: [fb]
    input_queues: { packets: 1, overflow: latest }
output_ports: [fb]
"#,
    )
    .unwrap_err()
    .to_string();
    assert!(
        err.contains("at least one ordinary forward input port")
            || err.contains("every input port is a back_edge"),
        "back_edge-only node with non-default input_queues must fail, got: {err}"
    );

    // 5. Inline block stage with non-default input_queues (overflow != block or packets > 0)
    for iq in [
        "{ packets: 1, overflow: latest }",
        "{ overflow: drop_oldest }",
        "{ packets: 2 }",
    ] {
        let yaml = format!(
            r#"
nodes:
  - name: blk
    input_ports: [in]
    output_ports: [out]
    block:
      - name: s1
        kernel: PassThrough
        input_ports: [in]
        output_ports: [out]
        input_queues: {iq}
input_ports: [in]
output_ports: [out]
"#
        );
        let err = build_plan(&yaml).unwrap_err().to_string();
        assert!(
            err.contains("block") && err.contains("queue"),
            "block stage non-default input_queues `{iq}` must fail, got: {err}"
        );
    }

    // 6. Subgraph instance node with non-default input_queues
    let err = build_plan(
        r#"
subgraphs:
  inner:
    input_ports: [in]
    output_ports: [out]
    nodes:
      - name: n
        kernel: PassThrough
        input_ports: [in]
        output_ports: [out]
nodes:
  - name: sub
    type: inner
    input_ports: [in]
    output_ports: [out]
    input_queues: { packets: 2, overflow: drop_oldest }
input_ports: [in]
output_ports: [out]
"#,
    )
    .unwrap_err()
    .to_string();
    assert!(
        err.contains("subgraph instance") && err.contains("input_queues"),
        "subgraph instance non-default input_queues must fail, got: {err}"
    );
}

#[test]
fn preflight_batch_capacity_rules_apply_to_all_overflow_policies() {
    init();

    // Single-input batch hard error for block (internal), drop_oldest, drop_newest, latest
    for (packets, overflow) in [
        (2, "block"),
        (2, "drop_oldest"),
        (2, "drop_newest"),
        (1, "latest"),
    ] {
        let yaml = format!(
            r#"
nodes:
  - name: src
    kernel: PassThrough
    input_ports: [in]
    output_ports: [mid]
  - name: b
    kernel: Adr046BatchRecord
    input_ports: [mid]
    output_ports: [out]
    input_policy: {{ type: batch, capacity: 4 }}
    input_queues: {{ packets: {packets}, overflow: {overflow} }}
input_ports: [in]
output_ports: [out]
"#
        );
        let err = build_plan(&yaml).unwrap_err().to_string();
        assert!(
            err.contains("batch size 4 exceeds effective input queue capacity")
                && !err.contains("lossless"),
            "single-input batch ({packets}, {overflow}) must hard-error with updated wording, got: {err}"
        );
    }

    // Multi-input batch warning for ALL overflow policies
    for (packets, overflow) in [
        (2, "block"),
        (2, "drop_oldest"),
        (2, "drop_newest"),
        (1, "latest"),
    ] {
        let yaml = format!(
            r#"
nodes:
  - name: src_a
    kernel: PassThrough
    input_ports: [in_a]
    output_ports: [a]
  - name: src_b
    kernel: PassThrough
    input_ports: [in_b]
    output_ports: [b]
  - name: b
    kernel: Adr046TwoInputBatchRecord
    input_ports: [a, b]
    output_ports: [out]
    input_policy: {{ type: batch, capacity: 4 }}
    input_queues:
      ports:
        a: {{ packets: {packets}, overflow: {overflow} }}
input_ports: [in_a, in_b]
output_ports: [out]
"#
        );
        let plan = build_plan(&yaml).unwrap();
        let diags = plan.diagnostics();
        let w = diags
            .iter()
            .find(|d| d.code == "batch_queue_capacity_below_batch_size")
            .unwrap_or_else(|| panic!("missing batch warning for ({packets}, {overflow})"));
        assert!(
            !w.message.contains("lossless") && w.message.contains("effective input queue capacity"),
            "unexpected warning message: {}",
            w.message
        );
    }
}

#[test]
fn drop_oldest_keeps_newest_and_tracks_per_port_counters() {
    init();
    let gate = install_gate("drop_oldest_burst");
    let graph = Graph::from_yaml(
        r#"
executors:
  - { name: p_exec, type: ThreadPoolExecutor, num_threads: 1 }
  - { name: c_exec, type: ThreadPoolExecutor, num_threads: 1 }
nodes:
  - name: prod
    kernel: Adr046BurstProducer
    executor: p_exec
    input_ports: [in]
    output_ports: [mid]
    options: { burst: 5 }
  - name: cons
    kernel: Adr046GatedConsumer
    executor: c_exec
    input_ports: [mid]
    output_ports: []
    options: { gate: drop_oldest_burst, hold: true }
    input_queues: { packets: 2, overflow: drop_oldest }
input_ports: [in]
"#,
    )
    .unwrap();
    graph.start().unwrap();

    let input = graph.input("in").unwrap();
    input.send(Packet::new(0i32).at(Timestamp(0))).unwrap();
    gate.wait_in_flight(1);

    // Consumer is blocked inside process(). Send burst 2 (ts 10..=14, values 10..=14):
    // exceeds capacity 2 without error, keeping ONLY the newest 2 packets (13, 14)!
    input.send(Packet::new(10i32).at(Timestamp(10))).unwrap();

    let deadline = Instant::now() + TIMEOUT;
    loop {
        let stats = graph.input_queue_stats(1, 0).unwrap();
        if stats.dropped_oldest >= 5 && stats.queued_packets == 2 {
            assert_eq!(stats.overflow, OverflowPolicy::DropOldest);
            assert_eq!(stats.dropped_newest, 0);
            assert_eq!(stats.dropped_latest, 0);
            assert_eq!(stats.dropped_packets, stats.dropped_oldest);
            break;
        }
        assert!(
            Instant::now() < deadline,
            "timed out waiting for burst 2 drops: {stats:?}"
        );
        thread::sleep(Duration::from_millis(5));
    }

    gate.allow(10);
    graph.close_all_inputs();
    graph.wait_done_timeout(TIMEOUT).unwrap();

    let seen = gate.seen();
    assert!(
        seen.ends_with(&[(13, 13), (14, 14)]),
        "drop_oldest must retain the newest 2 packets (13, 14), got {seen:?}"
    );
    let final_stats = graph.input_queue_stats(1, 0).unwrap();
    assert_eq!(
        seen.len() as u64 + final_stats.dropped_oldest,
        10,
        "processed + dropped must equal total sent (10)"
    );
    assert_eq!(graph.dropped_count("mid"), Some(final_stats.dropped_oldest));
}

#[test]
fn drop_newest_keeps_oldest_advances_bound_and_avoids_non_final_fanout_clone() {
    init();

    // Part A: drop_newest keeps oldest prefix on partial burst, rejects suffix,
    // AND advances bound so a 2-input sync node does NOT stall when later timestamps arrive on port b!
    let graph = Graph::from_yaml(
        r#"
executors:
  - { name: host, type: DelegatingExecutor }
nodes:
  - name: prod
    kernel: Adr046BurstProducer
    executor: host
    input_ports: [in_a]
    output_ports: [a]
    options: { burst: 4 }
  - name: join
    kernel: Adr046TwoInputRecord
    executor: host
    input_ports: [a, b]
    output_ports: [out]
    input_queues:
      ports:
        a: { packets: 2, overflow: drop_newest }
input_ports: [in_a, b]
output_ports: [out]
"#,
    )
    .unwrap();
    let seen = Arc::new(Mutex::new(Vec::<(i64, i32, i32)>::new()));
    let seen_cb = Arc::clone(&seen);
    graph
        .observe("out", move |pkt| {
            let &(a, b) = pkt.get::<(i32, i32)>().unwrap();
            seen_cb.lock().unwrap().push((pkt.timestamp().0, a, b));
        })
        .unwrap();
    graph.start().unwrap();

    // Emit burst [0, 1, 2, 3] into port `a` (capacity 2, drop_newest):
    // keeps [0, 1], rejects [2, 3], AND advances `a` bound to Timestamp(4)!
    graph
        .input("in_a")
        .unwrap()
        .send(Packet::new(0i32).at(Timestamp(0)))
        .unwrap();
    while graph.pump_step() {}

    let stats_a = graph.input_queue_stats(1, 0).unwrap();
    assert_eq!(stats_a.overflow, OverflowPolicy::DropNewest);
    assert_eq!(stats_a.queued_packets, 2);
    assert_eq!(stats_a.dropped_newest, 2);
    assert_eq!(stats_a.dropped_oldest, 0);
    assert_eq!(stats_a.dropped_latest, 0);
    assert_eq!(stats_a.dropped_packets, 2);

    // Send b at ts=0, ts=1 (aligns with kept [0, 1]) and ts=3 (does NOT exist on `a`,
    // because ts=3 was rejected by drop_newest — `join` must NOT stall on ts=3 because
    // `a`'s bound advanced past ts=3!). Then send aligned ts=10 on both.
    let in_b = graph.input("b").unwrap();
    in_b.send(Packet::new(100i32).at(Timestamp(0))).unwrap();
    in_b.send(Packet::new(101i32).at(Timestamp(1))).unwrap();
    in_b.send(Packet::new(103i32).at(Timestamp(3))).unwrap();
    while graph.pump_step() {}

    // Now send ts=10 on both (prod emits 10..13 -> keeps 10, 11, drops 12, 13)
    graph
        .input("in_a")
        .unwrap()
        .send(Packet::new(10i32).at(Timestamp(10)))
        .unwrap();
    in_b.send(Packet::new(110i32).at(Timestamp(10))).unwrap();

    graph.close_all_inputs();
    while graph.pump_step() {}
    graph.wait_done_timeout(TIMEOUT).unwrap();

    // Because drop_newest advanced `a`'s bound past rejected ts=2,3, `sync` fires
    // ts=3 with (a=-1, b=103) without stalling, then aligns ts=10 with (a=10, b=110).
    assert_eq!(
        *seen.lock().unwrap(),
        vec![
            (0, 0, 100),
            (1, 1, 101),
            (3, -1, 103),
            (10, 10, 110),
            (11, 11, -1)
        ],
        "drop_newest must keep oldest packets and advance bound past rejected ts=2,3"
    );

    // Part B: Non-final fan-out recipient using drop_newest does NOT clone rejected packets.
    static LIVE_COUNT: AtomicUsize = AtomicUsize::new(0);
    unsafe extern "C" fn drop_counted(ptr: *mut c_void) {
        LIVE_COUNT.fetch_sub(1, Ordering::SeqCst);
        drop(unsafe { Box::from_raw(ptr as *mut u64) });
    }
    let make_foreign = |v: u64| -> Packet {
        LIVE_COUNT.fetch_add(1, Ordering::SeqCst);
        unsafe {
            Packet::from_foreign(
                Box::into_raw(Box::new(v)) as *mut c_void,
                fnv1a_type_id("lamflow.test.Adr046NoClonePayload"),
                Some(drop_counted),
            )
        }
    };

    let fanout = Graph::from_yaml(
        r#"
executors:
  - { name: host, type: DelegatingExecutor }
nodes:
  - name: c_drop
    kernel: Adr046RefCountRecord
    executor: host
    input_ports: [in, gate]
    output_ports: [out_drop]
    input_queues:
      ports:
        in: { packets: 1, overflow: drop_newest }
  - name: c_keep
    kernel: Adr046RefCountRecord
    executor: host
    input_ports: [in, gate]
    output_ports: [out_keep]
input_ports: [in, gate]
output_ports: [out_drop, out_keep]
"#,
    )
    .unwrap();
    let keep_rc = Arc::new(Mutex::new(Vec::<(i64, usize)>::new()));
    let keep_rc_cb = Arc::clone(&keep_rc);
    fanout
        .observe("out_keep", move |pkt| {
            keep_rc_cb
                .lock()
                .unwrap()
                .push((pkt.timestamp().0, *pkt.get::<usize>().unwrap()));
        })
        .unwrap();
    fanout.start().unwrap();

    fanout
        .input("in")
        .unwrap()
        .send(make_foreign(0).at(Timestamp(0)))
        .unwrap();
    // c_drop is now full (1/1). Send p1: c_drop (non-final) rejects without cloning;
    // c_keep (final) receives the sole reference (ref_count == 1).
    fanout
        .input("in")
        .unwrap()
        .send(make_foreign(1).at(Timestamp(1)))
        .unwrap();

    assert_eq!(fanout.input_queue_stats(0, 0).unwrap().queued_packets, 1);
    assert_eq!(fanout.input_queue_stats(0, 0).unwrap().dropped_newest, 1);
    assert_eq!(fanout.input_queue_stats(1, 0).unwrap().queued_packets, 2);
    assert_eq!(fanout.input_queue_stats(1, 0).unwrap().dropped_newest, 0);

    // Trigger c_keep at ts=0 (shared with c_drop -> ref_count >= 1) and ts=1 (unique -> ref_count == 1)
    fanout
        .input("gate")
        .unwrap()
        .send(Packet::new(0i32).at(Timestamp(0)))
        .unwrap();
    fanout
        .input("gate")
        .unwrap()
        .send(Packet::new(1i32).at(Timestamp(1)))
        .unwrap();
    fanout.close_all_inputs();
    while fanout.pump_step() {}
    fanout.wait_done_timeout(TIMEOUT).unwrap();

    let rcs = keep_rc.lock().unwrap().clone();
    assert_eq!(
        rcs.iter().find(|(ts, _)| *ts == 1).map(|(_, rc)| *rc),
        Some(1),
        "p1 rejected by non-final drop_newest sibling must arrive uniquely owned at c_keep: {rcs:?}"
    );
    assert_eq!(
        LIVE_COUNT.load(Ordering::SeqCst),
        0,
        "no leaked foreign payloads"
    );
}

#[test]
fn latest_keeps_only_newest_packet_and_tracks_dropped_latest() {
    init();
    let graph = Graph::from_yaml(
        r#"
executors:
  - { name: host, type: DelegatingExecutor }
nodes:
  - name: join
    kernel: Adr046TwoInputRecord
    executor: host
    input_ports: [a, b]
    output_ports: [out]
    input_queues:
      ports:
        a: { packets: 1, overflow: latest }
input_ports: [a, b]
output_ports: [out]
"#,
    )
    .unwrap();
    let seen = Arc::new(Mutex::new(Vec::<(i64, i32, i32)>::new()));
    let seen_cb = Arc::clone(&seen);
    graph
        .observe("out", move |pkt| {
            let &(a, b) = pkt.get::<(i32, i32)>().unwrap();
            seen_cb.lock().unwrap().push((pkt.timestamp().0, a, b));
        })
        .unwrap();
    graph.start().unwrap();

    let in_a = graph.input("a").unwrap();
    for i in 0..5 {
        in_a.send(Packet::new(i).at(Timestamp(i as i64))).unwrap();
    }
    let stats_a = graph.input_queue_stats(0, 0).unwrap();
    assert_eq!(stats_a.overflow, OverflowPolicy::Latest);
    assert_eq!(stats_a.packet_capacity, Some(1));
    assert_eq!(stats_a.queued_packets, 1);
    assert_eq!(stats_a.dropped_latest, 4);
    assert_eq!(stats_a.dropped_oldest, 0);
    assert_eq!(stats_a.dropped_newest, 0);
    assert_eq!(stats_a.dropped_packets, 4);

    graph
        .input("b")
        .unwrap()
        .send(Packet::new(40i32).at(Timestamp(4)))
        .unwrap();
    graph.close_all_inputs();
    while graph.pump_step() {}
    graph.wait_done_timeout(TIMEOUT).unwrap();
    assert_eq!(*seen.lock().unwrap(), vec![(4, 4, 40)]);
}

#[test]
fn per_port_heterogeneous_policies_on_single_multi_input_node() {
    init();
    let graph = Graph::from_yaml(
        r#"
executors:
  - { name: host, type: DelegatingExecutor }
nodes:
  - name: src_a
    kernel: PassThrough
    executor: host
    input_ports: [in_a]
    output_ports: [a]
  - name: join
    kernel: Adr046ThreeInputRecord
    executor: host
    input_ports: [a, b, c]
    output_ports: [out]
    input_queues:
      ports:
        a: { packets: 2, overflow: block }
        b: { packets: 1, overflow: latest }
        c: { packets: 2, overflow: drop_newest }
input_ports: [in_a, b, c]
output_ports: [out]
"#,
    )
    .unwrap();
    let seen = Arc::new(Mutex::new(Vec::<(i64, i32, i32, i32)>::new()));
    let seen_cb = Arc::clone(&seen);
    graph
        .observe("out", move |pkt| {
            let &(a, b, c) = pkt.get::<(i32, i32, i32)>().unwrap();
            seen_cb.lock().unwrap().push((pkt.timestamp().0, a, b, c));
        })
        .unwrap();
    graph.start().unwrap();

    // Queue 2 packets on a (block, fits within 2)
    graph
        .input("in_a")
        .unwrap()
        .send(Packet::new(10i32).at(Timestamp(0)))
        .unwrap();
    graph
        .input("in_a")
        .unwrap()
        .send(Packet::new(11i32).at(Timestamp(1)))
        .unwrap();
    while graph.pump_step() {}

    // Queue 2 packets on b (latest -> keeps only ts=1, drops ts=0)
    graph
        .input("b")
        .unwrap()
        .send(Packet::new(20i32).at(Timestamp(0)))
        .unwrap();
    graph
        .input("b")
        .unwrap()
        .send(Packet::new(21i32).at(Timestamp(1)))
        .unwrap();

    // Send c@0 -> immediately claimed (ADR #30 pop-at-claim) into delegated task for ts=0.
    // Then c@1 and c@2 fill c's 2-packet queue (while ts=0 is in-flight, max_in_flight=1),
    // so c@3 is rejected by drop_newest!
    graph
        .input("c")
        .unwrap()
        .send(Packet::new(30i32).at(Timestamp(0)))
        .unwrap();
    graph
        .input("c")
        .unwrap()
        .send(Packet::new(31i32).at(Timestamp(1)))
        .unwrap();
    graph
        .input("c")
        .unwrap()
        .send(Packet::new(32i32).at(Timestamp(2)))
        .unwrap();
    graph
        .input("c")
        .unwrap()
        .send(Packet::new(33i32).at(Timestamp(3)))
        .unwrap();

    graph.close_all_inputs();
    while graph.pump_step() {}
    graph.wait_done_timeout(TIMEOUT).unwrap();

    // ts=0: b@0 evicted by latest (-1); ts=1: all 3 present; ts=2: only c@2; ts=3: dropped by drop_newest!
    assert_eq!(
        *seen.lock().unwrap(),
        vec![(0, 10, -1, 30), (1, 11, 21, 31), (2, -1, -1, 32)]
    );
    assert_eq!(
        graph.input_queue_stats(1, 0).unwrap().overflow,
        OverflowPolicy::Block
    );
    assert_eq!(graph.input_queue_stats(1, 0).unwrap().dropped_packets, 0);
    assert_eq!(
        graph.input_queue_stats(1, 1).unwrap().overflow,
        OverflowPolicy::Latest
    );
    assert_eq!(graph.input_queue_stats(1, 1).unwrap().dropped_latest, 1);
    assert_eq!(
        graph.input_queue_stats(1, 2).unwrap().overflow,
        OverflowPolicy::DropNewest
    );
    assert_eq!(graph.input_queue_stats(1, 2).unwrap().dropped_newest, 1);
}

#[test]
fn mixed_fanout_block_reservation_delays_lossy_sibling_and_isolates_drops() {
    init();

    let gate_block = install_gate("fanout_block");
    let gate_lossy = install_gate("fanout_lossy");
    let graph = Arc::new(
        Graph::from_yaml(
            r#"
executors:
  - { name: p_exec, type: ThreadPoolExecutor, num_threads: 1 }
  - { name: b_exec, type: ThreadPoolExecutor, num_threads: 1 }
  - { name: l_exec, type: ThreadPoolExecutor, num_threads: 1 }
nodes:
  - name: prod
    kernel: PassThrough
    executor: p_exec
    input_ports: [in]
    output_ports: [mid]
  - name: c_block
    kernel: Adr046GatedConsumer
    executor: b_exec
    input_ports: [mid]
    output_ports: []
    options: { gate: fanout_block, hold: true }
    input_queues: { packets: 1, overflow: block }
  - name: c_lossy
    kernel: Adr046GatedConsumer
    executor: l_exec
    input_ports: [mid]
    output_ports: []
    options: { gate: fanout_lossy, hold: true }
    input_queues: { packets: 1, overflow: latest }
input_ports: [in]
"#,
        )
        .unwrap(),
    );
    graph.start().unwrap();

    // ts=0: both consumers claim it and hold inside process()
    graph
        .input("in")
        .unwrap()
        .send(Packet::new(0i32).at(Timestamp(0)))
        .unwrap();
    gate_block.wait_in_flight(1);
    gate_lossy.wait_in_flight(1);

    // ts=1: fills c_block's 1-packet queue AND c_lossy's 1-packet queue (0 drops on both)
    graph
        .input("in")
        .unwrap()
        .send(Packet::new(1i32).at(Timestamp(1)))
        .unwrap();
    let deadline = Instant::now() + TIMEOUT;
    while graph.input_queue_stats(1, 0).unwrap().queued_packets < 1
        || graph.input_queue_stats(2, 0).unwrap().queued_packets < 1
    {
        assert!(Instant::now() < deadline, "ts=1 did not fill both queues");
        thread::sleep(Duration::from_millis(5));
    }
    assert_eq!(graph.input_queue_stats(2, 0).unwrap().dropped_latest, 0);

    // ts=2: producer MUST block on c_block's reservation; c_lossy must NOT drop ts=1 while producer is stalled!
    graph
        .input("in")
        .unwrap()
        .send(Packet::new(2i32).at(Timestamp(2)))
        .unwrap();
    let deadline = Instant::now() + TIMEOUT;
    while !graph.input_queue_stats(1, 0).unwrap().blocked {
        assert!(
            Instant::now() < deadline,
            "producer did not block on c_block"
        );
        thread::sleep(Duration::from_millis(5));
    }
    thread::sleep(Duration::from_millis(40));
    assert_eq!(
        graph.input_queue_stats(2, 0).unwrap().dropped_latest,
        0,
        "c_lossy must NOT receive/drop ts=2 while c_block holds producer at reservation"
    );

    // Release c_block ONLY (keep c_lossy held!): producer unblocks, delivers ts=2 to BOTH,
    // which causes c_lossy to evict ts=1 (dropped_latest == 1) while c_block stays lossless!
    gate_block.allow(10);
    let deadline = Instant::now() + TIMEOUT;
    while graph.input_queue_stats(2, 0).unwrap().dropped_latest < 1 {
        assert!(
            Instant::now() < deadline,
            "c_lossy did not drop ts=1 after c_block drained"
        );
        thread::sleep(Duration::from_millis(5));
    }
    assert_eq!(graph.input_queue_stats(1, 0).unwrap().dropped_packets, 0);
    assert_eq!(graph.input_queue_stats(2, 0).unwrap().dropped_latest, 1);

    // Check Diagnostics DOT: drop badge MUST appear on c_lossy edge, NOT on lossless c_block edge!
    let diag_dot = graph.to_dot_with_view(DotView::Diagnostics);
    let block_edge_line = diag_dot
        .lines()
        .find(|l| l.contains("n0 -> n1"))
        .expect("missing n0 -> n1 edge in DOT");
    let lossy_edge_line = diag_dot
        .lines()
        .find(|l| l.contains("n0 -> n2"))
        .expect("missing n0 -> n2 edge in DOT");
    assert!(
        block_edge_line.contains("window dropped 0, total dropped 0")
            && !block_edge_line.contains("· dropped"),
        "lossless block sibling must NOT be blamed for lossy sibling's drop: {block_edge_line}"
    );
    assert!(
        lossy_edge_line.contains("dropped") && lossy_edge_line.contains("latest"),
        "lossy edge must show drop + overflow policy: {lossy_edge_line}"
    );

    gate_lossy.allow(10);
    graph.close_all_inputs();
    graph.wait_done_timeout(TIMEOUT).unwrap();
    assert_eq!(gate_block.seen(), vec![(0, 0), (1, 1), (2, 2)]);
    assert_eq!(gate_lossy.seen(), vec![(0, 0), (2, 2)]);

    // Part B: Multi-packet burst (3) exceeding capacity (2) on a block port FAILS loudly.
    let block_burst = Graph::from_yaml(
        r#"
nodes:
  - name: prod
    kernel: Adr046BurstProducer
    input_ports: [in]
    output_ports: [mid]
    options: { burst: 3 }
  - name: cons
    kernel: Sink
    input_ports: [mid]
    output_ports: []
    input_queues: { packets: 2, overflow: block }
input_ports: [in]
"#,
    )
    .unwrap();
    block_burst.start().unwrap();
    let _ = block_burst
        .input("in")
        .unwrap()
        .send(Packet::new(0i32).at(Timestamp(0)));
    block_burst.close_all_inputs();
    let err = block_burst
        .wait_done_timeout(TIMEOUT)
        .unwrap_err()
        .to_string();
    assert!(
        err.contains("exceeds") || err.contains("capacity"),
        "block burst > capacity must fail loudly, got: {err}"
    );
}

#[test]
fn batch_max_wait_clears_zero_round_after_eviction_and_does_not_starve_under_sustained_eviction() {
    init();

    // Case A: Zero-round NotReady cleanup after eviction.
    // `filt_b` skips ts=0 via set_next_bound(1), leaving port `b` empty with bound=1.
    // 1) Send a@0 and in_b@0 -> `b` advances bound to 1 (empty), so ts=0 is 1 ready round
    //    (a@0, None), arming the 80ms batch_wait deadline!
    // 2) Before 80ms elapses, send a@5 and a@6 on `a` (drop_oldest cap=2) -> evicts a@0!
    //    Now `a` holds [5, 6] and `b` is empty with bound=1 <= 5 -> 0 ready rounds (NotReady)!
    // 3) Wait 140ms so the armed 80ms timer fires wake_batch_on_worker -> try_claim sees
    //    NotReady and MUST clear batch_wait (must NOT leave expired=true!).
    // 4) Send in_b@5, sleep 15ms, send in_b@6 -> because batch_wait was cleared on NotReady,
    //    in_b@5 arms a FRESH 80ms deadline instead of firing immediately as an expired 1-round
    //    batch, so ts=5 and ts=6 coalesce into ONE 2-round batch!
    let graph_a = Graph::from_yaml(
        r#"
executors:
  - { name: w, type: ThreadPoolExecutor, num_threads: 1 }
nodes:
  - name: filt_b
    kernel: Adr046BoundOnlySkipZero
    executor: w
    input_ports: [in_b]
    output_ports: [b]
  - name: batcher
    kernel: Adr046TwoInputBatchRecord
    executor: w
    input_ports: [a, b]
    output_ports: [out]
    input_policy: { type: batch, capacity: 3, max_wait_ms: 80 }
    input_queues:
      ports:
        a: { packets: 2, overflow: drop_oldest }
input_ports: [a, in_b]
output_ports: [out]
"#,
    )
    .unwrap();
    let batches_a = Arc::new(Mutex::new(Vec::<(Vec<i32>, Vec<i32>)>::new()));
    let batches_a_cb = Arc::clone(&batches_a);
    graph_a
        .observe("out", move |pkt| {
            let v = pkt.get::<(Vec<i32>, Vec<i32>)>().unwrap().clone();
            batches_a_cb.lock().unwrap().push(v);
        })
        .unwrap();
    graph_a.start().unwrap();

    // Arm batch_wait with 1 ready round at ts=0 (a@0 + b bound=1)
    graph_a
        .input("a")
        .unwrap()
        .send(Packet::new(0i32).at(Timestamp(0)))
        .unwrap();
    graph_a
        .input("in_b")
        .unwrap()
        .send(Packet::new(0i32).at(Timestamp(0)))
        .unwrap();
    // Brief yield so filt_b processes ts=0 and arms batch_wait on batcher
    thread::sleep(Duration::from_millis(15));

    // Evict a@0 while b remains empty with bound=1 -> 0 ready rounds!
    graph_a
        .input("a")
        .unwrap()
        .send(Packet::new(5i32).at(Timestamp(5)))
        .unwrap();
    graph_a
        .input("a")
        .unwrap()
        .send(Packet::new(6i32).at(Timestamp(6)))
        .unwrap();

    // Wait well past 80ms so the armed batch wake fires and sees NotReady (0 ready rounds)
    thread::sleep(Duration::from_millis(140));
    assert!(
        batches_a.lock().unwrap().is_empty(),
        "no batch should fire when eviction leaves 0 ready rounds"
    );

    // Align ts=5 then 15ms later ts=6: must coalesce into ONE 2-round batch under a fresh 80ms deadline
    graph_a
        .input("in_b")
        .unwrap()
        .send(Packet::new(50i32).at(Timestamp(5)))
        .unwrap();
    thread::sleep(Duration::from_millis(15));
    graph_a
        .input("in_b")
        .unwrap()
        .send(Packet::new(60i32).at(Timestamp(6)))
        .unwrap();

    let deadline = Instant::now() + TIMEOUT;
    while batches_a.lock().unwrap().is_empty() {
        assert!(
            Instant::now() < deadline,
            "fresh batch_wait timer did not fire"
        );
        thread::sleep(Duration::from_millis(10));
    }
    graph_a.close_all_inputs();
    graph_a.wait_done_timeout(TIMEOUT).unwrap();
    assert_eq!(
        *batches_a.lock().unwrap(),
        vec![(vec![5, 6], vec![50, 60])],
        "batch_wait must clear on NotReady so subsequent aligned rounds get a fresh deadline"
    );

    // Case B: Sustained drop_oldest eviction with rounds >= 1 MUST NOT starve max_wait_ms!
    let graph_b = Graph::from_yaml(
        r#"
executors:
  - { name: w, type: ThreadPoolExecutor, num_threads: 1 }
nodes:
  - name: b
    kernel: Adr046TwoInputBatchRecord
    executor: w
    input_ports: [a, b]
    output_ports: [out]
    input_policy: { type: batch, capacity: 4, max_wait_ms: 60 }
    input_queues:
      ports:
        a: { packets: 2, overflow: drop_oldest }
input_ports: [a, b]
output_ports: [out]
"#,
    )
    .unwrap();
    let fired_b = Arc::new(AtomicUsize::new(0));
    let fired_b_cb = Arc::clone(&fired_b);
    graph_b
        .observe("out", move |_| {
            fired_b_cb.fetch_add(1, Ordering::SeqCst);
        })
        .unwrap();
    graph_b.start().unwrap();

    let in_a = graph_b.input("a").unwrap();
    let in_b = graph_b.input("b").unwrap();
    for i in 0..25 {
        in_a.send(Packet::new(i).at(Timestamp(i as i64))).unwrap();
        in_b.send(Packet::new(i).at(Timestamp(i as i64))).unwrap();
        thread::sleep(Duration::from_millis(10));
    }
    assert!(
        fired_b.load(Ordering::SeqCst) >= 2,
        "sustained drop_oldest eviction with rounds >= 1 must NOT starve max_wait_ms (fired={})",
        fired_b.load(Ordering::SeqCst)
    );
    graph_b.close_all_inputs();
    graph_b.wait_done_timeout(TIMEOUT).unwrap();

    // Case C: drop_newest never resets armed batch_wait deadline.
    let graph_c = Graph::from_yaml(
        r#"
executors:
  - { name: w, type: ThreadPoolExecutor, num_threads: 1 }
nodes:
  - name: b
    kernel: Adr046TwoInputBatchRecord
    executor: w
    input_ports: [a, b]
    output_ports: [out]
    input_policy: { type: batch, capacity: 4, max_wait_ms: 60 }
    input_queues:
      ports:
        a: { packets: 2, overflow: drop_newest }
input_ports: [a, b]
output_ports: [out]
"#,
    )
    .unwrap();
    let batches_c = Arc::new(Mutex::new(Vec::<(Vec<i32>, Vec<i32>)>::new()));
    let batches_c_cb = Arc::clone(&batches_c);
    graph_c
        .observe("out", move |pkt| {
            batches_c_cb
                .lock()
                .unwrap()
                .push(pkt.get::<(Vec<i32>, Vec<i32>)>().unwrap().clone());
        })
        .unwrap();
    graph_c.start().unwrap();

    let in_a = graph_c.input("a").unwrap();
    let in_b = graph_c.input("b").unwrap();
    let start_c = Instant::now();
    // Send 2 aligned pairs (ts=0, 1 -> arms 60ms batch_wait; below capacity=4), then keep
    // sending ts=2..=5 on `a` ONLY every 25ms (all rejected by drop_newest cap=2).
    // Even while rejections keep arriving, drop_newest MUST NOT reset batch_wait, so the
    // 2-round batch ([0, 1], [0, 1]) fires on its original ~60ms deadline!
    in_a.send(Packet::new(0i32).at(Timestamp(0))).unwrap();
    in_b.send(Packet::new(0i32).at(Timestamp(0))).unwrap();
    in_a.send(Packet::new(1i32).at(Timestamp(1))).unwrap();
    in_b.send(Packet::new(1i32).at(Timestamp(1))).unwrap();
    for ts in 2..=5i32 {
        thread::sleep(Duration::from_millis(25));
        in_a.send(Packet::new(ts).at(Timestamp(ts as i64))).unwrap();
        if !batches_c.lock().unwrap().is_empty() {
            break;
        }
    }
    let deadline = Instant::now() + TIMEOUT;
    while batches_c.lock().unwrap().is_empty() {
        assert!(
            Instant::now() < deadline,
            "drop_newest batch_wait did not fire"
        );
        thread::sleep(Duration::from_millis(10));
    }
    assert!(
        start_c.elapsed() < Duration::from_millis(250),
        "drop_newest rejections must NOT reset armed batch_wait"
    );
    assert_eq!(
        batches_c.lock().unwrap()[0],
        (vec![0, 1], vec![0, 1]),
        "first batch under drop_newest must deliver the oldest 2 packets [0, 1]"
    );
    graph_c.close_all_inputs();
    graph_c.wait_done_timeout(TIMEOUT).unwrap();
}

#[test]
fn concurrent_lossy_fanout_and_diagnostics_stress_under_thread_pool() {
    init();
    let graph = Arc::new(
        Graph::from_yaml(
            r#"
executors:
  - { name: pool, type: ThreadPoolExecutor, num_threads: 4 }
nodes:
  - name: c_old
    kernel: Adr046DelayRecordSink
    executor: pool
    input_ports: [in]
    output_ports: []
    options: { delay_us: 400 }
    input_queues: { packets: 3, overflow: drop_oldest }
  - name: c_new
    kernel: Adr046DelayRecordSink
    executor: pool
    input_ports: [in]
    output_ports: []
    options: { delay_us: 400 }
    input_queues: { packets: 3, overflow: drop_newest }
  - name: c_lat
    kernel: Adr046DelayRecordSink
    executor: pool
    input_ports: [in]
    output_ports: []
    options: { delay_us: 400 }
    input_queues: { packets: 1, overflow: latest }
input_ports: [in]
"#,
        )
        .unwrap(),
    );
    graph.start().unwrap();

    let done = Arc::new(AtomicBool::new(false));
    let barrier = Arc::new(Barrier::new(2));
    let scraper_graph = Arc::clone(&graph);
    let scraper_done = Arc::clone(&done);
    let scraper_barrier = Arc::clone(&barrier);
    let scraper = thread::spawn(move || {
        scraper_barrier.wait();
        let mut scrapes = 0usize;
        while !scraper_done.load(Ordering::Relaxed) {
            let snap = scraper_graph.diagnostics_snapshot();
            let total_queues: usize = snap.nodes.iter().map(|n| n.input_queues.len()).sum();
            assert_eq!(total_queues, 3);
            let _ = scraper_graph.to_dot_with_view(DotView::Diagnostics);
            scrapes += 1;
            thread::yield_now();
        }
        scrapes
    });

    barrier.wait();
    const TOTAL: usize = 300;
    let input = graph.input("in").unwrap();
    for i in 0..TOTAL {
        input
            .send(Packet::new(i as i32).at(Timestamp(i as i64)))
            .unwrap();
    }
    graph.close_all_inputs();
    graph.wait_done_timeout(TIMEOUT).unwrap();
    done.store(true, Ordering::Relaxed);
    let scrapes = scraper.join().unwrap();
    assert!(scrapes > 0);

    for (idx, name, expected_overflow) in [
        (0usize, "c_old", OverflowPolicy::DropOldest),
        (1usize, "c_new", OverflowPolicy::DropNewest),
        (2usize, "c_lat", OverflowPolicy::Latest),
    ] {
        let q = graph.input_queue_stats(idx, 0).unwrap();
        assert_eq!(q.overflow, expected_overflow);
        let seen = graph.counter_value(&format!("{name}.seen")) as u64;
        assert_eq!(
            seen + q.dropped_packets,
            TOTAL as u64,
            "node `{name}` accounting mismatch: seen={seen} dropped={} total={TOTAL}",
            q.dropped_packets
        );
        assert!(
            q.dropped_packets > 0,
            "node `{name}` should have experienced drops"
        );
    }
}

#[test]
fn per_key_warning_throttle_reset_dot_and_c_abi_v6_observability() {
    init();

    let logs = capture_logs(|| {
        let graph = Graph::from_yaml(
            r#"
executors:
  - { name: host, type: DelegatingExecutor }
nodes:
  - name: c_old
    kernel: Adr046TwoInputRecord
    executor: host
    input_ports: [in, gate]
    output_ports: [o1]
    input_queues:
      ports:
        in: { packets: 1, overflow: drop_oldest }
  - name: c_new
    kernel: Adr046TwoInputRecord
    executor: host
    input_ports: [in, gate]
    output_ports: [o2]
    input_queues:
      ports:
        in: { packets: 10, overflow: drop_newest }
input_ports: [in, gate]
output_ports: [o1, o2]
"#,
        )
        .unwrap();
        graph.start().unwrap();
        let input = graph.input("in").unwrap();
        for i in 0..11 {
            input.send(Packet::new(i).at(Timestamp(i as i64))).unwrap();
        }
        assert_eq!(graph.input_queue_stats(0, 0).unwrap().dropped_oldest, 10);
        assert_eq!(graph.input_queue_stats(1, 0).unwrap().dropped_newest, 1);

        graph.close_all_inputs();
        while graph.pump_step() {}
        graph.wait_done_timeout(TIMEOUT).unwrap();
        graph.reset().unwrap();
        let q0 = graph.input_queue_stats(0, 0).unwrap();
        let q1 = graph.input_queue_stats(1, 0).unwrap();
        assert_eq!(q0.dropped_oldest, 0);
        assert_eq!(q0.dropped_packets, 0);
        assert_eq!(q1.dropped_newest, 0);
        assert_eq!(q1.dropped_packets, 0);
        assert_eq!(graph.dropped_count("in"), Some(0));
    });

    assert!(
        logs.iter().any(|l| l.contains("c_new.in")
            && l.contains("port cause count 1")
            && l.contains("drop_newest")),
        "c_new's first drop must emit warning regardless of c_old's prior drops; logs={logs:#?}"
    );

    // Static GraphPlan::to_dot() renders overflow on lossy ports and omits back_edges / sticky
    let plan = build_plan(
        r#"
nodes:
  - name: n
    kernel: Adr046TwoInputRecord
    input_ports: [in, fb]
    output_ports: [fb]
    back_edges: [fb]
    input_queues:
      ports:
        in: { packets: 2, overflow: drop_newest }
input_ports: [in]
output_ports: [fb]
"#,
    )
    .unwrap();
    let dot = plan.to_dot();
    assert!(
        dot.contains("queue 2 packets (drop_newest)")
            && !dot.contains("label=\"fb\", xlabel=\"queue"),
        "static DOT should label lossy forward port and omit back-edge: {dot}"
    );

    // C ABI v6: LamFlowInputQueueStats reports finite packet_capacity for lossy ports,
    // with reserved_packets == 0 and blocked == false.
    unsafe {
        let g = lamflow_graph_new();
        let yaml = CString::new(
            r#"
nodes:
  - name: p
    kernel: PassThrough
    input_ports: [in]
    output_ports: [out]
    input_queues: { packets: 3, overflow: drop_oldest }
input_ports: [in]
output_ports: [out]
"#,
        )
        .unwrap();
        assert_eq!(lamflow_graph_init_from_yaml(g, yaml.as_ptr()), 0);
        let mut st = LamFlowInputQueueStats {
            struct_size: std::mem::size_of::<LamFlowInputQueueStats>() as u32,
            reserved0: 0,
            node_name: std::ptr::null(),
            port_name: std::ptr::null(),
            producer_name: std::ptr::null(),
            packet_capacity: 0,
            queued_packets: 0,
            queued_bytes: 0,
            reserved_packets: 0,
            peak_queued_packets: 0,
            peak_queued_bytes: 0,
            blocked: true,
            reserved1: [0; 7],
            blocked_for_us: 0,
            block_events: 0,
            total_blocked_us: 0,
        };
        assert!(lamflow_graph_input_queue_stats(g, 0, 0, &mut st));
        assert_eq!(CStr::from_ptr(st.node_name).to_str().unwrap(), "p");
        assert_eq!(CStr::from_ptr(st.port_name).to_str().unwrap(), "in");
        assert_eq!(st.packet_capacity, 3);
        assert_eq!(st.reserved_packets, 0);
        assert!(!st.blocked);
        lamflow_graph_free(g);
    }
}

#[test]
fn immediate_and_sync_set_lossy_overflow_preserve_trigger_semantics() {
    init();

    // Part A: immediate policy with per-port heterogeneous lossy policies (drop_oldest + drop_newest).
    let imm_yaml = r#"
executors:
  - { name: del, type: DelegatingExecutor }
nodes:
  - name: imm
    kernel: Adr046TwoInputRecord
    executor: del
    input_ports: [a, b]
    output_ports: [out]
    input_policy: { type: immediate }
    input_queues:
      ports:
        a: { packets: 2, overflow: drop_oldest }
        b: { packets: 2, overflow: drop_newest }
input_ports: [a, b]
output_ports: [out]
"#;
    let imm = Graph::from_yaml(imm_yaml).unwrap();
    let out_imm = imm.add_poller("out").unwrap();
    imm.start().unwrap();

    // a@10 is claimed immediately into del (ADR #30); subsequent packets saturate a & b before stepping.
    for ts in [10i64, 20, 30, 40, 50] {
        imm.input("a")
            .unwrap()
            .send(Packet::new(ts as i32).at(Timestamp(ts)))
            .unwrap();
    }
    for ts in [11i64, 21, 31, 41] {
        imm.input("b")
            .unwrap()
            .send(Packet::new(ts as i32).at(Timestamp(ts)))
            .unwrap();
    }

    let sa = imm.input_queue_stats(0, 0).unwrap();
    let sb = imm.input_queue_stats(0, 1).unwrap();
    assert_eq!(
        (sa.queued_packets, sa.dropped_oldest, sa.dropped_newest),
        (2, 2, 0)
    );
    assert_eq!(
        (sb.queued_packets, sb.dropped_oldest, sb.dropped_newest),
        (2, 0, 2)
    );

    imm.close_all_inputs();
    while imm.pump_step() {}
    imm.wait_done_timeout(TIMEOUT).unwrap();

    let mut imm_seen = Vec::new();
    while let Some(pkt) = out_imm.try_next() {
        imm_seen.push((pkt.timestamp().0, *pkt.get::<(i32, i32)>().unwrap()));
    }
    assert_eq!(
        imm_seen,
        vec![
            (10, (10, -1)),
            (11, (-1, 11)),
            (21, (-1, 21)),
            (40, (40, -1)),
            (50, (50, -1)),
        ],
        "immediate must fire each ready port independently while honoring per-port drop_oldest/drop_newest"
    );

    // Part B: sync_set policy [[a, b], [c]] with drop_oldest, drop_newest, and latest.
    let ss_yaml = r#"
executors:
  - { name: del, type: DelegatingExecutor }
nodes:
  - name: ss
    kernel: Adr046ThreeInputRecord
    executor: del
    input_ports: [a, b, c]
    output_ports: [out]
    input_policy: { type: sync_set, sets: [[a, b], [c]] }
    input_queues:
      ports:
        a: { packets: 2, overflow: drop_oldest }
        b: { packets: 2, overflow: drop_newest }
        c: { packets: 1, overflow: latest }
input_ports: [a, b, c]
output_ports: [out]
"#;
    let ss = Graph::from_yaml(ss_yaml).unwrap();
    let out_ss = ss.add_poller("out").unwrap();
    ss.start().unwrap();

    // c@0 immediately claims set [c] into del, holding ss active while all 3 ports saturate.
    ss.input("c")
        .unwrap()
        .send(Packet::new(0i32).at(Timestamp(0)))
        .unwrap();
    for ts in [1i64, 2, 3] {
        ss.input("c")
            .unwrap()
            .send(Packet::new(ts as i32).at(Timestamp(ts)))
            .unwrap();
    }
    for ts in [10i64, 20, 30, 40] {
        ss.input("a")
            .unwrap()
            .send(Packet::new(ts as i32).at(Timestamp(ts)))
            .unwrap();
    }
    for ts in [30i64, 40, 50, 60] {
        ss.input("b")
            .unwrap()
            .send(Packet::new(ts as i32).at(Timestamp(ts)))
            .unwrap();
    }

    assert_eq!(ss.input_queue_stats(0, 0).unwrap().dropped_oldest, 2);
    assert_eq!(ss.input_queue_stats(0, 1).unwrap().dropped_newest, 2);
    assert_eq!(ss.input_queue_stats(0, 2).unwrap().dropped_latest, 2);

    ss.close_all_inputs();
    while ss.pump_step() {}
    ss.wait_done_timeout(TIMEOUT).unwrap();

    let mut ss_seen = Vec::new();
    while let Some(pkt) = out_ss.try_next() {
        ss_seen.push((pkt.timestamp().0, *pkt.get::<(i32, i32, i32)>().unwrap()));
    }
    assert_eq!(
        ss_seen,
        vec![
            (0, (-1, -1, 0)),
            (3, (-1, -1, 3)),
            (30, (30, 30, -1)),
            (40, (40, 40, -1)),
        ],
        "sync_set must preserve exact timestamp alignment on [a, b] and latest retention on [c]"
    );
}

#[test]
fn oversized_single_dispatch_overflow_semantics_for_all_lossy_policies() {
    init();

    // ADR-046 Scenario #1: a single producer flush emits 5 packets [base..base+5)
    // onto an edge fanning out to drop_oldest(2), drop_newest(2), and latest(1).
    let yaml = r#"
executors:
  - { name: del, type: DelegatingExecutor }
nodes:
  - name: prod
    kernel: Adr046BurstProducer
    executor: del
    input_ports: [in]
    output_ports: [mid]
    options: { burst: 5 }
  - name: c_old
    kernel: PassThrough
    executor: del
    input_ports: [mid]
    output_ports: [out_old]
    input_queues: { packets: 2, overflow: drop_oldest }
  - name: c_new
    kernel: Adr046TwoInputRecord
    executor: del
    input_ports: [mid, aux]
    output_ports: [out_new]
    input_queues:
      ports:
        mid: { packets: 2, overflow: drop_newest }
  - name: c_lat
    kernel: PassThrough
    executor: del
    input_ports: [mid]
    output_ports: [out_lat]
    input_queues: { packets: 1, overflow: latest }
input_ports: [in, aux]
output_ports: [out_old, out_new, out_lat]
"#;
    let graph = Graph::from_yaml(yaml).unwrap();
    let out_old = graph.add_poller("out_old").unwrap();
    let out_new = graph.add_poller("out_new").unwrap();
    let out_lat = graph.add_poller("out_lat").unwrap();
    graph.start().unwrap();

    // Burst 1: [10, 11, 12, 13, 14] in ONE single dispatch.
    graph
        .input("in")
        .unwrap()
        .send(Packet::new(10i32).at(Timestamp(10)))
        .unwrap();
    assert!(graph.pump_step(), "prod must run burst 1");

    // Immediately after prod's single dispatch:
    // - c_old (drop_oldest, cap 2) dropped 10,11,12 (3) and retained [13, 14]
    // - c_new.mid (drop_newest, cap 2) retained [10, 11], dropped 12,13,14 (3), bound -> 15
    // - c_lat (latest, cap 1) dropped 10,11,12,13 (4) and retained [14]
    assert_eq!(graph.input_queue_stats(1, 0).unwrap().dropped_oldest, 3);
    assert_eq!(graph.input_queue_stats(2, 0).unwrap().dropped_newest, 3);
    assert_eq!(graph.input_queue_stats(2, 0).unwrap().queued_packets, 2);
    assert_eq!(graph.input_queue_stats(3, 0).unwrap().dropped_latest, 4);

    // Drain c_old & c_lat; c_new remains parked because aux has no packets yet, so c_new.mid stays full.
    while graph.pump_step() {}
    assert_eq!(graph.input_queue_stats(2, 0).unwrap().queued_packets, 2);

    // Burst 2: [20, 21, 22, 23, 24] in ONE single dispatch while c_new.mid is ALREADY full (0 accepted, 5 dropped).
    graph
        .input("in")
        .unwrap()
        .send(Packet::new(20i32).at(Timestamp(20)))
        .unwrap();
    while graph.pump_step() {}

    assert_eq!(graph.input_queue_stats(1, 0).unwrap().dropped_oldest, 6);
    assert_eq!(graph.input_queue_stats(2, 0).unwrap().dropped_newest, 8);
    assert_eq!(graph.input_queue_stats(3, 0).unwrap().dropped_latest, 8);

    // Prove c_new.mid's bound advanced to 25 even though all 5 packets of burst 2 were rejected:
    // send aux@10, aux@11, aux@14, aux@24 WITHOUT closing input 'in'; sync must fire all 4 rounds!
    for ts in [10i64, 11, 14, 24] {
        graph
            .input("aux")
            .unwrap()
            .send(Packet::new(ts as i32).at(Timestamp(ts)))
            .unwrap();
    }
    while graph.pump_step() {}

    let mut seen_new = Vec::new();
    while let Some(pkt) = out_new.try_next() {
        seen_new.push((pkt.timestamp().0, *pkt.get::<(i32, i32)>().unwrap()));
    }
    assert_eq!(
        seen_new,
        vec![
            (10, (10, 10)),
            (11, (11, 11)),
            (14, (-1, 14)),
            (24, (-1, 24)),
        ],
        "drop_newest must retain oldest [10, 11] and still advance bound past all-rejected burst [20..24]"
    );

    graph.close_all_inputs();
    while graph.pump_step() {}
    graph.wait_done_timeout(TIMEOUT).unwrap();

    let mut seen_old = Vec::new();
    while let Some(pkt) = out_old.try_next() {
        seen_old.push(*pkt.get::<i32>().unwrap());
    }
    let mut seen_lat = Vec::new();
    while let Some(pkt) = out_lat.try_next() {
        seen_lat.push(*pkt.get::<i32>().unwrap());
    }
    assert_eq!(seen_old, vec![13, 14, 23, 24]);
    assert_eq!(seen_lat, vec![14, 24]);
}

#[test]
fn cancelled_in_flight_producer_flush_does_not_count_lossy_drops() {
    init();

    let gate = install_gate("cancel_flush_prod");
    let yaml = r#"
executors:
  - { name: pool, type: ThreadPoolExecutor, num_threads: 2 }
nodes:
  - name: prod
    kernel: Adr046GatedBurstProducer
    executor: pool
    input_ports: [in]
    output_ports: [mid]
    options: { gate: cancel_flush_prod, burst: 5 }
  - name: c_old
    kernel: PassThrough
    executor: pool
    input_ports: [mid]
    output_ports: [o1]
    input_queues: { packets: 1, overflow: drop_oldest }
  - name: c_new
    kernel: PassThrough
    executor: pool
    input_ports: [mid]
    output_ports: [o2]
    input_queues: { packets: 1, overflow: drop_newest }
  - name: c_lat
    kernel: PassThrough
    executor: pool
    input_ports: [mid]
    output_ports: [o3]
    input_queues: { packets: 1, overflow: latest }
input_ports: [in]
output_ports: [o1, o2, o3]
"#;
    let graph = Graph::from_yaml(yaml).unwrap();
    graph.start().unwrap();

    graph
        .input("in")
        .unwrap()
        .send(Packet::new(10i32).at(Timestamp(10)))
        .unwrap();
    gate.wait_in_flight(1);

    // Cancel while prod is mid-process, then release it so its 5-packet burst reaches
    // flush_staging/dispatch after cancellation is latched.
    graph.cancel();
    gate.allow(1);

    let err = graph.wait_done_timeout(TIMEOUT).unwrap_err();
    assert!(
        matches!(err, lamflow::Error::Cancelled),
        "expected Cancelled, got {err:?}"
    );
    assert_eq!(graph.dropped_count("mid"), Some(0));
    for node_idx in 1..=3 {
        let st = graph.input_queue_stats(node_idx, 0).unwrap();
        assert_eq!(
            (
                st.dropped_oldest,
                st.dropped_newest,
                st.dropped_latest,
                st.dropped_packets
            ),
            (0, 0, 0, 0),
            "node {node_idx} must not record drops from a cancelled producer flush"
        );
    }
}
