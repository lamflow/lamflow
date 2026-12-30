// Test-only plugin that keeps plugin ABI 3 but requires the removed core ABI v5.
// Registration deliberately succeeds without registering anything: reaching this callback would
// make the loader accept the incompatible plugin, so rejection proves the pre-registration check.
#include "lamflow/plugin.h"

extern "C" LAMFLOW_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_abi_version(void) {
  return LAMFLOW_KERNEL_PLUGIN_ABI_VERSION;
}

extern "C" LAMFLOW_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_core_abi_version(void) {
  return 5u;
}

extern "C" LAMFLOW_PLUGIN_EXPORT LamFlowStatus lamflow_kernel_plugin_register(
    const LamFlowKernelPluginApi *api) {
  (void)api;
  return LAMFLOW_OK;
}
