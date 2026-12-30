#ifndef LAMFLOW_ELF_SYMBOL
#error LAMFLOW_ELF_SYMBOL must name the fixture export
#endif

extern "C" int LAMFLOW_ELF_SYMBOL() { return 42; }
