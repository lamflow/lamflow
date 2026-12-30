extern "C" void lamflow_elf_protected_probe();

__attribute__((constructor)) static void CallProtectedProbe() {
  lamflow_elf_protected_probe();
}
