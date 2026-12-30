#include <lamflow/plugin.hpp>

#include "jsonl_kernel.hpp"

namespace lamflow_jsonl {
LAMFLOW_REGISTER_KERNEL_AS(JsonlSourceKernel, "JsonlSource");
LAMFLOW_REGISTER_KERNEL_AS(JsonlSinkKernel, "JsonlSink");
}  // namespace lamflow_jsonl

LAMFLOW_DEFINE_KERNEL_PLUGIN()
