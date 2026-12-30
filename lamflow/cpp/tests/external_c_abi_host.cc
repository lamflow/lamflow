#include "lamflow/flow.h"

int main() {
  if (lamflow_abi_version() != LAMFLOW_ABI_VERSION) return 1;
  const char* type_name = "lamflow.test.ExternalHost";
  const uint64_t type_id = lamflow_type_id(type_name);
  if (!type_id) return 2;
  if (lamflow_register_type_descriptor(type_id, type_name, 16, 8) != LAMFLOW_OK) return 3;
  if (lamflow_register_type_descriptor(type_id, type_name, 24, 8) == LAMFLOW_OK) return 4;
  LamFlowGraph* graph = lamflow_graph_new();
  if (!graph) return 5;
  const char* yaml = R"(
nodes:
  - { name: pass, kernel: PassThroughKernel, input_ports: [in], output_ports: [out] }
input_ports: [in]
output_ports: [out]
)";
  const LamFlowStatus status = lamflow_graph_init_from_yaml(graph, yaml);
  lamflow_graph_free(graph);
  return status == LAMFLOW_OK ? 0 : 6;
}
