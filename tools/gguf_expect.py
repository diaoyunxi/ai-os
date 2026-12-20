#!/usr/bin/env python3
"""独立 Python GGUF 解析器：为 test-gguf-loader 生成期望值头文件。

不复用仓库任何 C/GGUF 生成代码，从二进制字节流按规范重新解析一遍，
用于交叉验证 user/gguf_loader.c 的 header / KV / tensor info 解析。
"""
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, 'build')
OUT = os.path.join(BUILD, 'gguf_expect.h')

FILES = [
    'tiny.gguf', 'tiny_q6.gguf', 'tiny_q6_steps.gguf',
    'tiny_tf.gguf', 'tiny_llama.gguf',
    'tiny_llama_a.gguf', 'tiny_llama_b.gguf', 'bpe_tok.gguf',
    'tiny_llama_q4.gguf',
]
SCALAR = {0: '>B', 1: '>b'}  # 占位，实际全用小端


def rd32(p, o): return struct.unpack_from('<I', p, o)[0]
def rd64(p, o): return struct.unpack_from('<Q', p, o)[0]
def rdf32(p, o): return struct.unpack_from('<f', p, o)[0]
def rdf64(p, o): return struct.unpack_from('<d', p, o)[0]


def rstr(p, o):
    n = rd64(p, o); o += 8
    v = p[o:o + n].decode('utf-8'); o += n
    return v, o


def skip_value(p, o, t):
    sz = {0: 1, 1: 1, 2: 2, 3: 2, 4: 4, 5: 4, 6: 4, 7: 1,
          10: 8, 11: 8, 12: 8}
    if t in sz:
        return o + sz[t]
    if t == 8:
        _, o2 = rstr(p, o)
        return o2
    if t == 9:
        et = rd32(p, o); cnt = rd64(p, o + 4); o += 12
        for _ in range(cnt):
            o = skip_value(p, o, et)
        return o
    raise ValueError('unknown value type %d' % t)


def parse(path):
    p = open(path, 'rb').read()
    assert p[:4] == b'GGUF'
    ver = rd32(p, 4)
    nt, nkv = rd64(p, 8), rd64(p, 16)
    o = 24
    align = 32
    kvs = []
    for _ in range(nkv):
        key, o = rstr(p, o)
        t = rd32(p, o); o += 4
        val = None
        if key == 'general.alignment' and t == 4:
            val = rd32(p, o)
        if key == 'general.alignment' and t == 10:
            val = rd64(p, o)
        if val:
            align = val
        kvs.append((key, t))
        o = skip_value(p, o, t)
    tensors = []
    for _ in range(nt):
        name, o = rstr(p, o)
        nd = rd32(p, o); o += 4
        dims = []
        for _ in range(nd):
            dims.append(rd64(p, o)); o += 8
        ty = rd32(p, o); o += 4
        off = rd64(p, o); o += 8
        nelem = 1
        for d in dims:
            nelem *= d
        tensors.append((name, ty, nelem, off))
    data_off = (o + align - 1) & ~(align - 1)
    return dict(ver=ver, align=align, nt=nt, nkv=nkv, data_off=data_off,
                kvs=kvs, tensors=tensors, size=len(p))


def main():
    present = [f for f in FILES if os.path.exists(os.path.join(BUILD, f))]
    metas, tens, kvrows = [], [], []
    for fi, f in enumerate(present):
        path = os.path.join(BUILD, f)
        d = parse(path)
        metas.append((fi, d))
        for name, ty, nelem, off in d['tensors']:
            tens.append((fi, name, ty, nelem, off))
        for key, ty in d['kvs']:
            kvrows.append((fi, key, ty))
        print('%-22s v%d align=%-3u tensors=%-3d kv=%-3d data_off=%d'
              % (f, d['ver'], d['align'], d['nt'], d['nkv'], d['data_off']))
    with open(OUT, 'w', encoding='utf-8') as fp:
        fp.write('/* 由 tools/gguf_expect.py 独立解析生成，勿手改 */\n')
        fp.write('#ifndef AI_GGUF_EXPECT_H\n#define AI_GGUF_EXPECT_H\n')
        fp.write('static const char *gguf_expect_paths[] = { %s, 0 };\n'
                 % ', '.join('"build/%s"' % f for f in present))
        fp.write('static const struct { int fi; unsigned ver, align; '
                 'unsigned long long nt, nkv, data_off, size; } gguf_expect_meta[] = {\n')
        for fi, d in metas:
            fp.write('  { %d, %d, %d, %d, %d, %d, %d },\n'
                     % (fi, d['ver'], d['align'], d['nt'], d['nkv'],
                        d['data_off'], d['size']))
        fp.write('};\n')
        fp.write('static const struct { int fi; const char *name; unsigned type; '
                 'unsigned long long nelem, off; } gguf_expect_tensors[] = {\n')
        for fi, name, ty, nelem, off in tens:
            fp.write('  { %d, "%s", %d, %d, %d },\n' % (fi, name, ty, nelem, off))
        fp.write('};\n')
        fp.write('static const struct { int fi; const char *key; unsigned type; } '
                 'gguf_expect_kvs[] = {\n')
        for fi, key, ty in kvrows:
            fp.write('  { %d, "%s", %d },\n' % (fi, key, ty))
        fp.write('};\n#endif\n')
    print('wrote %s (%d files, %d tensors, %d kvs)' % (OUT, len(present), len(tens), len(kvrows)))


if __name__ == '__main__':
    main()
