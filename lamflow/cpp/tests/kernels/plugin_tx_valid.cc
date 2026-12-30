#include "lamflow/plugin.h"

#include <cstdint>

#ifndef LAMFLOW_TX_PLUGIN_KERNEL_NAME
#define LAMFLOW_TX_PLUGIN_KERNEL_NAME "PluginTxValid"
#endif

#ifndef LAMFLOW_TX_PLUGIN_TYPE_NAME
#define LAMFLOW_TX_PLUGIN_TYPE_NAME "lamflow.test.plugin.tx_valid_type"
#endif

namespace {

constexpr uint64_t Fnv1aTypeId(const char *name) {
  uint64_t h = 14695981039346656037ULL;
  for (const char *p = name; *p != '\0'; ++p) {
    h ^= static_cast<uint64_t>(static_cast<unsigned char>(*p));
    h *= 1099511628211ULL;
  }
  return h < 16 ? h + 16 : h;
}

struct TxValidState {
  uint32_t magic = 0x54585641u;
  int32_t calls = 0;
};

void *TxValidCreate(void * /*factory*/) { return new TxValidState(); }

LamFlowStatus TxValidInitialize(void *self, LamFlowContext * /*ctx*/) {
  auto *state = static_cast<TxValidState *>(self);
  return (state && state->magic == 0x54585641u) ? LAMFLOW_OK : LAMFLOW_ERR_KERNEL;
}

LamFlowStatus TxValidProcess(void *self, LamFlowContext * /*ctx*/) {
  auto *state = static_cast<TxValidState *>(self);
  if (!state || state->magic != 0x54585641u)
    return LAMFLOW_ERR_KERNEL;
  ++state->calls;
  return LAMFLOW_OK;
}

LamFlowStatus TxValidEndRun(void *self, LamFlowContext * /*ctx*/, uint32_t, const char *) {
  auto *state = static_cast<TxValidState *>(self);
  return (state && state->magic == 0x54585641u && state->calls > 0)
             ? LAMFLOW_OK
             : LAMFLOW_ERR_KERNEL;
}

void TxValidDestroy(void *self) { delete static_cast<TxValidState *>(self); }

constexpr LamFlowKernelVTable kTxValidVTable = {
    TxValidCreate, nullptr, TxValidInitialize, nullptr,
    TxValidProcess, TxValidEndRun, nullptr, TxValidDestroy};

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

  constexpr uint64_t kTypeId = Fnv1aTypeId(LAMFLOW_TX_PLUGIN_TYPE_NAME);
  LamFlowStatus status =
      api->register_type(kTypeId, LAMFLOW_TX_PLUGIN_TYPE_NAME, 16, 8);
  if (status != LAMFLOW_OK)
    return status;

  return api->register_kernel(LAMFLOW_TX_PLUGIN_KERNEL_NAME, &kTxValidVTable,
                              nullptr, LAMFLOW_KERNEL_LANGUAGE_CPP);
}

} // extern "C"
