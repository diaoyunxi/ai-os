#!/usr/bin/env python3
"""P8：构造带 attention + KV cache 的单层 Transformer 真实 GGUF v3 模型。

结构（全部 F32 权重，避免量化噪声干扰 attention 数值一致性）：
    x   = RMSNorm(emb[tok], attn_norm)
    q/k/v = Wq/Wk/Wv · x            (GEMV, dim x dim)
    KV cache append(k, v)
    per head: softmax(q·k_cache / sqrt(head_dim)) · v_cache
    a   = Wo · concat(heads)
    h   = x + a                     (残差)
    hn  = RMSNorm(h, out_norm)
    logits = Wout · hn

参考 logits / token 序列用独立 Python double 重算（等价于把 KV cache
展开成全量历史重算），写入 user/tf_ref.h；不调用任何 C/ggml 代码。
同时生成 tokenizer.ggml.tokens 的 STRING ARRAY KV，以及确定性
temperature + top-p 采样器的期望结果，供 C 侧自测比对。
"""
import math
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, 'build')
OUT = os.path.join(BUILD, 'tiny_tf.gguf')
REF = os.path.join(ROOT, 'user', 'tf_ref.h')

DIM, NH, VOCAB = 64, 4, 16
HD = DIM // NH
MAX_STEPS, PROMPT, EOS = 6, 3, 1
EPS = 1e-5
GGUF_F32 = 0
V_STR, V_U32, V_ARRAY = 8, 4, 9
ALIGN = 32

TOKENS = ['<pad>', '</s>', '<s>', 'a', 'b', ' ', 'ai', 'os',
          'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j']


def s(x):
    b = x.encode('utf-8')
    return struct.pack('<Q', len(b)) + b


def u32(x):
    return struct.pack('<I', x)


def lcg(seed):
    st = seed & 0xffffffff
    while True:
        st = (st * 1664525 + 1013904223) & 0xffffffff
        yield (st >> 8) / 16777216.0


def gen_vec(n, seed, scale=1.0):
    g = lcg(seed)
    return [scale * (next(g) * 2.0 - 1.0) for _ in range(n)]


def gen_mat(n, seed, scale=1.0):
    return [gen_vec(n, seed + i * 7919, scale) for i in range(n)]


def rms(raw, nrm):
    ss = sum(v * v for v in raw) / len(raw)
    inv = 1.0 / math.sqrt(ss + EPS)
    return [raw[j] * nrm[j] * inv for j in range(len(raw))]


def gemv(mat, x):
    n = len(x)
    return [sum(mat[i][j] * x[j] for j in range(n)) for i in range(len(mat))]


def softmax(v):
    m = max(v)
    e = [math.exp(a - m) for a in v]
    z = sum(e)
    return [a / z for a in e]


class Model:
    def __init__(self):
        self.emb = [gen_vec(DIM, 1000 + r * 131, 0.9) for r in range(VOCAB)]
        self.an = [0.75 + 0.25 * math.sin(j * 0.11) for j in range(DIM)]
        self.wq = gen_mat(DIM, 3000, 0.12)
        self.wk = gen_mat(DIM, 5000, 0.12)
        self.wv = gen_mat(DIM, 7000, 0.12)
        self.wo = gen_mat(DIM, 9000, 0.12)
        self.on = [0.8 + 0.2 * math.cos(j * 0.07) for j in range(DIM)]
        # 输出投影用近似正交 embedding 的置换映射，保证 greedy 有区分度
        f = list(range(VOCAB))
        chain = [3, 9, 4, 12, 6, 14, 1]
        for a, b in zip(chain, chain[1:]):
            f[a] = b
        free = [x for x in range(VOCAB) if x not in set(f)]
        f[chain[-1]] = free[0]
        self.wout = [[0.0] * DIM for _ in range(VOCAB)]
        for t in range(VOCAB):
            u = rms(self.emb[t], self.an)
            self.wout[f[t]] = [3.0 * v for v in u]
        self.kc, self.vc = [], []

    def step(self, tok):
        x = rms(self.emb[tok], self.an)
        q, k, v = gemv(self.wq, x), gemv(self.wk, x), gemv(self.wv, x)
        self.kc.append(k)
        self.vc.append(v)
        o = [0.0] * DIM
        for h in range(NH):
            lo = h * HD
            sc = [sum(q[lo + j] * kk[lo + j] for j in range(HD)) / math.sqrt(HD)
                  for kk in self.kc]
            p = softmax(sc)
            for j in range(HD):
                o[lo + j] = sum(p[t] * self.vc[t][lo + j]
                                for t in range(len(p)))
        h = [x[j] + gemv(self.wo, o)[j] for j in range(DIM)]
        hn = rms(h, self.on)
        return gemv(self.wout, hn)


def sampler_ref(logits, temp, top_p, seed):
    """确定性 temperature + top-p 采样（C 侧 ai_sampler_top_p 同算法）。"""
    z = [a / temp for a in logits]
    p = softmax(z)
    order = sorted(range(len(p)), key=lambda i: (-p[i], i))
    cum, keep = 0.0, []
    for i in order:
        cum += p[i]
        keep.append(i)
        if cum >= top_p:
            break
    tot = sum(p[i] for i in keep)
    r = next(lcg(seed)) * tot
    acc = 0.0
    for i in keep:
        acc += p[i]
        if r < acc:
            return i
    return keep[-1]


def tokenizer_encode(text):
    """最长匹配贪心（BPE-lite），C 侧 ai_tokenizer_encode 同算法。"""
    out, i = [], 0
    while i < len(text):
        best, bl = -1, 0
        for t, w in enumerate(TOKENS):
            if w and text.startswith(w, i) and len(w) > bl:
                best, bl = t, len(w)
        if best < 0:
            return None
        out.append(best)
        i += bl
    return out


def main():
    os.makedirs(BUILD, exist_ok=True)
    m = Model()
    tok, seq, all_logits = PROMPT, [], []
    for _ in range(MAX_STEPS):
        lg = m.step(tok)
        nxt = max(range(VOCAB), key=lambda i: lg[i])
        all_logits.append(lg)
        seq.append(nxt)
        tok = nxt
        if nxt == EOS:
            break
    assert len(seq) >= 4 and seq[0] != PROMPT, seq
    for k, l in enumerate(all_logits):
        srt = sorted(range(VOCAB), key=lambda i: -l[i])
        assert srt[0] == seq[k]
        print('  ref step %d: in=%d -> %d gap=%.3f'
              % (k, PROMPT if k == 0 else seq[k - 1], seq[k],
                 l[srt[0]] - l[srt[1]]))

    tensors = [
        ('tok_embeddings.weight', [DIM, VOCAB],
         [v for row in m.emb for v in row]),
        ('attn_norm.weight', [DIM], m.an),
        ('attn_q.weight', [DIM, DIM], [v for row in m.wq for v in row]),
        ('attn_k.weight', [DIM, DIM], [v for row in m.wk for v in row]),
        ('attn_v.weight', [DIM, DIM], [v for row in m.wv for v in row]),
        ('attn_o.weight', [DIM, DIM], [v for row in m.wo for v in row]),
        ('out_norm.weight', [DIM], m.on),
        ('output.weight', [DIM, VOCAB], [v for row in m.wout for v in row]),
    ]
    blobs = [(n, d, struct.pack('<%df' % len(f), *f)) for n, d, f in tensors]

    kv = [s('general.architecture') + u32(V_STR) + s('ai-tiny-transformer'),
          s('ai.dim') + u32(V_U32) + u32(DIM),
          s('ai.n_head') + u32(V_U32) + u32(NH),
          s('ai.vocab') + u32(V_U32) + u32(VOCAB),
          s('ai.prompt_token') + u32(V_U32) + u32(PROMPT),
          s('ai.eos_token') + u32(V_U32) + u32(EOS),
          s('ai.max_steps') + u32(V_U32) + u32(MAX_STEPS),
          # tokenizer.ggml.tokens: GGUF ARRAY of STRING
          s('tokenizer.ggml.tokens') + u32(V_ARRAY) + u32(V_STR)
          + struct.pack('<Q', len(TOKENS)) + b''.join(s(t) for t in TOKENS)]

    data, infos = bytearray(), []
    for name, dims, blob in blobs:
        while len(data) % ALIGN:
            data.append(0)
        off = len(data)
        data += blob
        infos.append((name, dims, off))
    out = bytearray()
    out += struct.pack('<4sIQQ', b'GGUF', 3, len(tensors), len(kv))
    for k in kv:
        out += k
    for name, dims, off in infos:
        out += s(name) + u32(len(dims))
        for d in dims:
            out += struct.pack('<Q', d)
        out += u32(GGUF_F32) + struct.pack('<Q', off)
    while len(out) % ALIGN:
        out.append(0)
    out += data
    open(OUT, 'wb').write(out)

    # 采样器 / tokenizer 自测期望
    slog = [math.sin(i * 0.7) * 3.0 + i * 0.1 for i in range(VOCAB)]
    samp = [(0.8, 0.9, 12345), (1.0, 0.7, 999), (0.5, 1.0, 4242)]
    sres = [(t, p, sd, sampler_ref(slog, t, p, sd)) for t, p, sd in samp]
    enc = tokenizer_encode('ai os')
    assert enc is not None
    print('  sampler refs: %s | tokenizer "ai os" -> %s' % (sres, enc))

    with open(REF, 'w', encoding='utf-8') as fp:
        fp.write('/* 由 tools/make_tf_gguf.py 生成；独立 Python double 参考，勿手改 */\n')
        fp.write('#ifndef AI_TF_REF_H\n#define AI_TF_REF_H\n')
        for k, v in [('DIM', DIM), ('NHEAD', NH), ('HEADDIM', HD),
                     ('VOCAB', VOCAB), ('PROMPT', PROMPT), ('EOS', EOS),
                     ('MAX_STEPS', MAX_STEPS), ('SEQ_LEN', len(seq)),
                     ('NTOKENS', len(TOKENS)), ('ENC_LEN', len(enc))]:
            fp.write('#define AI_TF_REF_%s %d\n' % (k, v))
        fp.write('static const int ai_tf_ref_seq[%d] = { %s };\n'
                 % (len(seq), ', '.join(str(v) for v in seq)))
        fp.write('static const int ai_tf_ref_enc[%d] = { %s };\n'
                 % (len(enc), ', '.join(str(v) for v in enc)))
        fp.write('static const double ai_tf_ref_logits[%d][%d] = {\n'
                 % (len(seq), VOCAB))
        for l in all_logits:
            fp.write('  { %s },\n' % ', '.join('%.9f' % v for v in l))
        fp.write('};\n')
        fp.write('static const double ai_tf_sampler_logits[%d] = { %s };\n'
                 % (VOCAB, ', '.join('%.9f' % v for v in slog)))
        fp.write('static const int ai_tf_sampler_ref[3][3] = {\n')
        for t, p, sd, r in sres:
            fp.write('  { %d, %d, %d },\n' % (int(t * 100), int(p * 100), r))
        fp.write('};\n')
        fp.write('static const int ai_tf_sampler_seed[3] = { %s };\n'
                 % ', '.join(str(sd) for _, _, sd, _ in sres))
        fp.write('#endif\n')
    print('tiny_tf.gguf: %d bytes, tokens=%s' % (len(out), seq))


if __name__ == '__main__':
    main()
