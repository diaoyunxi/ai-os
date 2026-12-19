#!/usr/bin/env python3
"""生成真实 GGUF v3 的极小模型，用于验证「读 GGUF → 反量化 → 出第一个 token」。

架构 ai-tiny（自研最小图，用于验证算子链，不是 llama.cpp 的模型架构）：
    tok_embeddings[token] -> RMSNorm(norm.weight) -> output.weight(Q8_0) -> argmax
张量：F32 tok_embeddings/norm.weight，Q8_0 output.weight（block_q8_0: f16 d + 32×int8）。
GGUF 数据段按 32 字节对齐（与 llama.cpp 加载器第 17 道检查一致）。
"""
import os
import struct
import math

DIM, VOCAB = 32, 16
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                   'build', 'tiny.gguf')
PROMPT_TOKEN = 3

GGUF_TYPE_F32 = 0
GGUF_TYPE_Q8_0 = 8
GGUF_VALUE_STRING = 8
GGUF_VALUE_UINT32 = 4


def s(x):
    b = x.encode('utf-8')
    return struct.pack('<Q', len(b)) + b


def u32(x):
    return struct.pack('<I', x)


def kv_str(k, v):
    return s(k) + u32(GGUF_VALUE_STRING) + s(v)


def kv_u32(k, v):
    return s(k) + u32(GGUF_VALUE_UINT32) + u32(v)


def q8_block(vals):
    """block_q8_0: <f16 d, int8 qs[32]>；量化步长 d = max|x|/127"""
    amax = max(abs(v) for v in vals) or 1e-6
    d = amax / 127.0
    qs = [max(-127, min(127, int(round(v / d)))) for v in vals]
    # 与 C 端一致：half 用最简 f16 编码（值较小，直接位拼装）
    def f16(x):
        # 只处理正常数，足够 tiny 模型使用
        sign = 0
        if x < 0:
            sign, x = 0x8000, -x
        e = 0
        while x >= 2 and e < 30:
            x /= 2
            e += 1
        while x < 1 and e > -14:
            x *= 2
            e -= 1
        mant = int(round((x - 1.0) * 1024)) & 0x3ff
        return sign | ((e + 15) << 10) | mant
    return struct.pack('<H', f16(d)) + struct.pack('<32b', *qs)


def main():
    # 确定性权重（纯整数/小数，host 与 AI OS 的浮点结果逐位可比）
    emb = [[math.sin((t + 1) * 0.3 + (i + 1) * 0.07) * 0.5
            for i in range(DIM)] for t in range(VOCAB)]
    norm = [0.8 + (i % 5) * 0.05 for i in range(DIM)]
    out = [[(math.cos((v + 1) * 0.21 + (i + 1) * 0.11) * 0.7
            + 0.6 * math.sin((v + 1) * 1.7 + (i + 1) * 0.05))
           for i in range(DIM)] for v in range(VOCAB)]
    out[11] = [v + 1.0 for v in out[11]]   # 让贪心结果落在非平凡 token 上

    tensors = []
    tensors.append(('tok_embeddings.weight', [VOCAB, DIM], GGUF_TYPE_F32,
                    b''.join(struct.pack('<f', x) for row in emb for x in row)))
    tensors.append(('norm.weight', [DIM], GGUF_TYPE_F32,
                    b''.join(struct.pack('<f', x) for x in norm)))
    q8 = b''.join(q8_block(row[i:i + 32]) for row in out
                  for i in range(0, DIM, 32))
    tensors.append(('output.weight', [VOCAB, DIM], GGUF_TYPE_Q8_0, q8))

    hdr = bytearray(struct.pack('<4sIQQ', b'GGUF', 3, len(tensors), 6))
    hdr += kv_str('general.architecture', 'ai-tiny')
    hdr += kv_str('general.name', 'AI OS tiny inference probe')
    hdr += kv_u32('ai.dim', DIM)
    hdr += kv_u32('ai.vocab', VOCAB)
    hdr += kv_u32('ai.prompt_token', PROMPT_TOKEN)
    hdr += kv_u32('ai.n_predict', 1)
    for name, dims, typ, data in tensors:
        hdr += s(name) + struct.pack('<I', len(dims))
        for d in dims:
            hdr += struct.pack('<Q', d)
        hdr += struct.pack('<I', typ) + struct.pack('<Q', 0)  # offset 稍后回填

    data_off = (len(hdr) + 31) & ~31
    pad = data_off - len(hdr)
    # 回填每个张量的 offset（相对数据段起点）
    off_field = []
    pos = 0
    for name, dims, typ, data in tensors:
        # 找到该张量的 offset 字段：名字+ndim+dims+type 之后
        key = s(name) + struct.pack('<I', len(dims)) + b''.join(struct.pack('<Q', d) for d in dims) + struct.pack('<I', typ)
        p = hdr.find(key)
        assert p >= 0
        off_field.append(p + len(key))
    body = bytearray()
    for (name, dims, typ, data), of in zip(tensors, off_field):
        struct.pack_into('<Q', hdr, of, len(body))  # 相对数据段起点，32 对齐
        body += data
        body += b'\0' * ((-len(body)) & 31)

    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, 'wb') as f:
        f.write(hdr + b'\0' * pad + body)

    # 期望 token：与 C 端完全相同的算子链
    x = emb[PROMPT_TOKEN][:]
    ss = sum(v * v for v in x) / DIM + 1e-5
    inv = 1.0 / math.sqrt(ss)
    x = [v * inv * norm[i] for i, v in enumerate(x)]
    # Q8_0 反量化后再算（用生成的 qs 与 d）
    logits = []
    for row in out:
        blk = q8_block(row)
        # 与 C 端相同的 half->float 解码
        h = struct.unpack_from('<H', blk, 0)[0]
        sign = -1.0 if h & 0x8000 else 1.0
        e = ((h >> 10) & 0x1f) - 15
        mant = 1.0 + (h & 0x3ff) / 1024.0
        d = sign * mant * (2.0 ** e)
        qs = struct.unpack_from('<32b', blk, 2)
        logits.append(sum(x[i] * d * qs[i] for i in range(DIM)))
    expected = max(range(VOCAB), key=lambda v: logits[v])
    with open(OUT + '.expected', 'w') as f:
        f.write(str(expected) + '\n')
    print('GGUF:', OUT, os.path.getsize(OUT), 'bytes; tensors:', len(tensors),
          '; data_off:', data_off, '; expected token:', expected)
    print('logits:', ' '.join('%.3f' % v for v in logits))


if __name__ == '__main__':
    main()
