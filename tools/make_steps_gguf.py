#!/usr/bin/env python3
"""P7：构造一个「可控自回归链」的真实 GGUF v3 Q6_K 模型。

与 P6 的 tiny_q6.gguf 不同，这里把 output.weight 设计成一个近似正交
embedding 的置换映射 W[f(t)] = A * u_t，于是 greedy 解码会沿预设链
    3 -> 9 -> 4 -> 12 -> 6 -> 14 -> 1(EOS)
推进，而不是一步就进不动点。用来验证「多步逐 token 解码循环 +
greedy 采样器 + EOS 停止 + 每步 logits 与独立参考一致」。

两阶段（Makefile 串起来）：
  --emit-w     写 build/steps_w.f32（VOCAB*DIM 个 f32 理想权重）
               tools/make_steps_blobs.c 用上游 quantize_row_q6_K_ref 量化
  --emit-gguf  读 build/steps_blobs.bin，**独立 Python 反量化 Q6_K** 算
               每一步的参考 logits 与 token 序列，写 user/step_ref.h
               并组装 build/tiny_q6_steps.gguf

反量化实现直接复用 make_tiny_gguf_q6k.py（不调用任何 ggml/vec_dot 代码）。
"""
import math
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_tiny_gguf_q6k as q6  # noqa: E402  (dequant_q6k / s / u32)

BUILD = os.path.join(ROOT, 'build')
W_F32 = os.path.join(BUILD, 'steps_w.f32')
BLOBS = os.path.join(BUILD, 'steps_blobs.bin')
OUT = os.path.join(BUILD, 'tiny_q6_steps.gguf')
REF = os.path.join(ROOT, 'user', 'step_ref.h')

DIM, VOCAB = q6.DIM, q6.VOCAB
BLK_Q6_K = q6.BLK_Q6_K
GGUF_F32, GGUF_Q6_K = 0, 14
V_STR, V_U32 = 8, 4
ALIGN = 32
PROMPT = 3
EOS = 1
MAX_STEPS = 6
A = 3.0

# 预设自回归链；其余 token 补成恒等，f 是置换 -> W 每行唯一
CHAIN = [3, 9, 4, 12, 6, 14, 1]


def build_f():
    f = list(range(VOCAB))
    for a, b in zip(CHAIN, CHAIN[1:]):
        f[a] = b
    used = set(f)
    free = [x for x in range(VOCAB) if x not in used]
    f[CHAIN[-1]] = free[0]
    assert len(set(f)) == VOCAB
    return f


def emb_row(r):
    """近似正交：不同 token 的归一化向量互相关 ~0.22（自相关 256）。"""
    return [0.8 * math.sin((j + 1) * (r + 1) * 0.071)
            + 0.2 * math.cos((j + 1) * (r + 7) * 0.037)
            for j in range(DIM)]


def norm_row():
    return [0.75 + 0.25 * math.sin(j * 0.11) for j in range(DIM)]


def u_row(emb, nrm, t):
    """RMSNorm(emb[t] * nrm)，与 C 侧 step_infer 的 x 严格同一公式：
    ss 取 **未乘 nrm** 的 emb 平方均值，inv=1/sqrt(ss+1e-5)，再乘 nrm。"""
    raw = [emb[t * DIM + j] for j in range(DIM)]
    ss = sum(v * v for v in raw) / DIM
    inv = 1.0 / math.sqrt(ss + 1e-5)
    return [raw[j] * nrm[j] * inv for j in range(DIM)]


def emit_w():
    emb = [v for r in range(VOCAB) for v in emb_row(r)]
    nrm = norm_row()
    f = build_f()
    W = [[0.0] * DIM for _ in range(VOCAB)]
    for t in range(VOCAB):
        W[f[t]] = [A * v for v in u_row(emb, nrm, t)]
    flat = [v for row in W for v in row]
    with open(W_F32, 'wb') as fp:
        fp.write(struct.pack('<%df' % len(flat), *flat))
    print('steps_w.f32: %d rows x %d dim' % (VOCAB, DIM))


def emit_gguf():
    blobs = open(BLOBS, 'rb').read()
    assert len(blobs) == VOCAB * BLK_Q6_K, len(blobs)
    emb = [v for r in range(VOCAB) for v in emb_row(r)]
    nrm = norm_row()
    W = [q6.dequant_q6k(blobs[r * BLK_Q6_K:(r + 1) * BLK_Q6_K])
         for r in range(VOCAB)]

    # 独立 double 参考：不调用任何 ggml/vec_dot 代码
    tok, seq, all_logits = PROMPT, [], []
    for _ in range(MAX_STEPS):
        x = u_row(emb, nrm, tok)
        logits = [sum(a * b for a, b in zip(W[r], x)) for r in range(VOCAB)]
        nxt = max(range(VOCAB), key=lambda i: logits[i])
        all_logits.append(logits)
        seq.append(nxt)
        tok = nxt
        if nxt == EOS:
            break
    assert seq[0] != PROMPT and len(seq) >= 4, seq
    for k, l in enumerate(all_logits):
        srt = sorted(range(VOCAB), key=lambda i: -l[i])
        assert srt[0] == seq[k], (k, srt[0], seq[k])
        print('  ref step %d: in=%d -> %d gap=%.2f'
              % (k, PROMPT if k == 0 else seq[k - 1], seq[k], l[srt[0]] - l[srt[1]]))

    tensors = [
        ('tok_embeddings.weight', GGUF_F32, [DIM, VOCAB],
         struct.pack('<%df' % (DIM * VOCAB), *emb)),
        ('norm.weight', GGUF_F32, [DIM], struct.pack('<%df' % DIM, *nrm)),
        ('output.weight', GGUF_Q6_K, [DIM, VOCAB], blobs),
    ]
    kv = [q6.s('general.architecture') + q6.u32(V_STR) + q6.s('ai-tiny-q6k-steps'),
          q6.s('ai.dim') + q6.u32(V_U32) + q6.u32(DIM),
          q6.s('ai.vocab') + q6.u32(V_U32) + q6.u32(VOCAB),
          q6.s('ai.prompt_token') + q6.u32(V_U32) + q6.u32(PROMPT),
          q6.s('ai.eos_token') + q6.u32(V_U32) + q6.u32(EOS),
          q6.s('ai.max_steps') + q6.u32(V_U32) + q6.u32(MAX_STEPS),
          q6.s('ai.weight_type') + q6.u32(V_STR) + q6.s('Q6_K')]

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
        out += q6.s(name) + q6.u32(len(dims))
        for d in dims:
            out += struct.pack('<Q', d)
        out += q6.u32(typ) + struct.pack('<Q', off)
    while len(out) % ALIGN:
        out.append(0)
    out += data
    open(OUT, 'wb').write(out)

    with open(REF, 'w', encoding='utf-8') as fp:
        fp.write('/* 由 tools/make_steps_gguf.py 生成；独立 Python double 参考，勿手改 */\n')
        fp.write('#ifndef AI_STEP_REF_H\n#define AI_STEP_REF_H\n')
        fp.write('#define AI_STEP_REF_DIM %d\n#define AI_STEP_REF_VOCAB %d\n' % (DIM, VOCAB))
        fp.write('#define AI_STEP_REF_PROMPT %d\n#define AI_STEP_REF_EOS %d\n' % (PROMPT, EOS))
        fp.write('#define AI_STEP_REF_MAX_STEPS %d\n' % MAX_STEPS)
        fp.write('#define AI_STEP_REF_SEQ_LEN %d\n' % len(seq))
        fp.write('static const int ai_step_ref_seq[%d] = { %s };\n'
                 % (len(seq), ', '.join(str(v) for v in seq)))
        fp.write('static const double ai_step_ref_logits[%d][%d] = {\n' % (len(seq), VOCAB))
        for l in all_logits:
            fp.write('  { %s },\n' % ', '.join('%.9f' % v for v in l))
        fp.write('};\n#endif\n')
    print('tiny_q6_steps.gguf: %d bytes, tokens=%s' % (len(out), seq))


if __name__ == '__main__':
    os.makedirs(BUILD, exist_ok=True)
    if len(sys.argv) > 1 and sys.argv[1] == '--emit-w':
        emit_w()
    elif len(sys.argv) > 1 and sys.argv[1] == '--emit-gguf':
        emit_gguf()
    else:
        print('usage: make_steps_gguf.py --emit-w | --emit-gguf', file=sys.stderr)
        sys.exit(2)
