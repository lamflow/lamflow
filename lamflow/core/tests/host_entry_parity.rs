use lamflow::ffi::*;
use lamflow::status::code;
use lamflow::{register_kernel, Graph, Kernel, KernelCtx, Result};
use std::ffi::{c_void, CString};
use std::sync::Once;

#[derive(Default)]
struct Relay;
impl Kernel for Relay {
    fn process(&mut self, c: &mut KernelCtx) -> Result<()> {
        c.forward(0, 0)
    }
}
fn yaml() -> CString {
    static ONCE: Once = Once::new();
    ONCE.call_once(|| register_kernel::<Relay>("HostEntryRelay").unwrap());
    CString::new(
        "nodes:
  - {name: n, kernel: HostEntryRelay, input_ports: [in], output_ports: [out]}
input_ports: [in]
output_ports: [out]
",
    )
    .unwrap()
}
unsafe extern "C" fn observer(_: *mut c_void, _: LamFlowPacket) {}

#[test]
fn rust_and_c_observers_reject_registration_after_start() {
    let yaml = yaml();
    let graph = Graph::from_yaml(yaml.to_str().unwrap()).unwrap();
    graph.observe("out", |_| {}).unwrap();
    graph.observe_with_timestamp_bounds("out", |_| {}).unwrap();
    graph.start().unwrap();
    assert_eq!(
        graph.observe("out", |_| {}).unwrap_err().code(),
        code::STATE
    );
    assert_eq!(
        graph
            .observe_with_timestamp_bounds("out", |_| {})
            .unwrap_err()
            .code(),
        code::STATE
    );
    graph.close_all_inputs();
    graph.wait_done().unwrap();
    unsafe {
        let graph = lamflow_graph_new();
        let out = CString::new("out").unwrap();
        assert_eq!(lamflow_graph_init_from_yaml(graph, yaml.as_ptr()), code::OK);
        for bounds in [false, true] {
            assert_eq!(
                lamflow_graph_observe_ex(
                    graph,
                    out.as_ptr(),
                    bounds,
                    Some(observer),
                    std::ptr::null_mut()
                ),
                code::OK
            );
        }
        assert_eq!(lamflow_graph_start(graph), code::OK);
        for bounds in [false, true] {
            assert_eq!(
                lamflow_graph_observe_ex(
                    graph,
                    out.as_ptr(),
                    bounds,
                    Some(observer),
                    std::ptr::null_mut()
                ),
                code::STATE
            );
        }
        lamflow_graph_close_all_inputs(graph);
        assert_eq!(lamflow_graph_wait_done_timeout(graph, 2000), code::OK);
        assert_eq!(
            lamflow_graph_observe(graph, out.as_ptr(), Some(observer), std::ptr::null_mut()),
            code::STATE
        );
        lamflow_graph_free(graph);
    }
}

#[test]
fn c_input_uses_shared_send_close_and_handle_lifetime_rules() {
    unsafe {
        let graph = lamflow_graph_new();
        let yaml = yaml();
        let input_name = CString::new("in").unwrap();
        let output_name = CString::new("out").unwrap();
        assert_eq!(lamflow_graph_init_from_yaml(graph, yaml.as_ptr()), code::OK);
        let input = lamflow_graph_input(graph, input_name.as_ptr());
        let output = lamflow_graph_add_poller(graph, output_name.as_ptr());
        assert!(!input.is_null() && !output.is_null());
        assert_eq!(lamflow_graph_start(graph), code::OK);
        assert_eq!(
            lamflow_input_send(input, lamflow_packet_from_i64(1, 0)),
            code::OK
        );
        assert_eq!(
            lamflow_input_try_send(input, lamflow_packet_from_i64(2, 1)),
            code::OK
        );
        assert_eq!(
            lamflow_graph_add_packet(graph, input_name.as_ptr(), lamflow_packet_from_i64(3, 2)),
            code::OK
        );
        lamflow_input_close(input);
        assert_eq!(lamflow_graph_wait_done_timeout(graph, 2000), code::OK);
        lamflow_graph_free(graph);
        for _ in 0..3 {
            let mut packet = LamFlowPacket::default();
            assert_eq!(lamflow_poller_next_status(output, &mut packet), code::OK);
            lamflow_packet_drop(&mut packet);
        }
        let mut packet = LamFlowPacket::default();
        assert_eq!(
            lamflow_poller_next_status(output, &mut packet),
            code::CLOSED
        );
        assert_ne!(
            lamflow_input_send(input, lamflow_packet_from_i64(4, 3)),
            code::OK
        );
        lamflow_input_close(input);
        lamflow_input_free(input);
        lamflow_poller_free(output);
    }
}
