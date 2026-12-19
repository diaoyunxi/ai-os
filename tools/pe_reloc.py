#!/usr/bin/env python3
"""为 objcopy 生成的 PE32+ EFI 应用补上 .reloc 基址重定位节。

objcopy 只会把 ELF 的 .rela.* 当作普通节搬过去，不会转成 PE base relocation。
这里从 ELF 共享对象读取 R_X86_64_RELATIVE 重定位，生成 IMAGE_REL_BASED_DIR64
块，追加为 .reloc 节，并更新 PE 头（Characteristics / SizeOfImage /
DataDirectory[5] / CheckSum）。固件因此可把镜像加载到任意基址。
"""
import struct
import sys

SHT_RELA = 4
R_X86_64_RELATIVE = 8
IMAGE_FILE_RELOCS_STRIPPED = 0x0001
DIR64 = 0xA000
RELOC_SECTION_FLAGS = 0x42000040   # INITIALIZED_DATA | MEM_READ | MEM_DISCARDABLE


def elf_relative_rvas(data):
    e_shoff = struct.unpack_from('<Q', data, 40)[0]
    e_shentsize = struct.unpack_from('<H', data, 58)[0]
    e_shnum = struct.unpack_from('<H', data, 60)[0]
    rvas = []
    for i in range(e_shnum):
        sh = e_shoff + i * e_shentsize
        sh_type, = struct.unpack_from('<I', data, sh + 4)
        if sh_type != SHT_RELA:
            continue
        sh_offset = struct.unpack_from('<Q', data, sh + 24)[0]
        sh_size = struct.unpack_from('<Q', data, sh + 32)[0]
        sh_entsize = struct.unpack_from('<Q', data, sh + 56)[0]
        if sh_entsize != 24:
            continue
        for off in range(sh_offset, sh_offset + sh_size, sh_entsize):
            r_offset = struct.unpack_from('<Q', data, off)[0]
            r_info = struct.unpack_from('<Q', data, off + 8)[0]
            r_type = r_info & 0xffffffff
            if r_type == R_X86_64_RELATIVE:
                rvas.append(r_offset)
            else:
                raise RuntimeError(f"unsupported ELF relocation type {r_type}")
    return sorted(set(rvas))       # ELF 链接地址即 PE RVA


def build_reloc(rvas):
    out = bytearray()
    for page in sorted({r & ~0xfff for r in rvas}):
        entries = [DIR64 | (r & 0xfff) for r in rvas if (r & ~0xfff) == page]
        if len(entries) % 2:
            entries.append(0)       # IMAGE_REL_BASED_ABSOLUTE 填充
        out += struct.pack('<II', page, 8 + 2 * len(entries))
        out += struct.pack('<%dH' % len(entries), *entries)
    return bytes(out)


def pe_checksum(buf):
    total = 0
    for i in range(0, len(buf), 2):
        total += buf[i] | (buf[i + 1] << 8 if i + 1 < len(buf) else 0)
        total = (total & 0xffff) + (total >> 16)
    total = (total & 0xffff) + (total >> 16)
    return (total + len(buf)) & 0xffffffff


def elf_entry(elf):
    return struct.unpack_from('<Q', elf, 24)[0]


def patch(pe_path, elf_path):
    with open(elf_path, 'rb') as f:
        elf = f.read()
    rvas = elf_relative_rvas(elf)
    reloc = build_reloc(rvas)
    if not reloc:
        return 0                    # 纯 PIC，无需 .reloc

    with open(pe_path, 'rb') as f:
        img = bytearray(f.read())

    pe, = struct.unpack_from('<I', img, 0x3c)
    if img[pe:pe + 4] != b'PE\0\0':
        raise RuntimeError("not a PE image")
    coff = pe + 4
    nsec, = struct.unpack_from('<H', img, coff + 2)
    size_opt, = struct.unpack_from('<H', img, coff + 16)
    characteristics, = struct.unpack_from('<H', img, coff + 18)
    opt = coff + 20
    if struct.unpack_from('<H', img, opt)[0] != 0x20b:
        raise RuntimeError("not PE32+")
    section_align, = struct.unpack_from('<I', img, opt + 32)
    file_align, = struct.unpack_from('<I', img, opt + 36)
    size_of_image, = struct.unpack_from('<I', img, opt + 56)
    size_of_headers, = struct.unpack_from('<I', img, opt + 60)
    sec_table = opt + size_opt

    # 部分 binutils/objcopy 版本（CI 的 ubuntu-latest）把首个节的
    # VirtualAddress 归零，导致 va < SizeOfHeaders，违反 PE/COFF 与 EDK2
    # PeCoffLoaderGetPeHeader 的节边界校验，固件 LoadImage 返回
    # EFI_UNSUPPORTED，镜像根本不会被装载。这里把该节抬到
    # SizeOfHeaders 之后的第一个 section_align 边界（= ELF 里的 0x1000），
    # 并让入口 RVA 与 ELF e_entry 一致，恢复 ELF 原本的 VMA 布局。
    delta = 0
    for i in range(nsec):
        s = sec_table + i * 40
        sva = struct.unpack_from('<I', img, s + 12)[0]
        vsize = struct.unpack_from('<I', img, s + 8)[0]
        if vsize and sva < size_of_headers:
            target = (size_of_headers + section_align - 1) // section_align * section_align
            delta = target - sva
            struct.pack_into('<I', img, s + 12, target)
    if delta:
        # 入口原先是相对该节起点的 RVA，同步平移；不用 ELF e_entry，
        # 因为 objcopy 可能已对入口做过自己的偏移换算。
        entry = struct.unpack_from('<I', img, opt + 16)[0]
        struct.pack_into('<I', img, opt + 16, entry + delta)

    va = (size_of_image + section_align - 1) // section_align * section_align
    raw_size = (len(reloc) + file_align - 1) // file_align * file_align
    raw_ptr = (len(img) + file_align - 1) // file_align * file_align
    new_sec = sec_table + nsec * 40
    if new_sec + 40 > size_of_headers:
        raise RuntimeError("no space in PE header for .reloc section")

    struct.pack_into('<8sIIIIIIHHI', img, new_sec,
                     b'.reloc', len(reloc), va, raw_size, raw_ptr,
                     0, 0, 0, 0, RELOC_SECTION_FLAGS)
    # COFF: 节数 +1，清掉 relocations stripped
    struct.pack_into('<H', img, coff + 2, nsec + 1)
    struct.pack_into('<H', img, coff + 18,
                     characteristics & ~IMAGE_FILE_RELOCS_STRIPPED)
    # Optional header
    struct.pack_into('<I', img, opt + 56,
                     va + (len(reloc) + section_align - 1) // section_align * section_align)
    struct.pack_into('<II', img, opt + 112 + 5 * 8, va, len(reloc))
    struct.pack_into('<I', img, opt + 64, 0)
    struct.pack_into('<I', img, opt + 64, pe_checksum(bytes(img) + b'\0' * (raw_ptr - len(img))
                                                      + reloc.ljust(raw_size, b'\0')))

    img += b'\0' * (raw_ptr - len(img))
    img += reloc.ljust(raw_size, b'\0')
    with open(pe_path, 'wb') as f:
        f.write(img)
    return len(rvas)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit("usage: pe_reloc.py BOOTX64.EFI bootx64.so")
    n = patch(sys.argv[1], sys.argv[2])
    print(f"pe_reloc: {n} DIR64 base relocation(s) -> .reloc")
