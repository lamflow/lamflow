// Test-only plugin that advertises an unsupported ABI version.
#include "lamflow/plugin.h"

#include <cstdint>

#if defined(_WIN32)
#define TEST_PLUGIN_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define TEST_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#define TEST_PLUGIN_EXPORT
#endif

extern "C" TEST_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_abi_version() {
  return 1u;  // Legacy plugin ABI v1 must be rejected before registration.
}

extern "C" TEST_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_core_abi_version() {
  return LAMFLOW_ABI_VERSION;
}

extern "C" TEST_PLUGIN_EXPORT LamFlowStatus lamflow_kernel_plugin_register(
    const LamFlowKernelPluginApi*) {
  return LAMFLOW_ERR_INVALID_ARG;
}
