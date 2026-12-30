/*
 * plugin.hpp — C++ convenience layer for out-of-tree LamFlow kernel plugins.
 *
 * Include this header instead of flow.hpp in plugin translation units. It
 * enables deferred static registration, validates the host API, and flushes
 * all queued kernels/types from LAMFLOW_REGISTER_KERNEL after the ABI check.
 */
#ifndef LAMFLOW_PLUGIN_HPP_
#define LAMFLOW_PLUGIN_HPP_

#include "plugin.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

#ifndef LAMFLOW_KERNEL_PLUGIN
#define LAMFLOW_KERNEL_PLUGIN 1
#endif
#include "flow.hpp"

namespace lamflow {

inline LamFlowStatus RegisterKernelPlugin(const LamFlowKernelPluginApi* api) {
  if (!api) return LAMFLOW_ERR_INVALID_ARG;
  constexpr size_t kBaseSize = LAMFLOW_KERNEL_PLUGIN_API_V3_BASE_SIZE;
  if (api->struct_size < kBaseSize) {
    constexpr size_t set_error_end =
        offsetof(LamFlowKernelPluginApi, set_error) + sizeof(LamFlowKernelPluginApi::set_error);
    if (api->struct_size >= set_error_end && api->set_error)
      api->set_error("LamFlow kernel plugin API struct is too small");
    return LAMFLOW_ERR_ABI;
  }
  LamFlowKernelPluginApi copied{};
  std::memcpy(&copied, api, std::min<size_t>(api->struct_size, sizeof(copied)));
  if (copied.abi_version != LAMFLOW_KERNEL_PLUGIN_ABI_VERSION) {
    if (copied.set_error) copied.set_error("LamFlow kernel plugin ABI version mismatch");
    return LAMFLOW_ERR_ABI;
  }
  if (!copied.register_kernel || !copied.register_type) {
    if (copied.set_error) copied.set_error("LamFlow kernel plugin API callbacks are missing");
    return LAMFLOW_ERR_INVALID_ARG;
  }
  if (plugin_detail::ActiveApi() ||
      plugin_detail::RegistrationFinished().load(std::memory_order_acquire)) {
    if (copied.set_error) copied.set_error("LamFlow kernel plugin registered more than once");
    return LAMFLOW_ERR_STATE;
  }
  if (!copied.core_abi_version || copied.core_abi_version() != LAMFLOW_ABI_VERSION ||
      lamflow_abi_version() != LAMFLOW_ABI_VERSION) {
    if (copied.set_error) copied.set_error("LamFlow engine ABI version mismatch");
    return LAMFLOW_ERR_ABI;
  }
  if (!plugin_detail::PendingError().empty()) {
    if (copied.set_error) copied.set_error(plugin_detail::PendingError().c_str());
    return LAMFLOW_ERR_PANIC;
  }

  plugin_detail::ActiveApi() = copied;
  struct ActiveApiReset {
    ~ActiveApiReset() { plugin_detail::ActiveApi().reset(); }
  };
  [[maybe_unused]] ActiveApiReset active_api_reset;

  for (const auto& type : plugin_detail::PendingTypes()) {
    const LamFlowStatus status = copied.register_type(type.id, type.name, type.size, type.align);
    if (status != LAMFLOW_OK) {
      if (copied.set_error && !plugin_detail::PendingError().empty()) {
        copied.set_error(plugin_detail::PendingError().c_str());
      }
      return status;
    }
  }
  for (const auto& kernel : plugin_detail::PendingKernels()) {
    const LamFlowStatus status = copied.register_kernel(
        kernel.name, kernel.vtable, nullptr, LAMFLOW_KERNEL_LANGUAGE_CPP);
    if (status != LAMFLOW_OK) return status;
    if (kernel.hooks && copied.register_kernel_hooks) {
      const LamFlowStatus hook_status = copied.register_kernel_hooks(kernel.name, kernel.hooks);
      if (hook_status != LAMFLOW_OK) return hook_status;
    }
  }
  plugin_detail::PendingTypes().clear();
  plugin_detail::PendingKernels().clear();
  plugin_detail::RegistrationFinished().store(true, std::memory_order_release);
  return LAMFLOW_OK;
}

}  // namespace lamflow

/* Emit the three required C entry points exactly once per plugin. */
#define LAMFLOW_DEFINE_KERNEL_PLUGIN()                                                     \
  extern "C" LAMFLOW_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_abi_version(void) {       \
    return LAMFLOW_KERNEL_PLUGIN_ABI_VERSION;                                              \
  }                                                                                       \
  extern "C" LAMFLOW_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_core_abi_version(void) {  \
    return LAMFLOW_ABI_VERSION;                                                             \
  }                                                                                       \
  extern "C" LAMFLOW_PLUGIN_EXPORT LamFlowStatus lamflow_kernel_plugin_register(             \
      const LamFlowKernelPluginApi* api) {                                                 \
    return lamflow::RegisterKernelPlugin(api);                                            \
  }

/* Additive Plugin ABI v3 macro: emits the three standard entry points plus optional
 * minimum-Runtime and required-host-feature probes validated before registration. */
#define LAMFLOW_DEFINE_KERNEL_PLUGIN_COMPAT(MIN_RUNTIME_VERSION, REQUIRED_FEATURE_MASK)    \
  LAMFLOW_DEFINE_KERNEL_PLUGIN()                                                           \
  extern "C" LAMFLOW_PLUGIN_EXPORT const char* lamflow_kernel_plugin_min_runtime_version(   \
      void) {                                                                             \
    return (MIN_RUNTIME_VERSION);                                                         \
  }                                                                                       \
  extern "C" LAMFLOW_PLUGIN_EXPORT uint64_t lamflow_kernel_plugin_required_features(void) { \
    return static_cast<uint64_t>(REQUIRED_FEATURE_MASK);                                  \
  }

#define LAMFLOW_DEFINE_KERNEL_PLUGIN_COMPAT_EX(                                            \
    MIN_RUNTIME_VERSION, REQUIRED_FEATURE_MASK, REQUIRED_FEATURE_NAMES)                   \
  LAMFLOW_DEFINE_KERNEL_PLUGIN_COMPAT(MIN_RUNTIME_VERSION, REQUIRED_FEATURE_MASK)          \
  extern "C" LAMFLOW_PLUGIN_EXPORT const char*                                             \
  lamflow_kernel_plugin_required_feature_names(void) {                                     \
    return (REQUIRED_FEATURE_NAMES);                                                      \
  }

#endif /* LAMFLOW_PLUGIN_HPP_ */
