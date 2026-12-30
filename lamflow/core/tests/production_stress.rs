//! Phase 3 · v0.13.0 Production Concurrency & Stress Regressions.
//!
//! Fast (< 1s), non-ignored multi-threaded stress tests that run on every PR
//! AND under CI's ThreadSanitizer (TSan) and AddressSanitizer (ASan) lanes.
//! Targets lock ordering, hot-path diagnostics scraping, live options/route
//! mutation races, fault-isolation recovery, and rapid reset/cancel thrashing.

use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Once};
use std::time::Duration;

use lamflow::{
    register_kernel, DotView, Graph, Kernel, KernelCtx, OptionsUpdateMode, Packet, RunTermination,
    Timestamp,
};

#[derive(Default)]
struct StressWorker {
    scale: i64,
    delay_us: u64,
}

impl Kernel for StressWorker {
    fn initialize(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        self.scale = cc.option_i64("scale", 1);
        self.delay_us = cc.option_i64("delay_us", 0).max(0) as u64;
        Ok(())
    }

    fn on_options_updated(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        self.scale = cc.option_i64("scale", 1);
        self.delay_us = cc.option_i64("delay_us", 0).max(0) as u64;
        cc.counter_add("stress.opt_updates", 1);
        Ok(())
    }

    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        let v = cc.input(0).and_then(|p| p.as_i64()).unwrap_or(0);
        if self.delay_us > 0 {
            std::thread::sleep(Duration::from_micros(self.delay_us));
        }
        let score = if (v.wrapping_mul(self.scale)) % 2 == 0 {
            0.9
        } else {
            0.1
        };
        let mut out = Packet::from_i64(v.wrapping_mul(self.scale)).at(cc.input_timestamp());
        out.set_metadata("score", score);
        cc.counter_add("stress.processed", 1);
        cc.emit(0, out)
    }
}

#[derive(Default)]
struct StressFaultyNode;

impl Kernel for StressFaultyNode {
    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        let v = cc.input(0).and_then(|p| p.as_i64()).unwrap_or(0);
        if v % 29 == 0 {
            panic!("stress panic on v={v}");
        }
        if v % 5 == 0 {
            return Err(cc.fail("stress synthetic error"));
        }
        let mut out = Packet::from_i64(v).at(cc.input_timestamp());
        out.set_metadata("score", if v % 3 == 0 { 0.9 } else { 0.2 });
        cc.emit(0, out)
    }
}

#[derive(Default)]
struct StressSyncJoin;

impl Kernel for StressSyncJoin {
    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        match (
            cc.input(0).and_then(|p| p.as_i64()),
            cc.input(1).and_then(|p| p.as_i64()),
        ) {
            (Some(a), Some(b)) => {
                cc.counter_add("join.matched", 1);
                cc.emit(0, Packet::from_i64(a + b).at(cc.input_timestamp()))
            }
            (None, Some(_)) => {
                cc.counter_add("join.skipped_left", 1);
                Ok(())
            }
            _ => Ok(()),
        }
    }
}

#[derive(Default)]
struct StressSink;

impl Kernel for StressSink {
    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        let _ = cc.take_input(0);
        cc.counter_add("sink.seen", 1);
        Ok(())
    }
}

static REG: Once = Once::new();
fn register_stress_kernels() {
    REG.call_once(|| {
        let _ = register_kernel::<StressWorker>("StressWorker");
        let _ = register_kernel::<StressFaultyNode>("StressFaultyNode");
        let _ = register_kernel::<StressSyncJoin>("StressSyncJoin");
        let _ = register_kernel::<StressSink>("StressSink");
    });
}

/// Concurrent watermark backpressure + lossy branch + high-frequency live
/// `diagnostics_snapshot()` / DOT / trace scraping (TSan lock-order stress).
#[test]
fn concurrent_backpressure_lossy_and_diagnostics_scrape_stress() {
    register_stress_kernels();
    let cfg = r#"
executors:
  - { name: "pool", type: "ThreadPoolExecutor", num_threads: 3 }
nodes:
  - name: "lossless"
    kernel: "StressWorker"
    executor: "pool"
    input_ports: ["in"]
    output_ports: ["mid"]
    options: { delay_us: 150 }
  - name: "lossy"
    kernel: "StressWorker"
    executor: "pool"
    input_ports: ["in"]
    output_ports: ["fast_out"]
    input_queues: { packets: 2, overflow: drop_oldest }
    options: { delay_us: 300 }
  - name: "sink_a"
    kernel: "StressSink"
    executor: "pool"
    input_ports: ["mid"]
    output_ports: []
  - name: "sink_b"
    kernel: "StressSink"
    executor: "pool"
    input_ports: ["fast_out"]
    output_ports: []
input_ports: ["in"]
max_queued_packets: 16
"#;
    let graph = Arc::new(Graph::from_yaml(cfg).unwrap());
    graph.start().unwrap();

    let stop_scraping = Arc::new(AtomicBool::new(false));
    let scrape_graph = Arc::clone(&graph);
    let scrape_flag = Arc::clone(&stop_scraping);
    let scraper = std::thread::spawn(move || {
        let mut scrapes = 0u64;
        while !scrape_flag.load(Ordering::Relaxed) {
            let snap = scrape_graph.diagnostics_snapshot();
            assert_eq!(snap.nodes.len(), 4);
            let _ = scrape_graph.to_dot_with_view(DotView::Diagnostics);
            scrapes += 1;
            std::thread::yield_now();
        }
        scrapes
    });

    let input = graph.input("in").unwrap();
    for i in 0..240i64 {
        input.send(Packet::from_i64(i).at(Timestamp(i))).unwrap();
    }
    graph.close_all_inputs();
    graph
        .wait_done_timeout(Duration::from_secs(30))
        .expect("backpressure + diagnostics scrape stress must complete");
    stop_scraping.store(true, Ordering::Relaxed);
    let scrapes = scraper.join().unwrap();

    assert!(scrapes > 0, "diagnostics scraper thread must execute");
    assert_eq!(graph.node_stats(0).unwrap().processed, 240);
    assert_eq!(graph.termination(), Some(RunTermination::Normal));
    assert!(graph.cleanup_report().is_empty());
}

/// Concurrent live `update_node_options()` + dynamic route switching +
/// `pause()` / `resume()` + live diagnostics scraping under multi-threaded load.
#[test]
fn concurrent_live_options_route_switch_and_pause_resume_stress() {
    register_stress_kernels();
    let cfg = r#"
executors:
  - { name: "pool", type: "ThreadPoolExecutor", num_threads: 4 }
nodes:
  - name: "worker"
    kernel: "StressWorker"
    executor: "pool"
    input_ports: ["in"]
    output_ports: ["scored"]
    options: { scale: 1, delay_us: 100 }
  - name: "router"
    type: "route"
    executor: "pool"
    input_ports: ["scored"]
    output_ports: ["high", "low"]
    mode: "first"
    routes:
      - to: "high"
        when: { metadata: "score", op: "gte", value: 0.5 }
      - to: "low"
        default: true
  - name: "high_sink"
    kernel: "StressSink"
    executor: "pool"
    input_ports: ["high"]
    output_ports: []
  - name: "low_sink"
    kernel: "StressSink"
    executor: "pool"
    input_ports: ["low"]
    output_ports: []
input_ports: ["in"]
"#;

    let graph = Arc::new(Graph::from_yaml(cfg).unwrap());
    graph.start().unwrap();

    let done = Arc::new(AtomicBool::new(false));
    let mutator_g = Arc::clone(&graph);
    let mutator_done = Arc::clone(&done);
    let mutator = std::thread::spawn(move || {
        let mut step = 0usize;
        while !mutator_done.load(Ordering::Relaxed) {
            let scale = if step.is_multiple_of(2) { 2 } else { 3 };
            let _ = mutator_g.update_node_options_ex(
                "worker",
                &format!(r#"{{"scale": {scale}, "delay_us": 50}}"#),
                OptionsUpdateMode::MergePatch,
                None,
            );
            let threshold = if step.is_multiple_of(2) { 0.8 } else { 0.2 };
            let _ = mutator_g.update_node_options(
                "router",
                &format!(
                    r#"{{"routes":[{{"to":"high","when":{{"metadata":"score","op":"gte","value":{threshold}}}}},{{"to":"low","default":true}}]}}"#
                ),
            );
            if step.is_multiple_of(4) {
                mutator_g.pause();
                std::thread::sleep(Duration::from_millis(2));
                mutator_g.resume();
            }
            step += 1;
            std::thread::sleep(Duration::from_millis(2));
        }
    });

    let input = graph.input("in").unwrap();
    for i in 0..200i64 {
        input.send(Packet::from_i64(i).at(Timestamp(i))).unwrap();
    }
    done.store(true, Ordering::Relaxed);
    mutator.join().unwrap();
    graph.resume();

    graph.close_all_inputs();
    graph
        .wait_done_timeout(Duration::from_secs(30))
        .expect("live options + route + pause/resume stress must complete");

    assert_eq!(graph.counter_value("stress.processed"), 200);
    assert_eq!(graph.counter_value("sink.seen"), 200);
    assert_eq!(graph.termination(), Some(RunTermination::Normal));
    assert!(graph.cleanup_report().is_empty());
}

/// Fault isolation (`on_error: skip` with both `Err` and panics) feeding both
/// a conditional route AND a timestamp-aligned `sync` join.
/// Proves skipped/panicking timestamps advance downstream bounds without deadlock.
#[test]
fn fault_isolation_skip_and_panic_through_route_and_sync_join_stress() {
    register_stress_kernels();
    let cfg = r#"
executors:
  - { name: "pool", type: "ThreadPoolExecutor", num_threads: 3 }
nodes:
  - name: "faulty"
    kernel: "StressFaultyNode"
    executor: "pool"
    input_ports: ["in"]
    output_ports: ["left"]
    on_error: "skip"
  - name: "mirror"
    kernel: "StressWorker"
    executor: "pool"
    input_ports: ["in"]
    output_ports: ["right"]
    options: { scale: 1 }
  - name: "join"
    kernel: "StressSyncJoin"
    executor: "pool"
    input_ports: ["left", "right"]
    output_ports: ["joined"]
  - name: "router"
    type: "route"
    executor: "pool"
    input_ports: ["left"]
    output_ports: ["high", "low"]
    mode: "first"
    routes:
      - to: "high"
        when: { metadata: "score", op: "gte", value: 0.7 }
      - to: "low"
        default: true
  - name: "high_sink"
    kernel: "StressSink"
    executor: "pool"
    input_ports: ["high"]
    output_ports: []
  - name: "low_sink"
    kernel: "StressSink"
    executor: "pool"
    input_ports: ["low"]
    output_ports: []
  - name: "join_sink"
    kernel: "StressSink"
    executor: "pool"
    input_ports: ["joined"]
    output_ports: []
input_ports: ["in"]
"#;

    let graph = Graph::from_yaml(cfg).unwrap();
    graph.start().unwrap();
    let input = graph.input("in").unwrap();

    let total = 300i64;
    let mut expected_good = 0i64;
    for i in 0..total {
        if i % 29 != 0 && i % 5 != 0 {
            expected_good += 1;
        }
        input.send(Packet::from_i64(i).at(Timestamp(i))).unwrap();
    }
    graph.close_all_inputs();
    graph
        .wait_done_timeout(Duration::from_secs(30))
        .expect("faulty skip + sync join must advance bounds without hanging");

    assert_eq!(graph.counter_value("join.matched"), expected_good);
    assert_eq!(
        graph.counter_value("join.skipped_left"),
        total - expected_good
    );
    // high_sink + low_sink (= expected_good) + join_sink (= expected_good)
    assert_eq!(graph.counter_value("sink.seen"), expected_good * 2);
    assert_eq!(graph.termination(), Some(RunTermination::Normal));
    assert!(graph.cleanup_report().is_empty());
}

/// Rapid 20-cycle `start -> traffic + live diagnostics + chrome trace -> cancel/normal -> reset()`
/// lifecycle thrash test (runs under TSan/ASan in CI).
#[test]
fn rapid_reset_cancel_lifecycle_thrash_with_live_diagnostics() {
    register_stress_kernels();
    let cfg = r#"
executors:
  - { name: "pool", type: "ThreadPoolExecutor", num_threads: 2 }
nodes:
  - name: "worker"
    kernel: "StressWorker"
    executor: "pool"
    input_ports: ["in"]
    output_ports: ["out"]
    options: { delay_us: 50 }
  - name: "sink"
    kernel: "StressSink"
    executor: "pool"
    input_ports: ["out"]
    output_ports: []
input_ports: ["in"]
trace_capacity: 1024
"#;

    let graph = Graph::from_yaml(cfg).unwrap();
    for cycle in 0..20 {
        graph.start().unwrap();
        let input = graph.input("in").unwrap();
        let do_cancel = cycle % 2 == 1;
        for i in 0..40i64 {
            if do_cancel && i == 15 {
                graph.cancel();
            }
            if i % 10 == 0 {
                let _ = graph.diagnostics_snapshot();
            }
            if input.send(Packet::from_i64(i).at(Timestamp(i))).is_err() {
                break;
            }
        }
        graph.close_all_inputs();
        let wait_res = graph.wait_done_timeout(Duration::from_secs(30));

        let trace = graph.to_chrome_trace();
        assert!(
            trace.contains("traceEvents"),
            "cycle {cycle} trace missing traceEvents"
        );
        assert!(
            graph.cleanup_report().is_empty(),
            "cycle {cycle} cleanup report non-empty"
        );
        if do_cancel {
            assert!(
                matches!(wait_res, Err(lamflow::Error::Cancelled)),
                "cycle {cycle} expected Cancelled, got {wait_res:?}"
            );
            assert_eq!(graph.termination(), Some(RunTermination::Cancelled));
        } else {
            wait_res.unwrap_or_else(|e| panic!("cycle {cycle} wait_done failed: {e}"));
            assert_eq!(graph.termination(), Some(RunTermination::Normal));
            assert_eq!(graph.counter_value("sink.seen"), 40);
        }
        graph
            .reset()
            .unwrap_or_else(|e| panic!("cycle {cycle} reset failed: {e}"));
    }
}
