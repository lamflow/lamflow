#ifndef LAMFLOW_ELF_ABSOLUTE_VALUE
#error LAMFLOW_ELF_ABSOLUTE_VALUE must define the absolute symbol value
#endif

#define LAMFLOW_ELF_STRINGIFY_INNER(value) #value
#define LAMFLOW_ELF_STRINGIFY(value) LAMFLOW_ELF_STRINGIFY_INNER(value)

extern "C" {
__asm__(
    ".globl lamflow_elf_absolute\n"
    ".set lamflow_elf_absolute, " LAMFLOW_ELF_STRINGIFY(
        LAMFLOW_ELF_ABSOLUTE_VALUE));
}
