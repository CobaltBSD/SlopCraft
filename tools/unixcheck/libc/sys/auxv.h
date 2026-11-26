/* tools/unixcheck/libc: declarations only (see README) */
#ifndef SC_STUB_SYS_AUXV_H
#define SC_STUB_SYS_AUXV_H
#define AT_HWCAP 16
#define AT_HWCAP2 26
#if defined(__linux__)
unsigned long getauxval(unsigned long);
#else
int elf_aux_info(int, void *, int);
#endif
#endif
