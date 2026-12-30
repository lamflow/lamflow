#include "lamflow/plugin.h"

#include <cstdint>

namespace {

constexpr uint64_t Fnv1aTypeId(const char *name) {
  uint64_t h = 14695981039346656037ULL;
  for (const char *p = name; *p != '\0'; ++p) {
    h ^= static_cast<uint64_t>(static_cast<unsigned char>(*p));
    h *= 1099511628211ULL;
  }
  return h < 16 ? h + 16 : h;
}

constexpr const char *kPartialTypeName = "lamflow.test.plugin.partial_type";
constexpr uint64_t kPartialTypeId = Fnv1aTypeId(kPartialTypeName);

void *PartialCreate(void * /*factory*/) { return new int32_t(0x50415254); }

LamFlowStatus PartialProcess(void *self, LamFlowContext * /*ctx*/) {
  auto *marker = static_cast<int32_t *>(self);
  return (marker && *marker == 0x50415254) ? LAMFLOW_OK : LAMFLOW_ERR_KERNEL;
}

void PartialDestroy(void *self) { delete static_cast<int32_t *>(self); }

constexpr LamFlowKernelVTable kPartialVTable = {
    PartialCreate, nullptr, nullptr, nullptr, PartialProcess, nullptr, nullptr,
    PartialDestroy};

} // namespace

extern "C" {

LAMFLOW_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_abi_version(void) {
  return LAMFLOW_KERNEL_PLUGIN_ABI_VERSION;
}

LAMFLOW_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_core_abi_version(void) {
  return LAMFLOW_ABI_VERSION;
}

LAMFLOW_PLUGIN_EXPORT LamFlowStatus
lamflow_kernel_plugin_register(const LamFlowKernelPluginApi *api) {
  if (!api || api->struct_size < sizeof(LamFlowKernelPluginApi) ||
      api->abi_version != LAMFLOW_KERNEL_PLUGIN_ABI_VERSION ||
      !api->register_kernel || !api->register_type) {
    return LAMFLOW_ERR_ABI;
  }

  LamFlowStatus status =
      api->register_type(kPartialTypeId, kPartialTypeName, 8, 8);
  if (status != LAMFLOW_OK)
    return status;

  status = api->register_kernel("PluginPartialFirst", &kPartialVTable, nullptr,
                                LAMFLOW_KERNEL_LANGUAGE_CPP);
  if (status != LAMFLOW_OK)
    return status;

  // The host stages both callbacks successfully; atomic batch validation must
  // reject the duplicate name and roll back the custom type and both kernel
  // entries.
  return api->register_kernel("PluginPartialFirst", &kPartialVTable, nullptr,
                              LAMFLOW_KERNEL_LANGUAGE_CPP);
}

} // extern "C"
