#!/usr/bin/env python3
"""生成文件系统与分区表测试镜像（make test-fs 的第一步）。

产物全部落在 build/fsimg/：
  fat12/fat16/fat32/ext2/ext3/ext4/ntfs 单卷镜像（带测试文件）
  disk_gpt.img   : GPT 磁盘，多个分区分别装入上述镜像
  disk_mbr.img   : MBR + EBR 逻辑分区磁盘
用系统 mkfs.*/debugfs/ntfscp/sgdisk 生成，保证是标准格式而非自造格式。
"""
import os
import shutil
import struct
import subprocess
import sys

OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                   'build', 'fsimg')
HELLO = b'Hello from AI OS filesystem test!\n'


def sh(cmd, check=True):
    r = subprocess.run(cmd, shell=True, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL)
    if check and r.returncode:
        print('FAILED:', cmd)
        sys.exit(1)
    return r.returncode


def put_u16(b, o, v): struct.pack_into('<H', b, o, v)
def put_u32(b, o, v): struct.pack_into('<I', b, o, v)
def put_str(b, o, s, n): b[o:o+n] = s.encode('ascii')[:n].ljust(n, b'\0')



def make_fat(fat, size, label, name):
    img = os.path.join(OUT, name)
    sh(f'truncate -s {size} {img}')
    sh(f'mkfs.vfat -F {fat} -s 1 -n {label} {img}')
    with open(img, 'r+b') as f:
        boot = bytearray(f.read(512))
        bps = struct.unpack_from('<H', boot, 11)[0]
        spc = boot[13]
        rsvd = struct.unpack_from('<H', boot, 14)[0]
        nf = boot[16]
        rootents = struct.unpack_from('<H', boot, 17)[0]
        tot16 = struct.unpack_from('<H', boot, 19)[0]
        tot32 = struct.unpack_from('<I', boot, 32)[0]
        fat16 = struct.unpack_from('<H', boot, 22)[0]
        fat32 = 0 if fat16 else struct.unpack_from('<I', boot, 36)[0]
        fsz = fat16 or fat32
        tot = tot16 or tot32
        root_secs = (rootents * 32 + bps - 1) // bps if fat32 == 0 else 0
        data_start = rsvd + nf * fsz + root_secs
        clusters = (tot - data_start) // spc
        csize = bps * spc
        data_clus = 3 if fat32 else 2
        # 目录项：短名 HELLO.TXT，簇 2，size = len(hello)
        ent = bytearray(32)
        put_str(ent, 0, 'HELLO   TXT', 11)
        ent[11] = 0x20
        put_u16(ent, 20, 0)
        put_u16(ent, 26, data_clus)
        put_u32(ent, 28, len(HELLO))
        if fat32:
            root_lba = struct.unpack_from('<I', boot, 44)[0]
            root_sec = rsvd + nf * fsz + (root_lba - 2) * spc
        else:
            root_sec = rsvd + nf * fsz
        f.seek(root_sec * bps)
        f.write(ent)
        # FAT 表：簇 2 = EOC
        eoc = 0xfff if fat == '12' else (0xffff if fat == '16' else 0x0fffffff)
        for k in range(nf):
            off = (rsvd + k * fsz) * bps
            f.seek(off)
            table = bytearray(f.read(fsz * bps))
            if fat == '12':
                # 簇2 项位于 byte3 与 byte4 低半字节（簇3 在 byte4高半/byte5）
                off2 = data_clus * 3 // 2
                if data_clus & 1:
                    table[off2] = (table[off2] & 0x0f) | ((eoc & 0x0f) << 4)
                    table[off2 + 1] = (eoc >> 4) & 0xff
                else:
                    table[off2] = eoc & 0xff
                    table[off2 + 1] = (table[off2 + 1] & 0xf0) | ((eoc >> 8) & 0x0f)
            elif fat == '16':
                put_u16(table, 2 * data_clus, eoc)
            else:
                put_u32(table, 4 * data_clus, eoc)
            f.seek(off)
            f.write(table)
        # 数据簇 2
        cl = bytearray(csize)
        cl[:len(HELLO)] = HELLO
        f.seek((data_start + (data_clus - 2) * spc) * bps)
        f.write(cl)
    return img


def make_ext(ver, extra=''):
    img = os.path.join(OUT, 'ext%s.img' % ver)
    sh(f'truncate -s 8M {img}')
    sh(f'mkfs.ext{ver} -q -F -b 1024 {extra} -L EXT{ver}VOL {img}')
    with open('/tmp/aios_hello.txt', 'wb') as f:
        f.write(HELLO)
    sh(f'debugfs -w -R "write /tmp/aios_hello.txt HELLO.TXT" {img}')
    sh(f'debugfs -w -R "mkdir SUBDIR" {img}')
    return img


def make_ntfs():
    img = os.path.join(OUT, 'ntfs.img')
    sh('truncate -s 16M ' + img)
    sh('mkfs.ntfs -q -F -L NTFSVOL ' + img)
    with open('/tmp/aios_hello.txt', 'wb') as f:
        f.write(HELLO)
    sh(f'ntfscp -f {img} /tmp/aios_hello.txt HELLO.TXT')
    return img


def write_at(path, off, data):
    with open(path, 'r+b') as f:
        f.seek(off)
        f.write(data)


def embed(dst, src, lba):
    with open(src, 'rb') as a, open(dst, 'r+b') as b:
        b.seek(lba * 512)
        shutil.copyfileobj(a, b)


def make_gpt_disk(images):
    """GPT 磁盘：4 个分区，分别装入 fat32 / ext2 / ext4 / ntfs 镜像。"""
    p = os.path.join(OUT, 'disk_gpt.img')
    sh('truncate -s 256M ' + p)
    sh('sgdisk -o ' + p)
    # 每分区 48 MiB（足够容纳 33M FAT32）
    guides = {
        'fat32': 'EBD0A0A2-B9E5-4433-87C0-68B6B72699C7',
        'ext2':  '0FC63DAF-8483-4772-8E79-3D69D8477DE4',
        'ext4':  '0FC63DAF-8483-4772-8E79-3D69D8477DE4',
        'ntfs':  'EBD0A0A2-B9E5-4433-87C0-68B6B72699C7',
    }
    starts = []
    for i, (key, img) in enumerate(images):
        start = 2048 + i * (48 * 1024 * 1024 // 512)
        starts.append(start)
        sh(f'sgdisk -n {i+1}:{start}:+48M -t {i+1}:{guides[key]} '
           f'-c {i+1}:AIOS-{key.upper()} {p}')
    for (key, img), st in zip(images, starts):
        embed(p, img, st)
    sh('sgdisk -v ' + p)
    return p


def mbr_entry(buf, off, typ, start, count):
    buf[off + 0] = 0
    buf[off + 1:off + 4] = bytes([0xfe, 0xff, 0xff])
    buf[off + 4] = typ
    buf[off + 5:off + 8] = bytes([0xff, 0xff, 0xff])
    put_u32(buf, off + 8, start)
    put_u32(buf, off + 12, count)
    buf[510] = 0x55
    buf[511] = 0xaa


def make_mbr_disk(images):
    """MBR + 扩展分区(EBR) 逻辑分区：主 FAT16/NTFS，逻辑 FAT12/ext2。"""
    p = os.path.join(OUT, 'disk_mbr.img')
    sh('truncate -s 128M ' + p)
    fat16, fat12, ext2, ntfs = images
    # 布局（LBA）：2048 主1 fat16(8M) | 18432 扩展区 | 81920 主3 ntfs(16M)
    mbr = bytearray(512)
    mbr_entry(mbr, 446, 0x06, 2048, 16384)
    mbr_entry(mbr, 462, 0x05, 18432, 81920 - 18432)
    mbr_entry(mbr, 478, 0x07, 81920, 32768)
    write_at(p, 0, mbr)
    e1 = bytearray(512)
    mbr_entry(e1, 446, 0x01, 63, 4096 - 63)              # 逻辑1 fat12 2M
    mbr_entry(e1, 462, 0x05, 8192, 81920 - 18432 - 8192) # 下一个 EBR
    write_at(p, 18432 * 512, e1)
    e2 = bytearray(512)
    mbr_entry(e2, 446, 0x83, 63, 16384)                   # 逻辑2 ext2 8M
    write_at(p, (18432 + 8192) * 512, e2)
    entries = [(2048, fat16), (18432 + 63, fat12),
               (18432 + 8192 + 63, ext2), (81920, ntfs)]
    for lba, img in entries:
        embed(p, img, lba)
    return p


def main():
    os.makedirs(OUT, exist_ok=True)
    for f in os.listdir(OUT):
        os.remove(os.path.join(OUT, f))
    fat12 = make_fat('12', '1440K', 'FAT12VOL', 'fat12.img')
    fat16 = make_fat('16', '8M', 'FAT16VOL', 'fat16.img')
    fat32 = make_fat('32', '33M', 'FAT32VOL', 'fat32.img')
    ext2 = make_ext('2', '-O ^resize_inode,^metadata_csum')
    ext3 = make_ext('3', '-O ^resize_inode,^metadata_csum')
    ext4 = make_ext('4', '-O extent,^64bit,^metadata_csum -I 256')
    ntfs = make_ntfs()
    make_gpt_disk([('fat32', fat32), ('ext2', ext2), ('ext4', ext4), ('ntfs', ntfs)])
    make_mbr_disk([fat16, fat12, ext2, ntfs])
    print('test images in', OUT)
    for f in sorted(os.listdir(OUT)):
        print(' ', f, os.path.getsize(os.path.join(OUT, f)))


if __name__ == '__main__':
    main()
