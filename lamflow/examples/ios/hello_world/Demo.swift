// Demo.swift —— iOS 上用 Swift 调用引擎(通过 module.modulemap 暴露的 C 模块 LamFlowC)。
//
// flow.h 是纯 C ABI,Swift 直接调,无需 Obj-C 桥。跨界数据用内建类型(这里 I64),
// 与 C++/Kotlin/Python 侧一致。真实相机/推理场景把每帧按 LAMFLOW_TYPE_BUFFER 送入。
//
// 日志:引擎(core + 算子)日志经 lamflow_set_log_callback 透出 —— 这里装一个 os_log sink,
// 把它接到 iOS 系统日志。引擎侧零平台依赖,平台适配在宿主(本文件)这一层。

import LamFlowC
import os

private let lamflowLogger = Logger(subsystem: "com.lamflow.demo", category: "engine")

// 顶层 @convention(c) 回调:不捕获上下文,才能作为 C 函数指针传给引擎。
private func lamflowLogSink(_ user: UnsafeMutableRawPointer?,
                           _ level: LamFlowLogLevel,
                           _ msg: UnsafePointer<CChar>?) {
    let text = msg.map { String(cString: $0) } ?? ""
    let type: OSLogType
    if level == LAMFLOW_LOG_ERROR { type = .error }
    else if level == LAMFLOW_LOG_INFO { type = .info }
    else if level == LAMFLOW_LOG_DEBUG { type = .debug }
    else { type = .default }  // WARN 等
    lamflowLogger.log(level: type, "\(text, privacy: .public)")
}

enum LamFlow {
    /// 把引擎日志接到 iOS os_log(core + 算子日志都走这一个 sink)。幂等。
    static func installLogging() { lamflow_set_log_callback(lamflowLogSink, nil) }

    /// 最小管线 in --ScaleKernel(factor)--> out:返回每个输入的 factor 倍。
    static func runScale(_ inputs: [Int64], factor: Int64) -> [Int64] {
        installLogging()
        precondition(lamflow_abi_version() == UInt32(LAMFLOW_ABI_VERSION), "ABI mismatch")
        guard let g = lamflow_graph_new() else { fatalError("graph_new") }
        defer { lamflow_graph_free(g) }

        let yaml = """
        nodes:
          - name: "scale"
            kernel: "ScaleKernel"
            input_ports: ["in"]
            output_ports: ["out"]
            options: { factor: \(factor) }
        input_ports: ["in"]
        output_ports: ["out"]
        """
        guard lamflow_graph_init_from_yaml(g, yaml) == LAMFLOW_OK else {
            fatalError(String(cString: lamflow_last_error()))
        }

        guard let poller = lamflow_graph_add_poller(g, "out"),
              lamflow_graph_start(g) == LAMFLOW_OK else { fatalError("start") }
        defer { lamflow_poller_free(poller) }

        let input = lamflow_graph_input(g, "in")
        defer { lamflow_input_free(input) }

        var out: [Int64] = []
        for (i, v) in inputs.enumerated() {
            _ = lamflow_input_send(input, lamflow_packet_from_i64(v, Int64(i)))
            var pkt = LamFlowPacket()
            if lamflow_poller_next(poller, &pkt) {
                var r: Int64 = 0
                if lamflow_packet_as_i64(&pkt, &r) { out.append(r) }
                lamflow_packet_drop(&pkt)  // 语义 3:poller 移交所有权,必须释放
            }
        }
        lamflow_graph_close_all_inputs(g)
        lamflow_graph_wait_done(g)
        return out
    }
}

// 用法:
//   let out = LamFlow.runScale([1, 2, 3], factor: 2)   // → [2, 4, 6];引擎日志自动进 os_log
//   print(out)
