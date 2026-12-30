#include <atomic>

namespace {
std::atomic<unsigned long> calls{0};
}  // namespace

extern "C" void lamflow_elf_versioned_probe();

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
