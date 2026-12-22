#!/usr/bin/env python3
"""生成 P23 实机探针用的 4 KiB 数据文件（共享页缓存 + 写回）。

布局与 user/pagecache_probe.c 的期望一致：开头魔数，其余为确定性填充，
便于探针写 p[64]=0xa5 后用独立 fd 读回校验写回是否真的落盘。
"""
MAGIC = b"AIOS_P23_PAGECACHE_V1"
SIZE = 4096

buf = bytearray(SIZE)
buf[:len(MAGIC)] = MAGIC
for i in range(len(MAGIC), SIZE):
    buf[i] = (i * 31 + 7) & 0xff

with open("build/p23.bin", "wb") as f:
    f.write(buf)
print("build/p23.bin: %d bytes, magic=%s" % (SIZE, MAGIC.decode()))
assert len(buf) == SIZE and buf[64] != 0xa5
