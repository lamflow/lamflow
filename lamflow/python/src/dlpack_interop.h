#ifndef LAMFLOW_PYTHON_DLPACK_INTEROP_H_
#define LAMFLOW_PYTHON_DLPACK_INTEROP_H_

#include <pybind11/pybind11.h>

#include <cstdint>

#include "lamflow/flow.h"

namespace lamflow_python {

/// Register the canonical "lamflow.gpu.Buffer" custom type descriptor once.
void ensure_gpu_buffer_type_registered();

/// True when raw holds a validated LamFlowGpuBuffer custom packet.
bool is_gpu_buffer_packet(const LamFlowPacket& raw);

/// Return a Python dict describing an LamFlowGpuBuffer packet, or None if not a GPU buffer.
pybind11::object gpu_buffer_info_dict(const LamFlowPacket& raw);

/// Return the DLPack (device_type, device_id) tuple for a buffer or GPU buffer packet.
pybind11::tuple packet_dlpack_device(const LamFlowPacket& raw);

/// Export a buffer or host-mappable LamFlowGpuBuffer packet as a DLPack PyCapsule.
pybind11::capsule packet_to_dlpack(const LamFlowPacket& raw,
                                   const pybind11::object& stream,
                                   const pybind11::object& max_version,
                                   const pybind11::object& dl_device,
                                   const pybind11::object& copy);

/// Import a DLPack producer (or DLPack PyCapsule) into an owned LamFlowPacket (LAMFLOW_TYPE_BUFFER).
/// Zero-copy when CPU/host-accessible and naturally aligned; otherwise safely copies into aligned storage.
LamFlowPacket packet_from_dlpack(const pybind11::object& obj, int64_t ts);

/// Import a contiguous CPU/host-pinned DLPack producer zero-copy as an LamFlowGpuBuffer custom packet.
LamFlowPacket gpu_buffer_packet_from_dlpack(const pybind11::object& obj, int64_t ts);

}  // namespace lamflow_python

#endif  // LAMFLOW_PYTHON_DLPACK_INTEROP_H_
