//! 全局水位的长跑内存曲线压测(§15.2 / §15.3 点名的缺口)。
//!
//! 此前全局水位**只有功能测试**:证明了「撞到水位会转成背压」,但没人验证过
//! **真实内存曲线**是平的 —— 而「功能对、内存仍在涨」是完全可能的(比如某条路径
//! 漏了一次 `on_dequeue`,水位读数正常而实际占用单调增长)。
//!
//! 本文件的核心断言不是「内存小」,而是:
//!
//!   **RSS 的增长被水位约束,而不是被总吞吐量约束。**
//!
//! 全程推 `PACKETS × 128 KiB` 的数据(默认 250 MiB)穿过一个 32 包的全局水位。
//! 若有泄漏,RSS 会跟着**总吞吐**涨(几百 MiB);若水位真的有效,RSS 只会在
//! 「基线 + 约 4 MiB payload + 常数开销」附近平掉。两者相差两个数量级,信号不可能看错。
//!
//! 默认 `#[ignore]` —— 长跑不该拖慢常规 `cargo test`。跑法:
//!
//! ```text
//! cargo test --test soak -- --ignored --nocapture          # 默认规模,几秒
//! LAMFLOW_SOAK_PACKETS=20000 cargo test --test soak -- --ignored --nocapture
//! ```
//!
//! `--nocapture` 会打印采样到的 RSS 曲线,便于人眼看趋势(自动断言之外的补充)。
//!
//! 纯 Rust 算子,故 `--no-default-features` 下同样可跑。
//!
//! ⚠ **本文件的测试必须串行跑**(`--test-threads=1`)。`rss_kb()` 读的是 `/proc/self/status`,
//! 即**整个进程**的 RSS —— 两条测量型测试并行时会互相污染(实测:单跑增长 4364 KiB,
//! 与另一条并行时虚高到 8720 KiB,多出来的是对方的常驻 footprint 而非泄漏)。
//! CI 的 soak 步骤已带 `--test-threads=1`。

use std::time::Duration;

use lamflow::{register_kernel, BufferData, Builtin, Graph, Kernel, KernelCtx, Packet, Timestamp};

/// 每包 payload 大小。要足够大,才能让「泄漏」与「常数开销」在 RSS 上区分得开。
const PACKET_BYTES: usize = 128 * 1024;
/// 全局包数水位。每包 128 KiB,32 包约对应 4 MiB payload。
const MAX_QUEUED_PACKETS: usize = 32;
/// 默认包数(CI 友好:约 250 MiB 吞吐、数秒)。可用环境变量放大。
const DEFAULT_PACKETS: usize = 2000;
/// diamond 用**按个数**的水位(字节水位对 Native/Foreign payload 计 0,只对内建有效)。
/// 注意扇出后每包占 **2 个**队列槽 —— `on_enqueue` 是按消费者调用的。
const DIAMOND_MAX_QUEUED_PACKETS: usize = 64;

fn packets() -> usize {
    std::env::var("LAMFLOW_SOAK_PACKETS")
        .ok()
        .and_then(|s| s.parse().ok())
        .unwrap_or(DEFAULT_PACKETS)
}

/// 当前进程 RSS(KiB)。Linux 专属 —— 读 `/proc/self/status` 的 `VmRSS`,
/// 单位本来就是 KiB,故不必知道页大小(也就不必依赖 libc 去问 `sysconf`)。
fn rss_kb() -> Option<u64> {
    #[cfg(target_os = "linux")]
    {
        let s = std::fs::read_to_string("/proc/self/status").ok()?;
        s.lines()
            .find_map(|l| l.strip_prefix("VmRSS:"))
            .and_then(|v| v.split_whitespace().next())
            .and_then(|n| n.parse().ok())
    }
    #[cfg(not(target_os = "linux"))]
    {
        None
    }
}

/// 慢消费者:取走输入立刻释放,再睡一会 —— 让生产端必然跑在前面、把队列压到水位。
#[derive(Default)]
struct SlowConsumer;

impl Kernel for SlowConsumer {
    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        // 取走 = 所有权移交本函数,离开作用域即释放。若这里改成 `cc.input(0)`
        // (只借用),包会留在 Context 里到下次 reset —— 那正是曾经真实发生过的
        // 「输入槽残留引用」缺陷(见 §13.2),本测试也能抓到它。
        let _pkt = cc.take_input(0);
        std::thread::sleep(Duration::from_millis(1));
        Ok(())
    }
}

fn big_packet(i: usize) -> Packet {
    let mut bd = BufferData::new(&[PACKET_BYTES as i64], 0 /* u8 */).unwrap();
    bd.bytes.fill((i & 0xFF) as u8);
    Packet::from_builtin(Builtin::Buffer(bd)).at(Timestamp(i as i64))
}

/// 慢转发者:取走、睡一会、原样产出 —— diamond 里的慢分支。
#[derive(Default)]
struct SlowRelay;
impl Kernel for SlowRelay {
    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        let pkt = cc.take_input(0);
        std::thread::sleep(Duration::from_millis(2));
        cc.emit(0, pkt)
    }
}

/// 快转发者:立刻产出 —— diamond 里的快分支。
#[derive(Default)]
struct FastRelay;
impl Kernel for FastRelay {
    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        cc.forward(0, 0)
    }
}

/// 汇合点:两路都取走、都释放,不产出(sink)。默认 `sync` 策略 → 按时间戳对齐。
#[derive(Default)]
struct JoinSink {
    seen: u64,
}
impl Kernel for JoinSink {
    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        let _a = cc.take_input(0);
        let _b = cc.take_input(1);
        self.seen += 1;
        cc.counter_add("join.fired", 1);
        Ok(())
    }
}

#[test]
#[ignore = "长跑压测:默认不进常规套件,用 --ignored 显式跑"]
fn watermark_bounds_memory_over_long_run() {
    let _ = register_kernel::<SlowConsumer>("SoakSlowConsumer");
    let n = packets();

    // 线程池是必需的:没有 executor 时节点跑在宿主线程、`send` 期间被 pump,
    // 根本形成不了积压,水位也就永远撞不到 —— 那样测试会「通过」但什么也没证明。
    let cfg = format!(
        r#"
executors:
  - {{ name: "cpu", type: "ThreadPoolExecutor", num_threads: 1 }}
nodes:
  - {{ name: "c", kernel: "SoakSlowConsumer", executor: "cpu", input_ports: ["in"], output_ports: [] }}
input_ports: ["in"]
max_queue_size: 100000
max_queued_packets: {MAX_QUEUED_PACKETS}
"#
    );

    let graph = Graph::from_yaml(&cfg).unwrap();
    graph.start().unwrap();
    let input = graph.input("in").unwrap();
    let shared = graph.shared_for_inspection();

    // 预热后再取基线:此时线程池已起、分配器已暖,基线才有意义。
    for i in 0..32 {
        input.send(big_packet(i)).unwrap();
    }
    std::thread::sleep(Duration::from_millis(50));
    let baseline = rss_kb();

    let mut curve: Vec<u64> = Vec::new();
    let mut peak_queued: usize = 0;
    let mut peak_queued_bytes: u64 = 0;
    std::thread::scope(|scope| {
        let input_ref = &input;
        let sender = scope.spawn(move || {
            for i in 32..n {
                input_ref
                    .send(big_packet(i))
                    .unwrap_or_else(|e| panic!("send #{i} failed: {e}"));
            }
        });
        let mut next_rss_sample = std::time::Instant::now();
        while !sender.is_finished() {
            peak_queued = peak_queued.max(shared.total_queued());
            peak_queued_bytes = peak_queued_bytes.max(shared.total_queued_bytes());
            if std::time::Instant::now() >= next_rss_sample {
                if let Some(kb) = rss_kb() {
                    curve.push(kb);
                }
                next_rss_sample += Duration::from_millis(100);
            }
            std::thread::sleep(Duration::from_micros(25));
        }
        sender.join().unwrap();
    });

    graph.close_all_inputs();
    graph
        .wait_done_timeout(Duration::from_secs(300))
        .expect("soak run should terminate");

    let pushed_mib = (n as u64 * PACKET_BYTES as u64) / (1024 * 1024);
    println!("soak: {n} packets × {PACKET_BYTES} B = {pushed_mib} MiB pushed");
    println!("soak: peak total_queued = {peak_queued} packets (watermark {MAX_QUEUED_PACKETS})");
    println!(
        "soak: observed peak total_queued_bytes = {} KiB",
        peak_queued_bytes / 1024,
    );
    let watermark = input.backpressure_stats();
    println!(
        "soak: watermark blocks={} total={}us",
        watermark.block_events, watermark.total_blocked_us
    );

    // ---- 断言 1:水位真的被撞到了 ----
    // `send()` 会在水位上阻塞,所以它返回后再读瞬时队列深度可能已经回落。
    // 用累计 block 事件证明水位确实生效,峰值只用于诊断和上界断言。
    assert!(
        watermark.block_events > 0,
        "水位从未触发背压—— 本次运行没有形成积压,故内存断言不具说服力;\
         请增大 LAMFLOW_SOAK_PACKETS 或调慢消费者"
    );

    // ---- 断言 2:软水位的超出量有界 ----
    // 水位是 Relaxed 快照读的**软阈值**,允许滞后;但滞后应是「几个包」的量级,
    // 不该是无界的。给 8 个包的宽容度。
    let slack = 8;
    assert!(
        peak_queued <= MAX_QUEUED_PACKETS + slack,
        "积压包数峰值 {peak_queued} 超出水位 {MAX_QUEUED_PACKETS} 太多\
         (宽容 {slack} 包)—— 背压没有真正生效"
    );

    // ---- 断言 3:所有包都被处理,无丢失 ----
    let processed = graph.node_stats(0).unwrap().processed;
    assert_eq!(processed, n as u64, "背压路径不该丢包");

    // ---- 断言 4(核心):RSS 增长受水位约束,而非受总吞吐约束 ----
    let Some(base) = baseline else {
        println!("soak: 非 Linux 平台,跳过 RSS 曲线断言(水位与丢包断言仍然有效)");
        return;
    };
    let peak_rss = curve.iter().copied().max().unwrap_or(base);
    let growth_kb = peak_rss.saturating_sub(base);

    println!("soak: RSS 基线 {base} KiB → 峰值 {peak_rss} KiB(增长 {growth_kb} KiB)");
    println!("soak: RSS 曲线(KiB){curve:?}");

    // 允许「水位 + 32 MiB」的常数开销(分配器碎片、线程栈、测试自身)。
    // 关键在于这个界与 `n` **无关**:真有泄漏时增长会跟着 pushed_mib 走
    // (默认规模 250 MiB),与这里的上界差两个数量级,不会误判。
    let allowed_kb = (MAX_QUEUED_PACKETS * PACKET_BYTES / 1024) as u64 + 32 * 1024;
    assert!(
        growth_kb <= allowed_kb,
        "RSS 增长 {growth_kb} KiB 超过允许的 {allowed_kb} KiB。\
         本次共推入 {pushed_mib} MiB —— 若增长与吞吐同量级,说明包没有被释放\
         (水位读数可能仍然正常:那意味着某条路径漏了 on_dequeue 之外的释放)"
    );
}

/// **扇出 + 汇合(diamond)拓扑下的内存曲线** —— ADR #11 / §7.5 唯一要保护的那个形状。
///
/// ```text
///            ┌─► slow ─► s ─┐
///   in ──────┤               ├──► join(sync 对齐)
///            └─► fast ─► f ─┘
/// ```
///
/// 为什么必须单独测:`docs/design.md` §13.1 一直声称有一条「专门构造扇出汇合(diamond)
/// 拓扑 + 慢分支」的死锁回归 —— **实际并不存在**。全仓库每一个多输入节点都是从**图输入口**
/// 喂的,没有任何一处是内部边扇出后再汇合。也就是说 ADR #11「内部边不设硬上界」的论证
/// 本身此前是**断言而非实测**,而唯一的内存证据(上一条 soak)是单节点线性图。
///
/// 本测试同时回答三个问题:
///   1. **活性** —— 慢分支拖着,图仍能跑完(内部边无界 ⇒ 不形成循环等待);
///   2. **内存** —— RSS 增长仍受**水位**约束,而非受总吞吐约束(与线性图同一结论)。
///   3. **内部背压统计** —— join 每口的队列峰值不越界。
///
/// 用 `max_queued_packets`(按**个数**)而非字节水位:`Payload::byte_size()` 对
/// `Native` / `Foreign` 计 0,故字节水位只对内建 payload 有效,而个数水位对所有形态都成立
/// (`flow.h` 已注明这点)。这里用 Buffer payload,两种水位都能生效,但**断言挂在个数上**。
#[test]
#[ignore = "长跑压测:默认不进常规套件,用 --ignored 显式跑"]
fn watermark_bounds_memory_in_diamond_topology() {
    let _ = register_kernel::<SlowRelay>("SoakSlowRelay");
    let _ = register_kernel::<FastRelay>("SoakFastRelay");
    let _ = register_kernel::<JoinSink>("SoakJoinSink");
    let n = packets();

    // 一条图输入边被**两个**节点消费 = 真正的内部扇出;两路再汇到 join 的两个输入口。
    // join 用默认 sync 策略:必须两路在同一时间戳齐备才触发 —— 这正是 §7.5 里
    // 「D 要等 B 那一路」的那个 D。
    // 水位按个数:扇出后每包占 2 个队列槽(on_enqueue 是**每消费者**一次)。
    let cfg = format!(
        r#"
executors:
  - {{ name: "cpu", type: "ThreadPoolExecutor", num_threads: 3 }}
nodes:
  - {{ name: "slow", kernel: "SoakSlowRelay", executor: "cpu", input_ports: ["in"], output_ports: ["s"] }}
  - {{ name: "fast", kernel: "SoakFastRelay", executor: "cpu", input_ports: ["in"], output_ports: ["f"] }}
  - name: "join"
    kernel: "SoakJoinSink"
    executor: "cpu"
    input_ports: ["s", "f"]
    output_ports: []
    input_queues:
      packets: 2
input_ports: ["in"]
max_queue_size: 100000
max_queued_packets: {DIAMOND_MAX_QUEUED_PACKETS}
"#
    );

    let graph = Graph::from_yaml(&cfg).unwrap();
    graph.start().unwrap();
    let input = graph.input("in").unwrap();
    let shared = graph.shared_for_inspection();

    for i in 0..32 {
        input.send(big_packet(i)).unwrap();
    }
    std::thread::sleep(Duration::from_millis(50));
    let baseline = rss_kb();

    let mut curve: Vec<u64> = Vec::new();
    let mut peak_queued: usize = 0;
    std::thread::scope(|scope| {
        let input_ref = &input;
        let sender = scope.spawn(move || {
            for i in 32..n {
                input_ref
                    .send(big_packet(i))
                    .unwrap_or_else(|e| panic!("send #{i} failed: {e}"));
            }
        });
        let mut next_rss_sample = std::time::Instant::now();
        while !sender.is_finished() {
            peak_queued = peak_queued.max(shared.total_queued());
            if std::time::Instant::now() >= next_rss_sample {
                if let Some(kb) = rss_kb() {
                    curve.push(kb);
                }
                next_rss_sample += Duration::from_millis(100);
            }
            std::thread::sleep(Duration::from_micros(25));
        }
        sender.join().unwrap();
    });

    graph.close_all_inputs();
    // 活性断言:慢分支拖着,但内部边无界 ⇒ 不该形成循环等待。若哪天给内部边加了
    // 阻塞式硬上界,这里就是第一个挂住的地方 —— 那正是 ADR #11 要防的东西。
    graph
        .wait_done_timeout(Duration::from_secs(300))
        .expect("diamond 必须能跑完 —— 挂住就说明扇出汇合形成了循环等待");

    let pushed_mib = (n as u64 * PACKET_BYTES as u64) / (1024 * 1024);
    let fired = graph.counter_value("join.fired");
    println!("diamond: {n} packets × {PACKET_BYTES} B = {pushed_mib} MiB pushed");
    println!("diamond: join 触发 {fired} 次(每次消费两路各一包)");
    println!("diamond: peak total_queued = {peak_queued} 槽(水位 64)");
    for port in 0..2 {
        let stats = graph.input_queue_stats(2, port).unwrap();
        println!(
            "diamond: join.{} peak={}/{}B blocks={} total={}us",
            stats.port_name,
            stats.peak_queued_packets,
            stats.peak_queued_bytes,
            stats.block_events,
            stats.total_blocked_us,
        );
        assert!(stats.peak_queued_packets <= 2);
        assert!(stats.peak_queued_bytes <= (2 * PACKET_BYTES) as u64);
    }
    let watermark = input.backpressure_stats();
    println!(
        "diamond: watermark blocks={} total={}us",
        watermark.block_events, watermark.total_blocked_us
    );
    assert!(
        watermark.block_events > 0,
        "长跑慢分支 diamond 应触发图输入水位背压"
    );

    // 汇合点必须把每个时间戳都对齐处理掉 —— 无丢失、无错配。
    assert_eq!(
        fired, n as i64,
        "sync 汇合应对齐处理全部 {n} 个时间戳,实际 {fired}"
    );
    let Some(base) = baseline else {
        println!("diamond: 非 Linux,跳过 RSS 断言(活性与无丢失断言仍有效)");
        return;
    };
    let peak_rss = curve.iter().copied().max().unwrap_or(base);
    let growth_kb = peak_rss.saturating_sub(base);
    println!("diamond: RSS 基线 {base} KiB → 峰值 {peak_rss} KiB(增长 {growth_kb} KiB)");
    println!("diamond: RSS 曲线(KiB){curve:?}");

    // 64 槽 × 128 KiB = 8 MiB 的在途上界,加 32 MiB 常数开销(分配器 / 三个线程栈 /
    // 扇出时同一 payload 被两路共享故实际更省)。关键仍是**该界与 n 无关**。
    let allowed_kb = DIAMOND_MAX_QUEUED_PACKETS as u64 * (PACKET_BYTES as u64 / 1024) + 32 * 1024;
    assert!(
        growth_kb <= allowed_kb,
        "diamond 下 RSS 增长 {growth_kb} KiB 超过允许的 {allowed_kb} KiB。\
         本次推入 {pushed_mib} MiB —— 若增长与吞吐同量级,说明扇出/汇合路径上有包没被释放"
    );
}

// ===========================================================================
// Phase 3 · v0.13.0 Production Soak Scenarios
// ===========================================================================

/// Lossy slow consumer for drop_oldest overdrive soak.
/// Drops payload immediately, verifies strictly increasing timestamps, and paces
/// slightly so the fast producer continuously exercises eviction.
#[derive(Default)]
struct MonotonicLossyConsumer {
    last_ts: Option<i64>,
    non_monotonic: u64,
}

impl Kernel for MonotonicLossyConsumer {
    fn begin_run(&mut self, _cc: &mut KernelCtx) -> lamflow::Result<()> {
        self.last_ts = None;
        self.non_monotonic = 0;
        Ok(())
    }

    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        let ts = cc.input_timestamp().0;
        let _pkt = cc.take_input(0);
        if let Some(prev) = self.last_ts {
            if ts <= prev {
                self.non_monotonic += 1;
                cc.counter_add("lossy.non_monotonic", 1);
            }
        }
        self.last_ts = Some(ts);
        cc.counter_add("lossy.processed", 1);
        std::thread::sleep(Duration::from_micros(250));
        Ok(())
    }
}

/// Fault-injecting tagger for on_error: skip soak.
/// - Every 97th packet panics (caught by engine unwind barrier).
/// - Every 5th packet returns Err (skipped by on_error: skip).
/// - Remaining packets are tagged with metadata `score` for downstream routing.
#[derive(Default)]
struct FaultyRouterTagger;

impl Kernel for FaultyRouterTagger {
    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        let ts = cc.input_timestamp().0;
        let mut pkt = cc.take_input(0);
        if ts % 97 == 0 {
            panic!("synthetic panic on ts={ts}");
        }
        if ts % 5 == 0 {
            return Err(cc.fail(&format!("synthetic error on ts={ts}")));
        }
        let score = if ts % 2 == 0 { 0.9 } else { 0.2 };
        pkt.set_metadata("score", score);
        cc.emit(0, pkt)
    }
}

/// Fast sink that immediately drops incoming payload and counts deliveries.
#[derive(Default)]
struct CountingDropSink {
    counter_name: String,
}

impl Kernel for CountingDropSink {
    fn initialize(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        self.counter_name = cc.option_str("counter", "sink.count").to_string();
        Ok(())
    }

    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        let _pkt = cc.take_input(0);
        cc.counter_add(&self.counter_name, 1);
        Ok(())
    }
}

/// Live-option-aware consumer used for repeated reset() + cancel() + options churn soak.
#[derive(Default)]
struct ChurnConsumer {
    delay_us: u64,
    option_updates: u64,
}

impl Kernel for ChurnConsumer {
    fn initialize(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        self.delay_us = cc.option_i64("delay_us", 0).max(0) as u64;
        Ok(())
    }

    fn on_options_updated(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        self.delay_us = cc.option_i64("delay_us", 0).max(0) as u64;
        self.option_updates += 1;
        cc.counter_add("churn.opt_updates", 1);
        Ok(())
    }

    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        let _pkt = cc.take_input(0);
        cc.counter_add("churn.processed", 1);
        if self.delay_us > 0 {
            std::thread::sleep(Duration::from_micros(self.delay_us));
        }
        Ok(())
    }
}

/// Scheduler v2 batch + sticky context + cooperative streaming (1-to-N) kernel.
/// Consumes a batch of driving buffers + sticky context buffer and yields 3
/// 32 KiB chunks per batch via `continue_streaming()` so barge-in cancel() and
/// RSS flatness are both exercised under sustained load.
#[derive(Default)]
struct V2BatchStickyStreamer {
    last_out_ts: Option<i64>,
}

impl Kernel for V2BatchStickyStreamer {
    fn begin_run(&mut self, _cc: &mut KernelCtx) -> lamflow::Result<()> {
        self.last_out_ts = None;
        Ok(())
    }

    fn process(&mut self, cc: &mut KernelCtx) -> lamflow::Result<()> {
        let step = cc.continuation_step();
        let batch_len = cc.input_count(0);
        let sticky_bytes = cc
            .input(1)
            .and_then(|p| p.as_builtin())
            .and_then(|b| match b {
                Builtin::Buffer(buf) => Some(buf.bytes.len()),
                _ => None,
            })
            .unwrap_or(0);
        if step == 0 {
            cc.counter_add("v2.batches", 1);
            cc.counter_add("v2.batch_items", batch_len as i64);
            if sticky_bytes > 0 {
                cc.counter_add("v2.sticky_hits", 1);
            }
        }
        let base_ts = cc.input_timestamp().0;
        let out_ts = match self.last_out_ts {
            Some(prev) => base_ts.max(prev + 1),
            None => base_ts,
        };
        self.last_out_ts = Some(out_ts);

        let mut chunk = BufferData::new(&[(32 * 1024) as i64], 0).unwrap();
        chunk.bytes.fill(((out_ts + step as i64) & 0xFF) as u8);
        cc.emit(
            0,
            Packet::from_builtin(Builtin::Buffer(chunk)).at(Timestamp(out_ts)),
        )?;
        cc.counter_add("v2.chunks_emitted", 1);

        if step < 2 {
            cc.continue_streaming();
        }
        Ok(())
    }
}

/// Lossy `drop_oldest` overdrive soak.
///
/// Proves that flooding a slow consumer under `input_queues: { packets: 4, overflow: drop_oldest }`:
/// 1. Actively evicts stale payloads (`dropped_packets > 0`);
/// 2. Preserves strict packet conservation (`processed + dropped == n`) and monotonic timestamps;
/// 3. Immediately frees every evicted 128 KiB `BufferData` so RSS stays flat across 250 MiB–1 GiB.
#[test]
#[ignore = "长跑压测:默认不进常规套件,用 --ignored 显式跑"]
fn lossy_drop_oldest_overdrive_bounds_memory_and_preserves_monotonicity() {
    let _ = register_kernel::<MonotonicLossyConsumer>("SoakMonotonicLossyConsumer");
    let n = packets();
    const FIXED_CAP: usize = 4;

    let cfg = format!(
        r#"
executors:
  - {{ name: "cpu", type: "ThreadPoolExecutor", num_threads: 1 }}
nodes:
  - name: "consumer"
    kernel: "SoakMonotonicLossyConsumer"
    executor: "cpu"
    input_ports: ["in"]
    output_ports: []
    input_queues: {{ packets: {FIXED_CAP}, overflow: drop_oldest }}
input_ports: ["in"]
"#
    );

    let graph = Graph::from_yaml(&cfg).unwrap();
    graph.start().unwrap();
    let input = graph.input("in").unwrap();

    for i in 0..32 {
        input.send(big_packet(i)).unwrap();
    }
    std::thread::sleep(Duration::from_millis(20));
    let baseline = rss_kb();

    let mut curve: Vec<u64> = Vec::new();
    let mut next_rss_sample = std::time::Instant::now();
    for i in 32..n {
        input
            .send(big_packet(i))
            .unwrap_or_else(|e| panic!("lossy send #{i} failed: {e}"));
        if i % 64 == 0 && std::time::Instant::now() >= next_rss_sample {
            if let Some(kb) = rss_kb() {
                curve.push(kb);
            }
            next_rss_sample = std::time::Instant::now() + Duration::from_millis(50);
        }
    }

    graph.close_all_inputs();
    graph
        .wait_done_timeout(Duration::from_secs(120))
        .expect("lossy drop_oldest soak must terminate");

    let processed = graph.counter_value("lossy.processed") as u64;
    let non_monotonic = graph.counter_value("lossy.non_monotonic") as u64;
    let dropped = graph.dropped_count("in").unwrap_or(0);
    let pushed_mib = (n as u64 * PACKET_BYTES as u64) / (1024 * 1024);

    println!(
        "lossy soak: {n} packets ({pushed_mib} MiB) -> processed={processed}, dropped={dropped}, non_monotonic={non_monotonic}"
    );
    assert_eq!(
        non_monotonic, 0,
        "lossy consumer must never observe out-of-order timestamps"
    );
    assert!(processed > 0, "lossy consumer must process packets");
    assert!(dropped > 0, "overdrive must trigger drop_oldest evictions");
    assert_eq!(
        processed + dropped,
        n as u64,
        "packet conservation violated: processed({processed}) + dropped({dropped}) != {n}"
    );
    assert!(graph.cleanup_report().is_empty());

    let Some(base) = baseline else {
        return;
    };
    let peak_rss = curve.iter().copied().max().unwrap_or(base);
    let growth_kb = peak_rss.saturating_sub(base);
    println!("lossy soak: RSS baseline {base} KiB -> peak {peak_rss} KiB (growth {growth_kb} KiB)");
    let allowed_kb = (FIXED_CAP * PACKET_BYTES / 1024) as u64 + 32 * 1024;
    assert!(
        growth_kb <= allowed_kb,
        "lossy drop_oldest RSS growth {growth_kb} KiB exceeded {allowed_kb} KiB after pushing {pushed_mib} MiB"
    );
}

/// Sustained fault isolation (`on_error: skip` catching both `Err` and panics)
/// chained into conditional `type: route` branching.
///
/// Proves that repeated kernel failures + unwinds + metadata routing neither
/// wedge timestamp bounds nor leak 128 KiB buffers across high throughput.
#[test]
#[ignore = "长跑压测:默认不进常规套件,用 --ignored 显式跑"]
fn fault_isolation_skip_panic_and_route_branching_bounds_memory() {
    let _ = register_kernel::<FaultyRouterTagger>("SoakFaultyRouterTagger");
    let _ = register_kernel::<CountingDropSink>("SoakCountingDropSink");
    let n = packets().min(4000);

    let cfg = r#"
executors:
  - { name: "cpu", type: "ThreadPoolExecutor", num_threads: 2 }
nodes:
  - name: "tagger"
    kernel: "SoakFaultyRouterTagger"
    executor: "cpu"
    input_ports: ["in"]
    output_ports: ["tagged"]
    on_error: "skip"
  - name: "router"
    type: "route"
    executor: "cpu"
    input_ports: ["tagged"]
    output_ports: ["high", "low"]
    mode: "first"
    routes:
      - to: "high"
        when: { metadata: "score", op: "gte", value: 0.7 }
      - to: "low"
        default: true
  - name: "high_sink"
    kernel: "SoakCountingDropSink"
    executor: "cpu"
    input_ports: ["high"]
    output_ports: []
    options: { counter: "fault.high" }
  - name: "low_sink"
    kernel: "SoakCountingDropSink"
    executor: "cpu"
    input_ports: ["low"]
    output_ports: []
    options: { counter: "fault.low" }
input_ports: ["in"]
max_queued_packets: 64
"#;

    let graph = Graph::from_yaml(cfg).unwrap();
    graph.start().unwrap();
    let input = graph.input("in").unwrap();

    for i in 0..32 {
        input.send(big_packet(i)).unwrap();
    }
    std::thread::sleep(Duration::from_millis(30));
    let baseline = rss_kb();

    let mut curve: Vec<u64> = Vec::new();
    let mut next_rss_sample = std::time::Instant::now();
    for i in 32..n {
        input
            .send(big_packet(i))
            .unwrap_or_else(|e| panic!("fault soak send #{i} failed: {e}"));
        if i % 64 == 0 && std::time::Instant::now() >= next_rss_sample {
            if let Some(kb) = rss_kb() {
                curve.push(kb);
            }
            next_rss_sample = std::time::Instant::now() + Duration::from_millis(50);
        }
    }

    graph.close_all_inputs();
    graph
        .wait_done_timeout(Duration::from_secs(120))
        .expect("fault isolation soak must terminate cleanly despite errors & panics");

    let mut expected_high = 0i64;
    let mut expected_low = 0i64;
    let mut expected_skipped = 0u64;
    for ts in 0..n as i64 {
        if ts % 97 == 0 || ts % 5 == 0 {
            expected_skipped += 1;
        } else if ts % 2 == 0 {
            expected_high += 1;
        } else {
            expected_low += 1;
        }
    }

    let actual_high = graph.counter_value("fault.high");
    let actual_low = graph.counter_value("fault.low");
    let tagger_stats = graph.node_stats(0).unwrap();
    let pushed_mib = (n as u64 * PACKET_BYTES as u64) / (1024 * 1024);

    println!(
        "fault soak: {n} packets ({pushed_mib} MiB) -> high={actual_high}/{expected_high}, low={actual_low}/{expected_low}, tagger.errors={}/{expected_skipped}",
        tagger_stats.errors
    );
    assert_eq!(actual_high, expected_high, "high route count mismatch");
    assert_eq!(actual_low, expected_low, "low route count mismatch");
    assert_eq!(
        tagger_stats.errors, expected_skipped,
        "tagger error/panic skip count mismatch"
    );
    assert_eq!(graph.termination(), Some(lamflow::RunTermination::Normal));
    assert!(graph.cleanup_report().is_empty());

    let Some(base) = baseline else {
        return;
    };
    let peak_rss = curve.iter().copied().max().unwrap_or(base);
    let growth_kb = peak_rss.saturating_sub(base);
    println!("fault soak: RSS baseline {base} KiB -> peak {peak_rss} KiB (growth {growth_kb} KiB)");
    let allowed_kb = (64 * PACKET_BYTES / 1024) as u64 + 48 * 1024;
    assert!(
        growth_kb <= allowed_kb,
        "fault isolation RSS growth {growth_kb} KiB exceeded {allowed_kb} KiB after {pushed_mib} MiB"
    );
}

/// Multi-cycle `start -> live options + traffic -> normal/cancel -> wait_done -> reset()` soak.
///
/// Runs 25 full cycles on the same Graph instance (alternating normal drain and
/// mid-flight `cancel()` while mutating live node options), proving zero leaked
/// buffers, threads, or stale per-run counters across `reset()`.
#[test]
#[ignore = "长跑压测:默认不进常规套件,用 --ignored 显式跑"]
fn repeated_reset_cancel_and_live_options_churn_bounds_memory() {
    let _ = register_kernel::<ChurnConsumer>("SoakChurnConsumer");
    const CYCLES: usize = 25;
    let packets_per_cycle = (packets() / 10).clamp(120, 400);

    let cfg = r#"
executors:
  - { name: "cpu", type: "ThreadPoolExecutor", num_threads: 2 }
nodes:
  - name: "worker"
    kernel: "SoakChurnConsumer"
    executor: "cpu"
    input_ports: ["in"]
    output_ports: []
    options: { delay_us: 0 }
input_ports: ["in"]
max_queued_packets: 32
"#;

    let graph = Graph::from_yaml(cfg).unwrap();
    let mut baseline: Option<u64> = None;
    let mut curve: Vec<u64> = Vec::new();
    let mut total_pushed: usize = 0;

    for cycle in 0..CYCLES {
        graph.start().unwrap();
        let input = graph.input("in").unwrap();
        let cancel_midway = cycle % 3 == 1;
        if cancel_midway {
            graph
                .update_node_options("worker", r#"{"delay_us": 200}"#)
                .unwrap();
        } else {
            graph
                .update_node_options("worker", r#"{"delay_us": 0}"#)
                .unwrap();
        }

        let mut sent_this_cycle = 0usize;
        for i in 0..packets_per_cycle {
            if i == packets_per_cycle / 2 {
                let _ = graph.update_node_options(
                    "worker",
                    if cancel_midway {
                        r#"{"delay_us": 100}"#
                    } else {
                        r#"{"delay_us": 10}"#
                    },
                );
            }
            if cancel_midway && i == packets_per_cycle / 3 {
                graph.cancel();
            }
            if input.send(big_packet(i)).is_err() {
                break;
            }
            sent_this_cycle += 1;
        }
        total_pushed += sent_this_cycle;
        graph.close_all_inputs();
        let wait_res = graph.wait_done_timeout(Duration::from_secs(60));
        if cancel_midway {
            assert!(
                matches!(wait_res, Err(lamflow::Error::Cancelled)),
                "cycle {cycle} expected Cancelled, got {wait_res:?}"
            );
        } else {
            wait_res.unwrap_or_else(|e| panic!("cycle {cycle} wait_done failed: {e}"));
        }

        let expected_term = if cancel_midway {
            lamflow::RunTermination::Cancelled
        } else {
            lamflow::RunTermination::Normal
        };
        assert_eq!(
            graph.termination(),
            Some(expected_term),
            "cycle {cycle} unexpected termination"
        );
        assert!(
            graph.cleanup_report().is_empty(),
            "cycle {cycle} cleanup report was not empty"
        );
        if !cancel_midway {
            assert_eq!(
                graph.counter_value("churn.processed"),
                sent_this_cycle as i64,
                "normal cycle {cycle} must process every sent packet"
            );
        }

        if cycle == 2 {
            baseline = rss_kb();
        } else if cycle > 2 {
            if let Some(kb) = rss_kb() {
                curve.push(kb);
            }
        }

        graph
            .reset()
            .unwrap_or_else(|e| panic!("cycle {cycle} reset() failed: {e}"));
    }

    let pushed_mib = (total_pushed as u64 * PACKET_BYTES as u64) / (1024 * 1024);
    println!(
        "reset/churn soak: {CYCLES} cycles, {total_pushed} packets ({pushed_mib} MiB) pushed cleanly"
    );

    let Some(base) = baseline else {
        return;
    };
    let peak_rss = curve.iter().copied().max().unwrap_or(base);
    let growth_kb = peak_rss.saturating_sub(base);
    println!(
        "reset/churn soak: RSS baseline {base} KiB -> peak {peak_rss} KiB (growth {growth_kb} KiB)"
    );
    let allowed_kb = (32 * PACKET_BYTES / 1024) as u64 + 32 * 1024;
    assert!(
        growth_kb <= allowed_kb,
        "reset/churn RSS growth {growth_kb} KiB exceeded {allowed_kb} KiB across {CYCLES} cycles ({pushed_mib} MiB)"
    );
}

/// Scheduler v2 soak combining `sticky_inputs`, `batch` with `max_wait_ms`,
/// cooperative `continue_streaming()` 1-to-N generation, and barge-in `cancel()` + `reset()`.
#[test]
#[ignore = "长跑压测:默认不进常规套件,用 --ignored 显式跑"]
fn scheduler_v2_batch_sticky_streaming_barge_in_bounds_memory() {
    let _ = register_kernel::<V2BatchStickyStreamer>("SoakV2BatchStickyStreamer");
    let _ = register_kernel::<CountingDropSink>("SoakCountingDropSink");
    let n = packets().min(2000);

    let cfg = r#"
executors:
  - { name: "cpu", type: "ThreadPoolExecutor", num_threads: 2 }
nodes:
  - name: "streamer"
    kernel: "SoakV2BatchStickyStreamer"
    executor: "cpu"
    input_ports: ["driving", "ctx"]
    output_ports: ["chunks"]
    sticky_inputs: ["ctx"]
    input_policy: { type: batch, capacity: 4, max_wait_ms: 5 }
  - name: "sink"
    kernel: "SoakCountingDropSink"
    executor: "cpu"
    input_ports: ["chunks"]
    output_ports: []
    options: { counter: "v2.sink_received" }
input_ports: ["driving", "ctx"]
max_queued_packets: 64
"#;

    let graph = Graph::from_yaml(cfg).unwrap();

    // Run 1: sustained normal batched + sticky + 1-to-3 streaming throughput.
    graph.start().unwrap();
    let driving = graph.input("driving").unwrap();
    let ctx = graph.input("ctx").unwrap();

    ctx.send(big_packet(0)).unwrap();
    for i in 1..=32 {
        driving.send(big_packet(i)).unwrap();
    }
    std::thread::sleep(Duration::from_millis(30));
    let baseline = rss_kb();

    let mut curve: Vec<u64> = Vec::new();
    let mut next_rss_sample = std::time::Instant::now();
    for i in 33..=n {
        if i % 200 == 0 {
            ctx.send(big_packet(i)).unwrap();
        }
        driving
            .send(big_packet(i))
            .unwrap_or_else(|e| panic!("v2 soak send #{i} failed: {e}"));
        if i % 64 == 0 && std::time::Instant::now() >= next_rss_sample {
            if let Some(kb) = rss_kb() {
                curve.push(kb);
            }
            next_rss_sample = std::time::Instant::now() + Duration::from_millis(50);
        }
    }

    graph.close_all_inputs();
    graph
        .wait_done_timeout(Duration::from_secs(120))
        .expect("v2 soak normal run must finish");

    let batches = graph.counter_value("v2.batches");
    let items = graph.counter_value("v2.batch_items");
    let sticky_hits = graph.counter_value("v2.sticky_hits");
    let emitted = graph.counter_value("v2.chunks_emitted");
    let received = graph.counter_value("v2.sink_received");
    println!(
        "v2 soak run1: items={items}/{n}, batches={batches}, sticky_hits={sticky_hits}, chunks={emitted}, sink={received}"
    );
    assert_eq!(
        items, n as i64,
        "every driving packet must be accounted for in batches"
    );
    assert_eq!(
        sticky_hits, batches,
        "sticky context must be present for every batch"
    );
    assert_eq!(emitted, batches * 3, "each batch must stream 3 chunks");
    assert_eq!(received, emitted, "sink must receive every streamed chunk");
    assert_eq!(graph.termination(), Some(lamflow::RunTermination::Normal));
    assert!(graph.cleanup_report().is_empty());

    // Run 2: reset -> mid-stream barge-in cancel() -> clean reset -> short normal run.
    graph.reset().unwrap();
    graph.start().unwrap();
    let driving2 = graph.input("driving").unwrap();
    let ctx2 = graph.input("ctx").unwrap();
    ctx2.send(big_packet(0)).unwrap();
    for i in 1..=200 {
        if i == 60 {
            graph.cancel();
        }
        if driving2.send(big_packet(i)).is_err() {
            break;
        }
    }
    graph.close_all_inputs();
    let barge_res = graph.wait_done_timeout(Duration::from_secs(60));
    assert!(
        matches!(barge_res, Err(lamflow::Error::Cancelled)),
        "v2 soak barge-in cancel expected Cancelled, got {barge_res:?}"
    );
    assert_eq!(
        graph.termination(),
        Some(lamflow::RunTermination::Cancelled)
    );
    assert!(graph.cleanup_report().is_empty());

    // Run 3: post-barge-in clean recovery proves no lingering streaming/sticky state.
    graph.reset().unwrap();
    graph.start().unwrap();
    let driving3 = graph.input("driving").unwrap();
    let ctx3 = graph.input("ctx").unwrap();
    ctx3.send(big_packet(1)).unwrap();
    for i in 1..=12 {
        driving3.send(big_packet(i)).unwrap();
    }
    graph.close_all_inputs();
    graph
        .wait_done_timeout(Duration::from_secs(60))
        .expect("v2 soak post-cancel recovery run must finish");
    assert_eq!(graph.counter_value("v2.batch_items"), 12);
    assert_eq!(graph.termination(), Some(lamflow::RunTermination::Normal));
    assert!(graph.cleanup_report().is_empty());

    let Some(base) = baseline else {
        return;
    };
    let peak_rss = curve.iter().copied().max().unwrap_or(base);
    let growth_kb = peak_rss.saturating_sub(base);
    let pushed_mib = (n as u64 * PACKET_BYTES as u64) / (1024 * 1024);
    println!(
        "v2 soak: RSS baseline {base} KiB -> peak {peak_rss} KiB (growth {growth_kb} KiB over {pushed_mib} MiB)"
    );
    let allowed_kb = (64 * PACKET_BYTES / 1024) as u64 + 48 * 1024;
    assert!(
        growth_kb <= allowed_kb,
        "scheduler v2 soak RSS growth {growth_kb} KiB exceeded {allowed_kb} KiB"
    );
}
