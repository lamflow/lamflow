#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "lamflow/flow.h"

namespace {
LamFlowStatus TryGraphWithKernel(const char* kernel) {
  char yaml[512];
  std::snprintf(yaml, sizeof(yaml),
                "nodes:\n"
                "  - { name: probe, kernel: %s, input_ports: [in], "
                "output_ports: [out] }\n"
                "input_ports: [in]\n"
                "output_ports: [out]\n",
                kernel);
  LamFlowGraph* graph = lamflow_graph_new();
  if (graph == nullptr)
    return LAMFLOW_ERR_STATE;
  const LamFlowStatus status = lamflow_graph_init_from_yaml(graph, yaml);
  lamflow_graph_free(graph);
  return status;
}
} // namespace

int main() {
  const char* type_name = "lamflow.test.DynamicBoundary";
  const uint64_t type_id = lamflow_type_id(type_name);
  if (type_id == 0) {
    std::fprintf(stderr, "lamflow_type_id failed: %s\n", lamflow_last_error());
    return 1;
  }
  if (lamflow_register_type_descriptor(type_id, type_name, 16, 8) != LAMFLOW_OK ||
      lamflow_register_type_descriptor(type_id, type_name, 16, 8) != LAMFLOW_OK) {
    std::fprintf(stderr, "type descriptor registration failed: %s\n", lamflow_last_error());
    return 2;
  }
  if (lamflow_type_size(type_id) != 16 || lamflow_type_align(type_id) != 8) {
    std::fprintf(stderr, "registered type descriptor is not queryable\n");
    return 3;
  }
  if (lamflow_register_type_descriptor(type_id, type_name, 24, 8) == LAMFLOW_OK) {
    std::fprintf(stderr, "conflicting type layout was accepted\n");
    return 4;
  }
  if (lamflow_register_type_descriptor(type_id + 1, type_name, 16, 8) == LAMFLOW_OK) {
    std::fprintf(stderr, "noncanonical type id was accepted\n");
    return 5;
  }

  const char* removed_kernels[] = {
      "NormalizeKernel", "FeedbackAddKernel", "BatchSumKernel",
      "StringifyKernel", "AbiProbeKernel",
  };
  for (const char* kernel : removed_kernels) {
    const LamFlowStatus status = TryGraphWithKernel(kernel);
    if (status != LAMFLOW_ERR_NOT_FOUND) {
      std::fprintf(stderr, "%s should not be registered, got status %d\n",
                   kernel, status);
      return 6;
    }
  }

  LamFlowGraph* graph = lamflow_graph_new();
  if (graph == nullptr) {
    std::fprintf(stderr, "lamflow_graph_new failed: %s\n", lamflow_last_error());
    return 6;
  }
  const char* yaml = R"(
nodes:
  - { name: pass, kernel: PassThroughKernel, input_ports: [in], output_ports: [out] }
input_ports: [in]
output_ports: [out]
)";
  const LamFlowStatus status = lamflow_graph_init_from_yaml(graph, yaml);
  if (status != LAMFLOW_OK) {
    std::fprintf(stderr, "automatic kernel registration failed: %s\n", lamflow_last_error());
    lamflow_graph_free(graph);
    return 7;
  }
  lamflow_graph_free(graph);

  // Verify SinkKernel resets its internal packet count across Graph::reset().
  {
    std::vector<std::string> logs;
    auto capture_log = [](void* user, LamFlowLogLevel, const char* msg) {
      if (user && msg) static_cast<std::vector<std::string>*>(user)->emplace_back(msg);
    };
    lamflow_set_log_callback(capture_log, &logs);

    LamFlowGraph* sink_graph = lamflow_graph_new();
    if (!sink_graph) return 8;
    const char* sink_yaml = R"(
nodes:
  - { name: sink, kernel: SinkKernel, input_ports: [in] }
input_ports: [in]
)";
    if (lamflow_graph_init_from_yaml(sink_graph, sink_yaml) != LAMFLOW_OK) {
      lamflow_set_log_callback(nullptr, nullptr);
      lamflow_graph_free(sink_graph);
      return 9;
    }
    LamFlowInput* in = lamflow_graph_input(sink_graph, "in");
    if (!in) {
      lamflow_set_log_callback(nullptr, nullptr);
      lamflow_graph_free(sink_graph);
      return 10;
    }

    // Run 1: send 2 packets
    if (lamflow_graph_start(sink_graph) != LAMFLOW_OK ||
        lamflow_input_send(in, lamflow_packet_from_i64(1, 0)) != LAMFLOW_OK ||
        lamflow_input_send(in, lamflow_packet_from_i64(2, 1)) != LAMFLOW_OK) {
      lamflow_input_free(in);
      lamflow_set_log_callback(nullptr, nullptr);
      lamflow_graph_free(sink_graph);
      return 11;
    }
    lamflow_graph_close_all_inputs(sink_graph);
    if (lamflow_graph_wait_done(sink_graph) != LAMFLOW_OK) {
      lamflow_input_free(in);
      lamflow_set_log_callback(nullptr, nullptr);
      lamflow_graph_free(sink_graph);
      return 12;
    }

    // Run 2: reset and send 1 packet — SinkKernel must log "processed 1 packets in total"
    logs.clear();
    if (lamflow_graph_reset(sink_graph) != LAMFLOW_OK ||
        lamflow_graph_start(sink_graph) != LAMFLOW_OK ||
        lamflow_input_send(in, lamflow_packet_from_i64(3, 0)) != LAMFLOW_OK) {
      lamflow_input_free(in);
      lamflow_set_log_callback(nullptr, nullptr);
      lamflow_graph_free(sink_graph);
      return 13;
    }
    lamflow_graph_close_all_inputs(sink_graph);
    if (lamflow_graph_wait_done(sink_graph) != LAMFLOW_OK) {
      lamflow_input_free(in);
      lamflow_set_log_callback(nullptr, nullptr);
      lamflow_graph_free(sink_graph);
      return 14;
    }
    lamflow_input_free(in);
    lamflow_set_log_callback(nullptr, nullptr);
    lamflow_graph_free(sink_graph);

    bool saw_one = false;
    for (const auto& line : logs) {
      if (line.find("processed 1 packets in total") != std::string::npos) {
        saw_one = true;
      }
    }
    if (!saw_one) {
      std::fprintf(stderr, "SinkKernel did not reset count_ across Graph::reset()\n");
      return 15;
    }
  }
  return 0;
}
