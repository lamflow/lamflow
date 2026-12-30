#include <atomic>

#ifndef LAMFLOW_ELF_VERSION_NAME
#error LAMFLOW_ELF_VERSION_NAME must name the fixture version
#endif

#define LAMFLOW_ELF_STRINGIFY_INNER(value) #value
#define LAMFLOW_ELF_STRINGIFY(value) LAMFLOW_ELF_STRINGIFY_INNER(value)

namespace {
std::atomic<unsigned long> calls{0};
}  // namespace

extern "C" void lamflow_elf_versioned_probe();
__asm__(
    ".symver lamflow_elf_versioned_probe, "
    "lamflow_elf_versioned_probe@" LAMFLOW_ELF_STRINGIFY(
        LAMFLOW_ELF_VERSION_NAME));
extern "C" unsigned long lamflow_elf_versioned_calls();
extern "C" void lamflow_elf_versioned_reset();
__asm__(
    ".symver lamflow_elf_versioned_calls, "
    "lamflow_elf_versioned_calls@" LAMFLOW_ELF_STRINGIFY(
        LAMFLOW_ELF_VERSION_NAME));
__asm__(
    ".symver lamflow_elf_versioned_reset, "
    "lamflow_elf_versioned_reset@" LAMFLOW_ELF_STRINGIFY(
        LAMFLOW_ELF_VERSION_NAME));

__attribute__((constructor)) static void CallVersionedProbe() {
  lamflow_elf_versioned_probe();
}

extern "C" void lamflow_elf_versioned_probe() {
  calls.fetch_add(1, std::memory_order_relaxed);
}

extern "C" unsigned long lamflow_elf_versioned_calls() {
  return calls.load(std::memory_order_relaxed);
}

extern "C" void lamflow_elf_versioned_reset() {
  calls.store(0, std::memory_order_relaxed);
}
