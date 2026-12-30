#include <lamflow/plugin.hpp>

#include "rtsp_kernel.hpp"

namespace lamflow_rtsp {
LAMFLOW_REGISTER_KERNEL_AS(RtspSourceKernel, "RtspSource");
}  // namespace lamflow_rtsp

LAMFLOW_DEFINE_KERNEL_PLUGIN()
