#ifndef LAMFLOW_HARMONYOS_VISION_KERNEL_HPP_
#define LAMFLOW_HARMONYOS_VISION_KERNEL_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "lamflow/flow.hpp"

namespace lamflow_harmonyos {

enum class VisionMode : int32_t {
  kEdges = 0,
  kMotion = 1,
  kLuma = 2,
  kPassthrough = 3,
};

const char* VisionModeName(VisionMode mode);
bool ParseVisionMode(const char* name, VisionMode* out_mode);

/// Custom C++ vision kernel statically registered with LamFlow.
///
/// Accepts CPU U8 image buffers in either:
///   - 2D [H, W] or 3D [H, W, 1] (zero-copy Y/luma plane from HarmonyOS YUV_420_SP), or
///   - 3D [H, W, 3] / [H, W, 4] (RGB / RGBA_8888),
/// with arbitrary positive row/pixel/channel strides.
///
/// Outputs:
///   - port 0 (metrics_json): STR JSON summary (edge ratio, motion, ROI, proc_us, opt_ver)
///   - port 1 (edge_rgba):    BUFFER [H, W, 4] U8 RGBA overlay (allocated from Graph pool)
///
/// Supports zero-downtime live option updates via OnOptionsUpdated().
class CameraVisionKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c);

  lamflow::Status Initialize(lamflow::Context& cc) override;
  lamflow::Status BeginRun(lamflow::Context& cc) override;
  lamflow::Status OnOptionsUpdated(lamflow::Context& cc) override;
  lamflow::Status Process(lamflow::Context& cc) override;
  lamflow::Status EndRun(lamflow::Context& cc) override;

 private:
  struct Config {
    VisionMode mode = VisionMode::kEdges;
    int32_t edge_threshold = 48;
    int32_t motion_threshold = 22;
    int32_t overlay_alpha = 185;
    int32_t roi_grid_x = 16;
    int32_t roi_grid_y = 12;
  };

  static lamflow::Status ParseConfig(lamflow::Context& cc, Config* out);

  Config cfg_{};
  std::vector<uint8_t> curr_luma_;
  std::vector<uint8_t> prev_luma_;
  std::vector<uint32_t> cell_energy_;
  int32_t last_w_ = 0;
  int32_t last_h_ = 0;
  bool has_prev_luma_ = false;
  uint64_t frame_index_ = 0;
};

/// Idempotently registers CameraVisionKernel into LamFlow's process-wide registry.
/// Called explicitly from VisionEngine so static linkers never dead-strip registration.
void EnsureVisionKernelRegistered();

}  // namespace lamflow_harmonyos

#endif  // LAMFLOW_HARMONYOS_VISION_KERNEL_HPP_
