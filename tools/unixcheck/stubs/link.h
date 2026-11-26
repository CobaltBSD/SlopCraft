/* Stub <link.h> for type-checking Unix code on Windows: the Forge layer reads the executable's own program headers on
 * OpenBSD (src/forge/forge_main.c, exe_wxneeded; check_forge.c). dl_iterate_phdr and struct dl_phdr_info as OpenBSD,
 * Linux and the other BSDs declare them, for a 64-bit ELF. */
#ifndef STUB_LINK_H
#define STUB_LINK_H
#include <stddef.h>
#include <stdint.h>
typedef struct {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} Elf_Phdr;
struct dl_phdr_info {
    uint64_t dlpi_addr;
    const char *dlpi_name;
    const Elf_Phdr *dlpi_phdr;
    uint16_t dlpi_phnum;
};
int dl_iterate_phdr(int (*callback)(struct dl_phdr_info *info, size_t size, void *data), void *data);
#endif
