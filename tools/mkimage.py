#!/usr/bin/env python3
"""AI OS 可启动 FAT32 ESP 镜像生成器（纯标准库，无需 mtools / root / 挂载）。

用法：
  mkimage.py out.img --file /EFI/BOOT/BOOTX64.EFI build/BOOTX64.EFI \
                     --file /AIKERNEL.ELF build/AIKERNEL.ELF

UEFI 固件在可移动介质上按 /EFI/BOOT/BOOTX64.EFI 查找启动程序。
文件名均满足 8.3 短名，因此不需要实现 LFN 长名目录项。
"""
import argparse
import struct
import uuid
import zlib

BPS = 512
ESP_START_LBA = 2048          # GPT ESP 起始（前 1 MiB 留给 GPT）
EFI_SYSTEM_GUID = uuid.UUID('C12A7328-F81F-11D2-BA4B-00A0C93EC93B')
DISK_GUID = uuid.UUID('41494F53-0000-4F53-0000-000000000001')
SPC = 1                      # 1 扇区/簇 = 512 B；保证 64 MiB 镜像 > 65525 簇（FAT32 规格下限）
CLUSTER_BYTES = BPS * SPC
RESERVED = 32
NUM_FATS = 2
EOC = 0x0FFFFFFF


def name83(name):
    stem, dot, ext = name.upper().partition('.')
    if not dot and ext:
        raise ValueError("bad filename: " + name)
    return (stem.ljust(8)[:8] + ext.ljust(3)[:3]).encode('ascii')


def dirent(name, attr, first_cluster, size):
    return struct.pack('<11sBBBHHHHHHHI',
                       name, attr, 0, 0,       # Name, Attr, NTRes, CrtTimeTenth
                       0, 0, 0,                # CrtTime, CrtDate, LstAccDate
                       (first_cluster >> 16) & 0xffff,
                       0, 0,                   # WrtTime, WrtDate
                       first_cluster & 0xffff, size)


def short_display(short11):
    """8.3 短名还原成规范显示名（NTRes=0 时与 LFN 比较）"""
    stem = short11[:8].decode('ascii').rstrip()
    ext = short11[8:11].decode('ascii').rstrip()
    return stem + ('.' + ext if ext else '')


def lfn_checksum(short11):
    s = 0
    for b in short11:
        s = (((s & 1) << 7) + (s >> 1) + b) & 0xff
    return s


def lfn_entries(name, short11):
    """为超过 8.3 的文件名生成 FAT LFN 目录项（倒序，紧挨短名项之前）。"""
    units = [ord(c) for c in name]
    units.append(0x0000)                       # 终止符
    while len(units) % 13:
        units.append(0xffff)                   # 填充
    n = len(units) // 13
    cks = lfn_checksum(short11)
    out = []
    for i in range(n, 0, -1):
        chunk = units[(i - 1) * 13:i * 13]
        e = bytearray(32)
        e[0] = i | (0x40 if i == n else 0)
        for j, u in enumerate(chunk[0:5]):
            struct.pack_into('<H', e, 1 + 2 * j, u)
        e[11] = 0x0f                          # ATTR_LFN
        e[13] = cks
        for j, u in enumerate(chunk[5:11]):
            struct.pack_into('<H', e, 14 + 2 * j, u)
        for j, u in enumerate(chunk[11:13]):
            struct.pack_into('<H', e, 28 + 2 * j, u)
        out.append(bytes(e))
    return out


class Fat32:
    def __init__(self, size_mib, hidden_sectors=0):
        self.hidden_sectors = hidden_sectors
        self.total_sectors = size_mib * 1024 * 1024 // BPS
        self.fat_sectors = 1
        while True:
            data_sectors = self.total_sectors - RESERVED - NUM_FATS * self.fat_sectors
            clusters = data_sectors // SPC
            need = ((clusters + 2) * 4 + BPS - 1) // BPS
            if need <= self.fat_sectors:
                break
            self.fat_sectors = need
        self.data_sector = RESERVED + NUM_FATS * self.fat_sectors
        self.cluster_count = (self.total_sectors - self.data_sector) // SPC + 2
        self.buf = bytearray(self.total_sectors * BPS)
        self.next_cluster = 3            # 2 = 根目录
        self.set_fat(0, 0x0FFFFFF8)
        self.set_fat(1, EOC)
        self.set_fat(2, EOC)

    def fat_offset(self, n):
        return RESERVED * BPS + n * 4

    def set_fat(self, n, value):
        struct.pack_into('<I', self.buf, self.fat_offset(n), value & 0x0FFFFFFF)

    def cluster_offset(self, n):
        return (self.data_sector + (n - 2) * SPC) * BPS

    def alloc(self):
        c = self.next_cluster
        if c >= self.cluster_count:
            raise RuntimeError("image full")
        self.next_cluster += 1
        self.set_fat(c, EOC)
        return c

    def write_chain(self, first, data):
        c, off = first, 0
        while off < len(data):
            chunk = data[off:off + CLUSTER_BYTES]
            self.buf[self.cluster_offset(c):self.cluster_offset(c) + len(chunk)] = chunk
            off += len(chunk)
            if off < len(data):
                nxt = self.alloc()
                self.set_fat(c, nxt)
                c = nxt
        return c

    def write_dir(self, cluster, entries, parent=None):
        out = bytearray()
        if parent is not None:       # FAT32 根目录不含 . / ..
            out += dirent(b'.          ', 0x10, cluster, 0)
            # FAT32 中父目录为根目录时 '..' 的簇号必须是 0
            out += dirent(b'..         ', 0x10, 0 if parent == 2 else parent, 0)
        else:
            out += dirent(b'AIOS       ', 0x08, 0, 0)   # 卷标，需与 BS_VolLab 一致
        for longname, short, attr, first, size in entries:
            if longname and longname.upper() != short_display(short):
                out += b''.join(lfn_entries(longname, short))
            out += dirent(short, attr, first, size)
        self.write_chain(cluster, bytes(out))

    def finalize(self):
        fat = bytes(self.buf[RESERVED * BPS:
                             RESERVED * BPS + self.fat_sectors * BPS])
        self.buf[(RESERVED + self.fat_sectors) * BPS:
                 (RESERVED + 2 * self.fat_sectors) * BPS] = fat

        bs = bytearray(BPS)
        bs[0:3] = b'\xeb\x58\x90'
        bs[3:11] = b'AIOSFAT '
        struct.pack_into('<H', bs, 11, BPS)
        bs[13] = SPC
        struct.pack_into('<H', bs, 14, RESERVED)
        bs[16] = NUM_FATS
        struct.pack_into('<H', bs, 19, 0)              # BPB_TotSec16
        bs[21] = 0xF8                                 # BPB_Media
        struct.pack_into('<H', bs, 24, 63)             # SecPerTrk
        struct.pack_into('<H', bs, 26, 255)            # NumHeads
        struct.pack_into('<I', bs, 28, self.hidden_sectors)
        struct.pack_into('<I', bs, 32, self.total_sectors)
        struct.pack_into('<I', bs, 36, self.fat_sectors)
        struct.pack_into('<I', bs, 44, 2)              # RootClus
        struct.pack_into('<H', bs, 48, 1)              # FSInfo 扇区
        struct.pack_into('<H', bs, 50, 6)              # 备份引导扇区
        bs[64] = 0x80
        bs[66] = 0x29
        struct.pack_into('<I', bs, 67, 0x41494F53)
        bs[71:82] = b'AIOS       '
        bs[82:90] = b'FAT32   '
        bs[510:512] = b'\x55\xaa'
        self.buf[0:BPS] = bs
        self.buf[6 * BPS:7 * BPS] = bs                 # 备份引导扇区

        fsi = bytearray(BPS)
        struct.pack_into('<I', fsi, 0, 0x41615252)
        struct.pack_into('<I', fsi, 484, 0x61417272)
        struct.pack_into('<I', fsi, 488, self.cluster_count - self.next_cluster)
        struct.pack_into('<I', fsi, 492, self.next_cluster)
        struct.pack_into('<I', fsi, 508, 0xAA550000)
        self.buf[BPS:2 * BPS] = fsi
        self.buf[7 * BPS:8 * BPS] = fsi


def build_tree(files):
    root = {'dirs': {}, 'files': []}
    for vfs, host in files:
        parts = [p for p in vfs.strip('/').split('/') if p]
        if not parts or '.' not in parts[-1]:
            raise ValueError("vfs path must be a file: " + vfs)
        node = root
        for part in parts[:-1]:
            node = node['dirs'].setdefault(part, {'dirs': {}, 'files': []})
        node['files'].append((parts[-1], host))
    return root


def populate(img, node, cluster, parent=None):
    entries = []
    for name, child in node['dirs'].items():
        c = img.alloc()
        entries.append((name, name83(name), 0x10, c, 0))
        populate(img, child, c, cluster)
    for name, host in node['files']:
        with open(host, 'rb') as f:
            data = f.read()
        c = img.alloc()
        img.write_chain(c, data)
        entries.append((name, name83(name), 0x20, c, len(data)))
    img.write_dir(cluster, entries, parent)


def gpt_header(my_lba, alternate_lba, first_usable, last_usable,
               entries_lba, entries_crc):
    hdr = struct.pack('<8sIIIIQQQQ16sQIII',
                      b'EFI PART', 0x00010000, 92, 0, 0,
                      my_lba, alternate_lba, first_usable, last_usable,
                      DISK_GUID.bytes_le, entries_lba, 128, 128, entries_crc)
    crc = zlib.crc32(hdr[:92]) & 0xffffffff
    return hdr[:16] + struct.pack('<I', crc) + hdr[20:]


def protective_mbr(total_sectors):
    m = bytearray(BPS)
    # 一个 0xEE（GPT protective）分区，覆盖整个磁盘
    p = struct.pack('<B3sB3sII', 0, b'\x00\x02\x00', 0xee, b'\xff\xff\xff',
                    1, min(total_sectors - 1, 0xffffffff))
    m[0x1be:0x1be + 16] = p
    m[0x1fe:0x200] = b'\x55\xaa'
    return m


def build_disk(fs_bytes, gpt):
    """把 FAT32 文件系统字节串封装成带 GPT 的可启动 ESP 磁盘。"""
    if not gpt:
        return fs_bytes
    esp_sectors = len(fs_bytes) // BPS
    entries_lba = ESP_START_LBA + esp_sectors
    total = entries_lba + 32 + 1           # 备份分区表 32 扇区 + 备份头 1 扇区
    last_usable = entries_lba - 1

    entries = bytearray(128 * 128)
    name = 'AI OS ESP'.encode('utf-16le').ljust(72, b'\0')
    struct.pack_into('<16s16sQQQ72s', entries, 0,
                     EFI_SYSTEM_GUID.bytes_le,
                     uuid.UUID('41494F53-0000-4F53-0000-000000000002').bytes_le,
                     ESP_START_LBA, last_usable, 0, name)
    entries_crc = zlib.crc32(bytes(entries)) & 0xffffffff

    disk = bytearray(total * BPS)
    disk[0:BPS] = protective_mbr(total)
    disk[BPS:BPS + 92] = gpt_header(1, total - 1, 34, last_usable, 2, entries_crc)
    disk[2 * BPS:2 * BPS + len(entries)] = entries
    disk[ESP_START_LBA * BPS:ESP_START_LBA * BPS + len(fs_bytes)] = fs_bytes
    disk[entries_lba * BPS:entries_lba * BPS + len(entries)] = entries
    disk[(total - 1) * BPS:(total - 1) * BPS + 92] = gpt_header(
        total - 1, 1, 34, last_usable, entries_lba, entries_crc)
    return bytes(disk)


def main():
    ap = argparse.ArgumentParser(description="AI OS FAT32 ESP image builder")
    ap.add_argument('output')
    ap.add_argument('--file', nargs=2, action='append', default=[],
                    metavar=('VFSPATH', 'HOSTPATH'))
    ap.add_argument('--data', nargs=2, action='append', default=[],
                    metavar=('VFSPATH', 'TEXT'),
                    help='把内联文本写成卷内文件（用于 startup.nsh 等）')
    ap.add_argument('--size', type=int, default=64, metavar='MiB')
    ap.add_argument('--no-gpt', action='store_true',
                    help='输出裸 FAT32 卷而非 GPT+ESP 磁盘')
    args = ap.parse_args()

    gpt = not args.no_gpt
    img = Fat32(args.size, hidden_sectors=ESP_START_LBA if gpt else 0)
    files = list(args.file)
    import tempfile
    for vpath, text in args.data:
        text = text.replace('\\r\\n', '\r\n').replace('\\n', '\n')
        with tempfile.NamedTemporaryFile(delete=False) as f:
            f.write(text.encode('utf-8'))
            files.append([vpath, f.name])
    populate(img, build_tree(files), 2)
    img.finalize()
    with open(args.output, 'wb') as f:
        f.write(build_disk(bytes(img.buf), gpt))
    print(f"{args.output}: {'GPT+ESP' if gpt else 'raw FAT32'}, "
          f"FAT32 {args.size} MiB, {img.fat_sectors} FAT sectors, "
          f"{img.next_cluster - 2} clusters used")


if __name__ == '__main__':
    main()
