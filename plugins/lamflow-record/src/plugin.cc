#include <lamflow/plugin.hpp>

#include "record_kernel.hpp"

namespace lamflow_record {
LAMFLOW_REGISTER_KERNEL_AS(PacketRecorderKernel, "PacketRecorder");
LAMFLOW_REGISTER_KERNEL_AS(PacketReplayerKernel, "PacketReplayer");
}  // namespace lamflow_record

LAMFLOW_DEFINE_KERNEL_PLUGIN()
