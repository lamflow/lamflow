#include "lamflow/flow.h"

int main() {
  if (lamflow_abi_version() != LAMFLOW_ABI_VERSION) return 1;
  LamFlowGraph* graph = lamflow_graph_new();
  if (!graph) return 2;
  lamflow_graph_free(graph);
  return 0;
}
