#!/usr/bin/env python3
"""组装真实 GGUF v3 的 Q6_K 量化模型，并用独立 Python 参考算出期望 token。

    tok_embeddings[token] -> RMSNorm(norm.weight)
        -> output.weight(Q6_K) · quantize_q8_K(x)  [AI OS 侧上游 vec_dot]
        -> argmax

权重块由 tools/make_quant_blobs.c 调上游 quantize_row_q6_K_ref 生成；
本脚本只负责 GGUF 容器，并在**不调用任何 ggml/vec_dot 代码**的前提下，
用 Python 独立反量化 Q6_K 块 + double 累加算出参考 logits 与 token，
写入 user/quant_ref.h 供宿主回归与实机比对。
"""
import os
import struct
import math

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BLOBS = os.path.join(ROOT, 'build', 'q6_blobs.bin')
OUT = os.path.join(ROOT, 'build', 'tiny_q6.gguf')
REF = os.path.join(ROOT, 'user', 'quant_ref.h')

DIM, VOCAB = 256, 16
PROMPT = 3
QK_K = 256
BLK_Q6_K = 2 + 16 + 128 + 64      # d(fp16) + scales[16] + ql[128] + qh[64] = 210
GGUF_F32, GGUF_Q6_K = 0, 14
V_STR, V_U32 = 8, 4
ALIGN = 32


def s(x):
    b = x.encode('utf-8')
    return struct.pack('<Q', len(b)) + b


def u32(x):
    return struct.pack('<I', x)


def f16_to_f32(h):
    return struct.unpack('<e', struct.pack('<H', h))[0]


def dequant_q6k(b, k=QK_K):
    """独立反量化 block_q6_K（按上游公开的块布局逐位展开，double 累加用）。"""
    # 上游 block_q6_K: ql[128] @0, qh[64] @128, scales[16] @192, d(fp16) @208
    d = f16_to_f32(struct.unpack_from('<H', b, 208)[0])
    ql = b[0:128]
    qh = b[128:192]
    sc = struct.unpack_from('<16b', b, 192)
    out = [0.0] * k
    for n in range(0, k, 128):
        for l in range(32):
            is_ = l // 16
            q1 = ((ql[l] & 0xF) | (((qh[l] >> 0) & 3) << 4)) - 32
            q2 = ((ql[l + 32] & 0xF) | (((qh[l] >> 2) & 3) << 4)) - 32
            q3 = ((ql[l] >> 4) | (((qh[l] >> 4) & 3) << 4)) - 32
            q4 = ((ql[l + 32] >> 4) | (((qh[l] >> 6) & 3) << 4)) - 32
            out[n + l + 0] = d * sc[is_ + 0] * q1
            out[n + l + 32] = d * sc[is_ + 2] * q2
            out[n + l + 64] = d * sc[is_ + 4] * q3
            out[n + l + 96] = d * sc[is_ + 6] * q4
        ql = ql[64:]
        qh = qh[32:]
        sc = sc[8:]
    return out


def emb_row(r):
    return [((j * 37 + j * j * 13 + r * 101) % 401 - 200) / 100.0
            for j in range(DIM)]


def norm_row():
    return [0.75 + 0.25 * math.sin(j * 0.11) for j in range(DIM)]


def reference(tok, nrm, blobs):
    x = [float(tok[PROMPT * DIM + j]) for j in range(DIM)]
    ss = sum(v * v for v in x) / DIM
    inv = 1.0 / math.sqrt(ss + 1e-5)
    x = [x[j] * nrm[j] * inv for j in range(DIM)]
    logits = []
    for r in range(VOCAB):
        w = dequant_q6k(blobs[r * BLK_Q6_K:(r + 1) * BLK_Q6_K])
        logits.append(sum(a * b for a, b in zip(w, x)))
    return logits, max(range(VOCAB), key=lambda i: logits[i])


def main():
    blobs = open(BLOBS, 'rb').read()
    assert len(blobs) == VOCAB * BLK_Q6_K, len(blobs)
    tok = [v for r in range(VOCAB) for v in emb_row(r)]
    nrm = norm_row()
    logits, token = reference(tok, nrm, blobs)

    tensors = [
        ('tok_embeddings.weight', GGUF_F32, [DIM, VOCAB],
         struct.pack('<%df' % (DIM * VOCAB), *tok)),
        ('norm.weight', GGUF_F32, [DIM],
         struct.pack('<%df' % DIM, *nrm)),
        ('output.weight', GGUF_Q6_K, [DIM, VOCAB], blobs),
    ]
    kv = [s('general.architecture') + u32(V_STR) + s('ai-tiny-q6k'),
          s('ai.dim') + u32(V_U32) + u32(DIM),
          s('ai.vocab') + u32(V_U32) + u32(VOCAB),
          s('ai.prompt_token') + u32(V_U32) + u32(PROMPT),
          s('ai.weight_type') + u32(V_STR) + s('Q6_K')]

    data = bytearray()
    infos = []
    for name, typ, dims, blob in tensors:
        while len(data) % ALIGN:
            data.append(0)
        off = len(data)
        data += blob
        infos.append((name, typ, dims, off))

    out = bytearray()
    out += struct.pack('<4sIQQ', b'GGUF', 3, len(tensors), len(kv))
    for k in kv:
        out += k
    for name, typ, dims, off in infos:
        out += s(name) + u32(len(dims))
        for d in dims:
            out += struct.pack('<Q', d)
        out += u32(typ) + struct.pack('<Q', off)
    while len(out) % ALIGN:
        out.append(0)
    out += data
    open(OUT, 'wb').write(out)

    with open(REF, 'w', encoding='utf-8') as f:
        f.write('/* 由 tools/make_tiny_gguf_q6k.py 生成；独立 Python double 参考，勿手改 */\n')
        f.write('#ifndef AI_QUANT_REF_H\n#define AI_QUANT_REF_H\n')
        f.write('#define AI_QUANT_REF_TOKEN %d\n' % token)
        f.write('#define AI_QUANT_REF_DIM %d\n#define AI_QUANT_REF_VOCAB %d\n' % (DIM, VOCAB))
        f.write('static const double ai_quant_ref_logits[%d] = {\n' % VOCAB)
        for i, v in enumerate(logits):
            f.write('    %.9f%s\n' % (v, ',' if i + 1 < VOCAB else ''))
        f.write('};\n#endif\n')
    print('tiny_q6.gguf: %d bytes, %d tensors, %d kv, data_off aligned=%d'
          % (len(out), len(tensors), len(kv), ALIGN))
    print('reference logits (double): ' + ' '.join('%+.4f' % v for v in logits))
    print('reference token: %d' % token)


if __name__ == '__main__':
    main()
