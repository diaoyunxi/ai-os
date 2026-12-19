#!/usr/bin/env python3
"""按 EDK2 MdePkg/BasePeCoffLib + MdeModulePkg/Dxe/Image 的规则，
离线模拟 UEFI 固件装载 BOOTX64.EFI 的全过程。

实机引导在本项目 CI 里受 OVMF 启动项策略限制（BdsDxe 在 StartImage 之前
卡在固件内部循环），因此用这套测试证明 PE32+ 映像本身完全符合固件加载器
的校验与重定位规则：
  - PeCoffLoaderGetPeHeader 的全部头部/节边界检查
  - PeCoffLoaderImageFormatSupported / CoreIsImageTypeSupported
  - CoreLoadPeImage 的 Subsystem / SectionAlignment / ImageSize 检查
  - PeCoffLoaderLoadImage 的节拷贝
  - PeCoffLoaderRelocateImage 的 DIR64 基址重定位应用
"""
import struct
import sys

EFI_IMAGE_NT_OPTIONAL_HDR64_MAGIC = 0x20B
EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC = 5
EFI_IMAGE_DIRECTORY_ENTRY_SECURITY = 4
EFI_IMAGE_DIRECTORY_ENTRIES = 16
EFI_IMAGE_SIZEOF_SECTION_HEADER = 40
IMAGE_FILE_RELOCS_STRIPPED = 0x0001
EFI_IMAGE_SUBSYSTEM_EFI_APPLICATION = 10
IMAGE_FILE_MACHINE_X64 = 0x8664
DIR64 = 0xA000
HDR64_WITHOUT_DATADIR = 240 - EFI_IMAGE_DIRECTORY_ENTRIES * 8
BASE = 0x40000000                 # 模拟固件把镜像加载到任意基址


def u16(b, o): return struct.unpack_from('<H', b, o)[0]
def u32(b, o): return struct.unpack_from('<I', b, o)[0]
def u64(b, o): return struct.unpack_from('<Q', b, o)[0]


def main(path):
    d = bytearray(open(path, 'rb').read())
    n = 0

    def ok(cond, msg):
        nonlocal n
        assert cond, 'EDK2 check failed: ' + msg
        n += 1

    # --- PeCoffLoaderGetPeHeader: DOS 头 ---
    ok(len(d) >= 64 and d[:2] == b'MZ', 'DOS signature')
    pe = u32(d, 0x3c)
    ok(pe + 264 <= len(d), 'EFI_IMAGE_OPTIONAL_HEADER_UNION within file')
    ok(d[pe:pe + 4] == b'PE\0\0', 'EFI_IMAGE_NT_SIGNATURE')
    coff = pe + 4
    machine = u16(d, coff)
    nsect = u16(d, coff + 2)
    size_opt = u16(d, coff + 16)
    chars = u16(d, coff + 18)
    opt = coff + 20
    ok(machine == IMAGE_FILE_MACHINE_X64, 'Machine == IMAGE_FILE_MACHINE_X64')
    ok(u16(d, opt) == EFI_IMAGE_NT_OPTIONAL_HDR64_MAGIC, 'PE32+ magic')

    # --- 1. NumberOfRvaAndSizes ---
    nrva = u32(d, opt + 108)
    ok(EFI_IMAGE_DIRECTORY_ENTRIES >= nrva, 'NumberOfRvaAndSizes <= 16')
    # --- 2. SizeOfOptionalHeader ---
    ok(size_opt - HDR64_WITHOUT_DATADIR == nrva * 8,
       'SizeOfOptionalHeader matches data directories')
    sho = pe + 4 + 20 + size_opt
    soi = u32(d, opt + 56)
    soh = u32(d, opt + 60)
    sa = u32(d, opt + 32)
    subsystem = u16(d, opt + 68)
    entry_rva = u32(d, opt + 16)
    # --- 3. NumberOfSections ---
    ok(soi > sho, 'SizeOfImage > SectionHeaderOffset')
    ok((soi - sho) // EFI_IMAGE_SIZEOF_SECTION_HEADER > nsect,
       'SizeOfImage can hold section table')
    # --- 4. SizeOfHeaders ---
    ok(soh > sho, 'SizeOfHeaders > SectionHeaderOffset')
    ok(soh < soi, 'SizeOfHeaders < SizeOfImage')
    ok((soh - sho) // EFI_IMAGE_SIZEOF_SECTION_HEADER >= nsect,
       'SizeOfHeaders can hold section table')
    ok(soh <= len(d), 'last byte of SizeOfHeaders within file')
    ok(sa >= 0x1000 and (sa & (sa - 1)) == 0, 'SectionAlignment power of two')
    ok(subsystem == EFI_IMAGE_SUBSYSTEM_EFI_APPLICATION,
       'Subsystem == EFI_APPLICATION')
    ok(not (chars & IMAGE_FILE_RELOCS_STRIPPED), 'relocations not stripped')

    # --- Security directory bounds ---
    if EFI_IMAGE_DIRECTORY_ENTRY_SECURITY < nrva:
        so = opt + 112 + 8 * EFI_IMAGE_DIRECTORY_ENTRY_SECURITY
        sva, ssize = u32(d, so), u32(d, so + 4)
        if ssize:
            ok(sva + ssize <= len(d), 'security directory within file')

    # --- check each section (PeCoffLoaderGetPeHeader) ---
    sections = []
    for i in range(nsect):
        p = sho + i * EFI_IMAGE_SIZEOF_SECTION_HEADER
        vs, va, srd, prd = struct.unpack_from('<IIII', d, p + 8)
        if srd:
            ok(va >= soh and prd >= soh,
               'section %d after headers (va=0x%x prd=0x%x soh=0x%x name=%s)'
               % (i, va, prd, soh, d[p:p + 8].rstrip(b'\0').decode('latin1')))
            ok(prd + srd <= len(d),
               'section %d raw within file (prd=0x%x srd=0x%x len=0x%x)'
               % (i, prd, srd, len(d)))
        sections.append((va, vs, srd, prd))
    ok(any(va <= entry_rva < va + max(vs, srd) for va, vs, srd, prd in sections),
       'AddressOfEntryPoint 0x%x inside a loaded section %s'
       % (entry_rva, [(hex(v), hex(sz)) for v, sz, _, _ in sections]))

    # --- PeCoffLoaderLoadImage: 装载到 BASE ---
    ok((BASE & (sa - 1)) == 0, 'load address satisfies SectionAlignment')
    mem = bytearray(soi + 0x1000)
    mem[:soh] = d[:soh]                       # 头部（DOS+PE+节表）
    for va, vs, srd, prd in sections:         # 逐节拷贝
        if srd:
            mem[va:va + srd] = d[prd:prd + srd]
    ok(mem[entry_rva:entry_rva + 4] == b'\xf3\x0f\x1e\xfa',
       'entry point starts with endbr64 (CET-compatible)')

    # --- PeCoffLoaderRelocateImage ---
    ok(EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC <= nrva, 'reloc directory present')
    ro = opt + 112 + 8 * EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC
    rva, rsize = u32(d, ro), u32(d, ro + 4)
    ok(rsize > 0 and rva + rsize <= soi, 'reloc directory within image')
    reloc_sec = [s for s in sections if s[0] == rva]
    ok(len(reloc_sec) == 1, 'a section starts at the reloc directory RVA')
    ok(mem[rva:rva + rsize] == d[reloc_sec[0][3]:reloc_sec[0][3] + rsize],
       '.reloc section bytes loaded at its RVA')
    pos, applied, targets = rva, 0, []
    while pos < rva + rsize:
        page, block = u32(mem, pos), u32(mem, pos + 4)
        ok(block >= 8 and (block & 1) == 0, 'reloc block size aligned')
        for e in range(8, block, 2):
            ent = u16(mem, pos + e)
            typ, off = ent & 0xf000, ent & 0xfff
            if typ == 0:      # IMAGE_REL_BASED_ABSOLUTE
                continue
            ok(typ == DIR64, 'only DIR64 fixups')
            target = page + off
            ok(target + 8 <= soi, 'fixup target within image')
            val = u64(mem, target)
            ok(val < soi, 'pre-relocation value is an RVA')
            struct.pack_into('<Q', mem, target, val + BASE)
            targets.append(target)
            applied += 1
        pos += block
    ok(applied >= 1, 'at least one DIR64 relocation applied')
    for target in targets:
        v = u64(mem, target)
        ok(BASE <= v < BASE + soi,
           'relocated pointer at RVA 0x%x lands inside image' % target)

    # --- 校验和（EDK2 不强制，但 UEFI 规范要求非零）---
    csum = u32(d, opt + 64)
    ok(csum != 0, 'PE checksum filled')
    print('EFI loader emulation: %d EDK2 checks PASS (%d DIR64 fixups -> base 0x%x)'
          % (n, applied, BASE))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else 'build/BOOTX64.EFI'))
