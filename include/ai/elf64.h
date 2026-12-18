#ifndef AI_ELF64_H
#define AI_ELF64_H

#include <stdint.h>

#define EI_NIDENT       16
#define ELF_MAGIC       0x464c457fU      /* 0x7f 'E' 'L' 'F' (little endian) */
#define ELFCLASS64      2
#define ELFDATA2LSB     1
#define ET_EXEC         2
#define EM_X86_64       62
#define EV_CURRENT      1
#define PT_LOAD         1

struct elf64_ehdr {
    uint8_t  ident[EI_NIDENT];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t phoff;
    uint64_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
};

struct elf64_phdr {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t vaddr;
    uint64_t paddr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t align;
};

#endif /* AI_ELF64_H */
