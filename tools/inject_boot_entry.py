#!/usr/bin/env python3
"""把 OVMF 自动生成的「短 HD 设备路径」启动项补全成完整路径。

背景：OVMF 枚举磁盘后生成的 Boot#### 以 HD(...) 节点结尾（无
MEDIA_FILEPATH_DP），BdsDxe 用 LoadImage(BootPolicy=TRUE) 加载时返回
EFI_UNSUPPORTED。virt-fw-vars 的 --append-boot-filepath 生成的是纯
FilePath 节点（同样没有硬件前缀），也会 Unsupported。

正确做法：新建一个「手动」启动项（Boot0099，OptionalData 为空，不带
mBmAutoCreateBootOptionGuid），设备路径复制 OVMF 探测出的硬件路径
（PciRoot/Pci/Msg(ATA)），补上 HD(1,GPT,...) 分区节点和 MEDIA_FILEPATH_DP
节点，设为 BootOrder 唯一项。HD 节点必不可少：Ata 节点指向整块磁盘，
只有带 HD 分区节点的路径才能定位到 ESP 的 SimpleFileSystem 卷。
不能修改 OVMF 自动项：EfiBootManagerRefreshAllBootOption 会把带 auto GUID
且路径与枚举结果不符的项删掉再重建，注入的 FilePath 会被覆盖。

用法： python3 tools/inject_boot_entry.py build/OVMF_VARS.fd build/ai-os.img
"""
import sys
import struct
import uuid

from virt.firmware.varstore import autodetect
from virt.firmware.efi import devpath
from virt.firmware.efi import bootentry

FILEPATH = '\\EFI\\BOOT\\BOOTX64.EFI'


def esp_hd_node(img_path):
    """从 GPT 磁盘镜像读分区 1 的 HD 设备路径节点（UEFI 标准形式）"""
    with open(img_path, 'rb') as f:
        f.seek(512 + 72)
        part_lba = struct.unpack('<Q', f.read(8))[0]   # GPT 头 PartitionEntryLBA
        f.seek(512 + 80)
        nentries = struct.unpack('<I', f.read(4))[0]
        f.seek(512 + 84)
        esize = struct.unpack('<I', f.read(4))[0]
        f.seek(part_lba * 512)
        e = f.read(esize)
    if len(e) < esize or nentries < 1:
        raise RuntimeError('cannot read GPT partition entry')
    raw = e[16:32]
    start = struct.unpack_from('<Q', e, 32)[0]
    end = struct.unpack_from('<Q', e, 40)[0]
    if end < start:
        raise RuntimeError('invalid ESP partition range')
    guid = str(uuid.UUID(bytes_le=raw)).upper()
    node = devpath.DevicePathElem()
    node.set_gpt(1, start, end - start + 1, guid)
    print('ESP HD node: HD(1,GPT,%s,0x%x,0x%x)' % (guid, start, end - start + 1))
    return node


def main(path, img_path):
    varstore = autodetect.open_varstore(path)
    if varstore is None:
        print('unknown OVMF varstore format', path)
        return 1
    vl = varstore.get_varlist()

    chosen = None
    shell_idx = None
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
        has_fp = any(el.is_type(0x04, 0x04) for el in dp)
        # OVMF 自动枚举出的项以 Ata(Primary,Master,0x0) 或 HD(...) 结尾，
        # 都没有 FilePath 节点；带硬件前缀的项才是可补全的候选。
        has_hw = any(el.devtype in (0x01, 0x02, 0x03) for el in dp)
        print('found %s: %s' % (name, entry))
        if 'shell' in str(entry.title).lower():
            shell_idx = idx
        if has_hw and not has_fp and chosen is None:
            chosen = (name, idx, var, entry)

    if chosen is None:
        print('ERROR: no firmware-enumerated boot entry in varstore.')
        print('Run QEMU once with this VARS file first (warm-up pass) so OVMF')
        print('writes Boot#### entries before injecting the file path node.')
        return 2
    name, idx, var, entry = chosen
    # 复制硬件路径节点，末尾补 FilePath；不改动 OVMF 自动项本身
    dp = devpath.DevicePath()
    for el in entry.devicepath:
        dp.append(devpath.DevicePathElem(bytes(el)))
    dp.append(esp_hd_node(img_path))
    fp = devpath.DevicePathElem()
    fp.set_filepath(FILEPATH)
    dp.append(fp)

    # EfiVarList.set_boot_entry 内部会把 title 转成 UCS-16 字符串
    vl.set_boot_entry(0x99, 'AI OS', dp)
    print('created Boot0099: title="AI OS" devpath=%s (source %s)' % (dp, name))

    order = vl.get('BootOrder')
    if order is None:
        order = vl.create('BootOrder')
    # 优先让 OVMF 内置 EFI Shell 启动：它会自动执行 ESP 根目录的
    # startup.nsh，用 LoadImage(FALSE) 直接加载 BOOTX64.EFI，绕开
    # EfiBootManagerConnectDevicePath / 启动项展开这条一直卡住的路径。
    boot_order = [0x99] if shell_idx is None else [shell_idx, 0x99]
    order.set_boot_order(boot_order)
    print('BootOrder = ' + ','.join('%04X' % x for x in boot_order))

    varstore.write_varstore(path, vl)
    print('wrote', path)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else 'build/OVMF_VARS.fd',
                  sys.argv[2] if len(sys.argv) > 2 else 'build/ai-os.img'))
