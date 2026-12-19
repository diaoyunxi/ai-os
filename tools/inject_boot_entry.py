#!/usr/bin/env python3
"""把 OVMF 自动生成的「短 HD 设备路径」启动项补全成完整路径。

背景：OVMF 枚举磁盘后生成的 Boot#### 以 HD(...) 节点结尾（无
MEDIA_FILEPATH_DP），BdsDxe 用 LoadImage(BootPolicy=TRUE) 加载时返回
EFI_UNSUPPORTED。virt-fw-vars 的 --append-boot-filepath 生成的是纯
FilePath 节点（同样没有硬件前缀），也会 Unsupported。

正确做法是保留 OVMF 自己探测出来的硬件路径（PciRoot/.../HD(1,GPT,...)），
在末尾追加一个 MEDIA_FILEPATH_DP 节点指向 \\EFI\\BOOT\\BOOTX64.EFI，
并把该项设为 BootOrder 的唯一项。这正是 UEFI 规范的正常启动项形式。

用法： python3 tools/inject_boot_entry.py build/OVMF_VARS.fd
"""
import sys

from virt.firmware.varstore import autodetect
from virt.firmware.efi import devpath
from virt.firmware.efi import bootentry

FILEPATH = '\\EFI\\BOOT\\BOOTX64.EFI'


def main(path):
    varstore = autodetect.open_varstore(path)
    if varstore is None:
        print('unknown OVMF varstore format', path)
        return 1
    vl = varstore.get_varlist()

    chosen = None
    for name in sorted(str(k) for k in vl):
        if not (name.startswith('Boot') and len(name) == 8):
            continue
        try:
            idx = int(name[4:], 16)
        except ValueError:
            continue
        var = vl.get(name)
        if var is None:
            continue
        entry = bootentry.BootEntry(data=var.data)
        dp = entry.devicepath
        has_hd = any(el.is_type(0x04, 0x01) for el in dp)
        has_fp = any(el.is_type(0x04, 0x04) for el in dp)
        print('found %s: %s' % (name, entry))
        if has_hd and not has_fp and chosen is None:
            chosen = (name, idx, var, entry)

    if chosen is None:
        print('no short HD boot entry found; creating one from scratch')
        # 无现成项时构造一个 GPT HD 节点 + 文件路径（次选路径）
        name, idx = 'Boot0001', 1
        dp = devpath.DevicePath()
        hd = devpath.DevicePathElem()
        hd.set_gpt(1, 2048, 131072, 'C12A7328-F81F-11D2-BA4B-00A0C93EC93B')
        dp.append(hd)
        fp = devpath.DevicePathElem()
        fp.set_filepath(FILEPATH)
        dp.append(fp)
        var = vl.create(name)
        var.set_boot_entry(bootentry.LOAD_OPTION_ACTIVE, 'AI OS', dp)
    else:
        name, idx, var, entry = chosen
        fp = devpath.DevicePathElem()
        fp.set_filepath(FILEPATH)
        entry.devicepath.append(fp)
        var.data = bytes(entry)
        var.update_time()
        print('patched %s: %s' % (name, entry))

    order = vl.get('BootOrder')
    if order is None:
        order = vl.create('BootOrder')
    order.set_boot_order([idx])
    print('BootOrder = %04X' % idx)

    varstore.write_varstore(path, vl)
    print('wrote', path)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else 'build/OVMF_VARS.fd'))
