// Entry point for the optional FFmpeg video kernel plugin.
#include "lamflow/plugin.hpp"

#ifdef LAMFLOW_FFMPEG_RUNTIME_LOADER
#include "ffmpeg_runtime.hpp"

extern "C" LAMFLOW_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_abi_version(void) {
  return LAMFLOW_KERNEL_PLUGIN_ABI_VERSION;
}

extern "C" LAMFLOW_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_core_abi_version(void) {
  return LAMFLOW_ABI_VERSION;
}

extern "C" LAMFLOW_PLUGIN_EXPORT LamFlowStatus lamflow_kernel_plugin_register(
    const LamFlowKernelPluginApi* api) {
  if (!lamflow::ffmpeg_runtime::Load()) {
    if (api && api->set_error) api->set_error(lamflow::ffmpeg_runtime::LastError());
    return LAMFLOW_ERR_UNSUPPORTED;
  }
  return lamflow::RegisterKernelPlugin(api);
}
#else
LAMFLOW_DEFINE_KERNEL_PLUGIN()
#endif
