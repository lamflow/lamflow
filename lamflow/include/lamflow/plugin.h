/*
 * plugin.h — versioned C ABI for out-of-tree LamFlow kernel plugins.
 *
 * A plugin is a shared library loaded by the lamflow CLI. It exports:
 *   uint32_t lamflow_kernel_plugin_abi_version(void);
 *   uint32_t lamflow_kernel_plugin_core_abi_version(void);
 *   LamFlowStatus lamflow_kernel_plugin_register(const LamFlowKernelPluginApi* api);
 *
 * The host validates both ABI versions before calling register. Registration callbacks are
 * valid only during that call on the calling thread: the plugin must submit every kernel/type
 * registration synchronously before returning. The host stages and atomically publishes the batch.
 */
#ifndef LAMFLOW_PLUGIN_H_
#define LAMFLOW_PLUGIN_H_

#include "flow.h"

#ifndef LAMFLOW_PLUGIN_EXPORT
#if defined(_WIN32)
#define LAMFLOW_PLUGIN_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define LAMFLOW_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#define LAMFLOW_PLUGIN_EXPORT
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define LAMFLOW_KERNEL_PLUGIN_ABI_VERSION 3u

/* Additive host capability feature bits (strictly additive; bit positions are never reused).
 * Plugins may query lamflow_host_features() or declare required bits via the optional
 * lamflow_kernel_plugin_required_features() probe checked before registration. */
#define LAMFLOW_HOST_FEATURE_KERNEL_HOOKS         (1ULL << 0)
#define LAMFLOW_HOST_FEATURE_STREAMING_CONTINUE   (1ULL << 1)
#define LAMFLOW_HOST_FEATURE_GPU_BUFFER_V1        (1ULL << 2)
#define LAMFLOW_HOST_FEATURE_STICKY_INPUTS        (1ULL << 3)
#define LAMFLOW_HOST_FEATURE_DEADLINE_BATCHING    (1ULL << 4)
#define LAMFLOW_HOST_FEATURE_LIVE_OPTIONS         (1ULL << 5)
#define LAMFLOW_HOST_FEATURE_GRAPH_RESET          (1ULL << 6)
#define LAMFLOW_HOST_FEATURE_CONDITIONAL_ROUTING  (1ULL << 7)
#define LAMFLOW_HOST_FEATURE_BACK_EDGES           (1ULL << 8)
#define LAMFLOW_HOST_FEATURE_CUSTOM_TYPE_REGISTRY (1ULL << 9)

/* Plugin ABI and core ABI versions are independent. The host calls the plugin's
 * lamflow_kernel_plugin_core_abi_version() export and requires LAMFLOW_ABI_VERSION before
 * resolving or calling register. The api->core_abi_version field remains a host-owned marker
 * function that plugins must also call and require to equal LAMFLOW_ABI_VERSION. */
typedef struct LamFlowKernelPluginApi {
  /* Size of this struct in bytes. Must be at least LAMFLOW_KERNEL_PLUGIN_API_V3_BASE_SIZE. */
  uint32_t struct_size;
  uint32_t abi_version;
  LamFlowStatus (*register_kernel)(
      const char* name, const LamFlowKernelVTable* vt, void* factory,
      LamFlowKernelLanguage language);
  LamFlowStatus (*register_type)(
      uint64_t type_id, const char* name, size_t size, size_t align);
  /* Optional diagnostic callback. The host copies the message during the call. */
  void (*set_error)(const char* message);
  uint32_t (*core_abi_version)(void);
  /* Additive Plugin ABI v3 extension (v0.8.x): attach optional kernel hooks such as
   * on_options_updated to a kernel staged in this registration batch. Present when
   * struct_size >= sizeof(LamFlowKernelPluginApi) and non-NULL. */
  LamFlowStatus (*register_kernel_hooks)(
      const char* name, const LamFlowKernelHooks* hooks);
} LamFlowKernelPluginApi;

#define LAMFLOW_KERNEL_PLUGIN_API_V3_BASE_SIZE                                               (offsetof(LamFlowKernelPluginApi, core_abi_version) +                                       sizeof(((const LamFlowKernelPluginApi*)0)->core_abi_version))

LAMFLOW_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_abi_version(void);
/* Core ABI required by this plugin. Loaders reject missing or incompatible exports before
 * resolving or invoking lamflow_kernel_plugin_register. */
LAMFLOW_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_core_abi_version(void);
LAMFLOW_PLUGIN_EXPORT LamFlowStatus lamflow_kernel_plugin_register(
    const LamFlowKernelPluginApi* api);

/* Optional additive compatibility probes (Plugin ABI v3, v0.10.x+).
 * When exported, the loader evaluates them BEFORE resolving or invoking
 * lamflow_kernel_plugin_register() and rejects incompatible plugins before registration:
 *   - lamflow_kernel_plugin_min_runtime_version(): NUL-terminated SemVer (e.g. "0.8.0"), or NULL.
 *   - lamflow_kernel_plugin_required_features(): bitmask of LAMFLOW_HOST_FEATURE_* bits.
 *   - lamflow_kernel_plugin_required_feature_names(): comma-separated canonical feature names, or NULL.
 * Existing Plugin ABI v3 binaries that omit these exports continue loading unchanged. */
LAMFLOW_PLUGIN_EXPORT const char* lamflow_kernel_plugin_min_runtime_version(void);
LAMFLOW_PLUGIN_EXPORT uint64_t lamflow_kernel_plugin_required_features(void);
LAMFLOW_PLUGIN_EXPORT const char* lamflow_kernel_plugin_required_feature_names(void);

#ifdef __cplusplus
}
#endif

#endif /* LAMFLOW_PLUGIN_H_ */
