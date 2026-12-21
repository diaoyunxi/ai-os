#!/usr/bin/env python3
"""生成 fat_pread 回归用的大文件与 GPT+ESP FAT32 镜像。"""
import os, struct, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
os.makedirs(BUILD, exist_ok=True)
N = 200 * 1024
b = bytearray(N)
x = 0x12345678
for i in range(N):
    x = (1103515245 * x + 12345) & 0xffffffff
    b[i] = (x >> 16) & 0xff
big = os.path.join(BUILD, "fatpread.bin")
open(big, "wb").write(b)
img = os.path.join(BUILD, "fatpread.img")
subprocess.check_call([sys.executable, os.path.join(ROOT, "tools", "mkimage.py"),
                       img, "--size", "64", "--file", "/BIG.BIN", big])
print("fatpread img: %d KiB BIG.BIN, %s" % (N // 1024, img))
