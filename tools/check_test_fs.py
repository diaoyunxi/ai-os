#!/usr/bin/env python3
"""外部工具交叉验证：确认 AI OS 内核驱动写入的内容确实落到了标准镜像里。"""
import os
import struct
import subprocess
import sys

OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                   'build', 'fsimg')
NEWTEXT = b'AI OS write test on volume'
fail = 0


def check(name, ok, extra=''):
    global fail
    print(('ok  : ' if ok else 'FAIL: ') + name + ((' -> ' + extra) if extra else ''))
    if not ok:
        fail += 1


def fat_content(path):
    """解析镜像 FAT 根目录，返回 HELLO.TXT 内容与是否残留 NEW.TXT。"""
    d = open(path, 'rb').read()
    b = d[:512]
    bps = struct.unpack_from('<H', b, 11)[0]
    spc = b[13]
    rsvd = struct.unpack_from('<H', b, 14)[0]
    nf = b[16]
    rootents = struct.unpack_from('<H', b, 17)[0]
    fsz16 = struct.unpack_from('<H', b, 22)[0]
    fsz32 = 0 if fsz16 else struct.unpack_from('<I', b, 36)[0]
    fsz = fsz16 or fsz32
    rootclus = struct.unpack_from('<I', b, 44)[0] if fsz32 else 0
    start = rsvd + nf * fsz + (0 if fsz32 else (rootents * 32 + bps - 1) // bps)
    fat = d[rsvd * bps:(rsvd + fsz) * bps]
    root_sec = start + (rootclus - 2) * spc if fsz32 else rsvd + nf * fsz

    def chain(c):
        out = []
        while 2 <= c < (0xff7 if fsz16 == 0 or fsz32 == 0 else 0xfff7):
            out.append(c)
            if fsz32:
                c = struct.unpack_from('<I', fat, c * 4)[0] & 0x0fffffff
                if c >= 0x0ffffff7:
                    break
            elif b[82:87] == b'FAT32':
                break
            else:
                c = struct.unpack_from('<H', fat, c * 2)[0]
                if c >= 0xfff7:
                    break
        return out

    ent = d[root_sec * bps:root_sec * bps + 64]
    content, newtxt = None, False
    for i in (0, 32):
        e = ent[i:i + 32]
        if not e or e[0] in (0, 0xe5):
            continue
        name = e[:11].decode('ascii', 'replace')
        if name.startswith('NEW     TXT'):
            newtxt = True
        if name.startswith('HELLO   TXT'):
            clus = struct.unpack_from('<H', e, 26)[0] | (struct.unpack_from('<H', e, 20)[0] << 16)
            size = struct.unpack_from('<I', e, 28)[0]
            data = b''
            for c in chain(clus):
                off = (start + (c - 2) * spc) * bps
                data += d[off:off + bps * spc]
            content = data[:size]
    return content, newtxt


for name in ('fat12.img', 'fat16.img', 'fat32.img'):
    content, newtxt = fat_content(os.path.join(OUT, name))
    check(name + ' HELLO.TXT overwritten by kernel driver', content == NEWTEXT,
          repr(content[:40]))
    check(name + ' NEW.TXT deleted', not newtxt)

for name in ('ext2.img', 'ext3.img', 'ext4.img'):
    p = os.path.join(OUT, name)
    r = subprocess.run(['debugfs', '-R', 'cat HELLO.TXT', p],
                       capture_output=True)
    check(name + ' HELLO.TXT overwritten (debugfs)', r.stdout == NEWTEXT,
          repr(r.stdout[:40]))
    ls = subprocess.run(['debugfs', '-R', 'ls -l /', p],
                        capture_output=True).stdout
    check(name + ' NEW.TXT deleted', b'NEW.TXT' not in ls)

p = os.path.join(OUT, 'ntfs.img')
r = subprocess.run(['ntfscat', p, 'HELLO.TXT'], capture_output=True)
check('ntfs.img HELLO.TXT overwritten (ntfscat)', r.stdout == NEWTEXT,
      repr(r.stdout[:40]))
ls = subprocess.run(['ntfsls', p], capture_output=True).stdout
check('ntfs.img NEW.TXT absent', b'NEW.TXT' not in ls)

print('\n%s (%d failure(s))' % ('ALL CHECKS PASSED' if not fail else 'CHECK FAILURES', fail))
sys.exit(1 if fail else 0)
