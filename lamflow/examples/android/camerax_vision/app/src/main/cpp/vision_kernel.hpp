#pragma once

namespace lamflow_camerax {

// Registers CameraVisionKernel with the LamFlow static kernel registry once.
// Safe to call from multiple threads or across repeated engine creations.
void RegisterCameraVisionKernels();

}  // namespace lamflow_camerax
