#!/usr/bin/env python3
"""校验 include/ai/uefi.h 中的 UEFI 协议 GUID 与规范值逐字段一致。

GUID 写错不会有任何编译错误，固件只是静默返回 EFI_NOT_FOUND，
极难从现象反查（本项目曾因此让引导程序一直找不到 ESP 卷）。
"""
import re
import sys

# (Data1, Data2, Data3, Data4[8]) —— UEFI 2.x / EDK2 MdePkg 头文件
EXPECTED = {
    'g_efi_loaded_image_protocol_guid':
        (0x5b1b31a1, 0x9562, 0x11d2,
         [0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b]),
    'g_efi_simple_file_system_protocol_guid':
        (0x0964e5b2, 0x6459, 0x11d2,
         [0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b]),
    'g_efi_file_info_guid':
        (0x09576e92, 0x6d3f, 0x11d2,
         [0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b]),
    'g_efi_graphics_output_protocol_guid':
        (0x9042a9de, 0x23dc, 0x4a38,
         [0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a]),
}

PAT = re.compile(
    r'static\s+const\s+struct\s+efi_guid\s+(\w+)\s*=\s*\{'
    r'\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+)\s*,'
    r'\s*\{([^}]*)\}\s*\};', re.S)


def main(path):
    src = open(path, encoding='utf-8').read()
    found = {}
    for m in PAT.finditer(src):
        name = m.group(1)
        data4 = [int(x, 16) for x in re.findall(r'0x[0-9a-fA-F]+', m.group(5))]
        found[name] = (int(m.group(2), 16), int(m.group(3), 16),
                       int(m.group(4), 16), data4)

    for name, want in EXPECTED.items():
        assert name in found, 'GUID %s 未在 %s 中定义' % (name, path)
        got = found[name]
        assert got == want, (
            'GUID %s 与 UEFI 规范不符\n  got  %s\n  want %s'
            % (name, got, want))
    print('UEFI protocol GUIDs: %d/%d match specification'
          % (len(EXPECTED), len(EXPECTED)))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else 'include/ai/uefi.h'))
