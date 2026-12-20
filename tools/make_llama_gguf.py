#!/usr/bin/env python3
"""P9：2 层 Llama 风格 Transformer 的真实 GGUF v3 模型 + 独立参考。

每层 block（全部 F32 权重）：
    x  = RMSNorm(x, attn_norm)
    q/k/v = Wq/Wk/Wv · x
    RoPE(q, k, pos)                     <-- 旋转位置编码
    KV cache append(k, v)
    per head: softmax(q·k_cache/√hd)·v_cache
    h  = x + Wo·concat(heads)            (残差 1)
    hn = RMSNorm(h, ffn_norm)
    f  = Wdown( SiLU(Wgate·hn) * (Wup·hn) )   <-- SwiGLU FFN
    x  = h + f                          (残差 2)
最后 RMSNorm(x, out_norm) -> Wout -> logits -> greedy / EOS

参考 logits 与 token 序列由本脚本独立 Python double 逐层重算，
写入 user/llama_ref.h；不调用任何 C/ggml 代码。
"""
import math
import os
import struct

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, 'build')
OUT = os.path.join(BUILD, 'tiny_llama.gguf')
REF = os.path.join(ROOT, 'user', 'llama_ref.h')

DIM, NH, NLAYER, NFF, VOCAB = 64, 4, 2, 96, 16
HD = DIM // NH
MAX_STEPS, PROMPT, EOS = 6, 3, 1
EPS = 1e-5
ROPE_THETA = 10000.0
GGUF_F32 = 0
V_STR, V_U32, V_ARRAY, V_F32 = 8, 4, 9, 6  # GGUF_TYPE_FLOAT32 = 6（10 是 UINT64）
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


def gen_mat(rows, n, seed, scale=1.0):
    return [gen_vec(n, seed + i * 7919, scale) for i in range(rows)]


def rms(x, nrm):
    ss = sum(v * v for v in x) / len(x)
    inv = 1.0 / math.sqrt(ss + EPS)
    return [x[j] * nrm[j] * inv for j in range(len(x))]


def gemv(mat, x):
    n = len(x)
    return [sum(mat[i][j] * x[j] for j in range(n)) for i in range(len(mat))]


def softmax(v):
    m = max(v)
    e = [math.exp(a - m) for a in v]
    z = sum(e)
    return [a / z for a in e]


def silu(z):
    return z / (1.0 + math.exp(-z))


def rope(vec, pos):
    """标准 RoPE：每个 head 内相邻两维一组按 pos*theta_i 旋转。"""
    out = list(vec)
    for h in range(NH):
        for i in range(HD // 2):
            theta = 1.0 / (ROPE_THETA ** (2.0 * i / HD))
            ang = pos * theta
            c, sn = math.cos(ang), math.sin(ang)
            a, b = out[h * HD + 2 * i], out[h * HD + 2 * i + 1]
            out[h * HD + 2 * i] = a * c - b * sn
            out[h * HD + 2 * i + 1] = a * sn + b * c
    return out


class Block:
    def __init__(self, seed):
        self.an = [0.75 + 0.25 * math.sin(j * 0.11) for j in range(DIM)]
        self.wq = gen_mat(DIM, DIM, seed + 100, 0.10)
        self.wk = gen_mat(DIM, DIM, seed + 200, 0.10)
        self.wv = gen_mat(DIM, DIM, seed + 300, 0.10)
        self.wo = gen_mat(DIM, DIM, seed + 400, 0.10)
        self.fn = [0.8 + 0.2 * math.cos(j * 0.07) for j in range(DIM)]
        self.wg = gen_mat(NFF, DIM, seed + 500, 0.08)
        self.wu = gen_mat(NFF, DIM, seed + 600, 0.08)
        self.wd = gen_mat(DIM, NFF, seed + 700, 0.08)
        self.kc, self.vc = [], []

    def step(self, x, pos):
        xn = rms(x, self.an)
        q, k, v = gemv(self.wq, xn), gemv(self.wk, xn), gemv(self.wv, xn)
        q, k = rope(q, pos), rope(k, pos)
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
        h = [xn[j] + gemv(self.wo, o)[j] for j in range(DIM)]
        hn = rms(h, self.fn)
        g, u = gemv(self.wg, hn), gemv(self.wu, hn)
        act = [silu(g[j]) * u[j] for j in range(NFF)]
        f = gemv(self.wd, act)
        return [h[j] + f[j] for j in range(DIM)]


class Model:
    def __init__(self):
        self.emb = [gen_vec(DIM, 1000 + r * 131, 0.9) for r in range(VOCAB)]
        self.blocks = [Block(3000 + l * 10000) for l in range(NLAYER)]
        self.on = [0.85 + 0.15 * math.sin(j * 0.05 + 0.3) for j in range(DIM)]
        # 置换映射让 greedy 沿预设链推进
        f = list(range(VOCAB))
        chain = [3, 7, 11, 2, 8, 1]
        for a, b in zip(chain, chain[1:]):
            f[a] = b
        free = [x for x in range(VOCAB) if x not in set(f)]
        f[chain[-1]] = free[0]
        self.wout = [[0.0] * DIM for _ in range(VOCAB)]
        for t in range(VOCAB):
            u = rms(self.emb[t], self.on)
            self.wout[f[t]] = [3.0 * v for v in u]

    def step(self, tok, pos):
        x = list(self.emb[tok])
        for b in self.blocks:
            x = b.step(x, pos)
        return gemv(self.wout, rms(x, self.on))


def main():
    os.makedirs(BUILD, exist_ok=True)
    m = Model()
    tok, seq, all_logits = PROMPT, [], []
    for step in range(MAX_STEPS):
        lg = m.step(tok, step)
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

    tensors = [('tok_embeddings.weight', [DIM, VOCAB],
                [v for row in m.emb for v in row])]
    for l, b in enumerate(m.blocks):
        p = 'blk.%d.' % l
        tensors += [
            (p + 'attn_norm.weight', [DIM], b.an),
            (p + 'attn_q.weight', [DIM, DIM], [v for r in b.wq for v in r]),
            (p + 'attn_k.weight', [DIM, DIM], [v for r in b.wk for v in r]),
            (p + 'attn_v.weight', [DIM, DIM], [v for r in b.wv for v in r]),
            (p + 'attn_o.weight', [DIM, DIM], [v for r in b.wo for v in r]),
            (p + 'ffn_norm.weight', [DIM], b.fn),
            (p + 'ffn_gate.weight', [DIM, NFF], [v for r in b.wg for v in r]),
            (p + 'ffn_up.weight', [DIM, NFF], [v for r in b.wu for v in r]),
            (p + 'ffn_down.weight', [NFF, DIM], [v for r in b.wd for v in r]),
        ]
    tensors += [('out_norm.weight', [DIM], m.on),
                ('output.weight', [DIM, VOCAB],
                 [v for r in m.wout for v in r])]

    kv = [s('general.architecture') + u32(V_STR) + s('ai-tiny-llama'),
          s('ai.dim') + u32(V_U32) + u32(DIM),
          s('ai.n_head') + u32(V_U32) + u32(NH),
          s('ai.n_layer') + u32(V_U32) + u32(NLAYER),
          s('ai.n_ff') + u32(V_U32) + u32(NFF),
          s('ai.vocab') + u32(V_U32) + u32(VOCAB),
          s('ai.prompt_token') + u32(V_U32) + u32(PROMPT),
          s('ai.eos_token') + u32(V_U32) + u32(EOS),
          s('ai.max_steps') + u32(V_U32) + u32(MAX_STEPS),
          s('ai.rope_theta') + u32(V_F32) + struct.pack('<f', ROPE_THETA),
          s('tokenizer.ggml.tokens') + u32(V_ARRAY) + u32(V_STR)
          + struct.pack('<Q', len(TOKENS)) + b''.join(s(t) for t in TOKENS)]

    data, infos = bytearray(), []
    for name, dims, flat in tensors:
        while len(data) % ALIGN:
            data.append(0)
        off = len(data)
        blob = struct.pack('<%df' % len(flat), *flat)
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

    with open(REF, 'w', encoding='utf-8') as fp:
        fp.write('/* 由 tools/make_llama_gguf.py 生成；独立 Python double 参考，勿手改 */\n')
        fp.write('#ifndef AI_LLAMA_REF_H\n#define AI_LLAMA_REF_H\n')
        for k, v in [('DIM', DIM), ('NHEAD', NH), ('HEADDIM', HD),
                     ('NLAYER', NLAYER), ('NFF', NFF), ('VOCAB', VOCAB),
                     ('PROMPT', PROMPT), ('EOS', EOS),
                     ('MAX_STEPS', MAX_STEPS), ('SEQ_LEN', len(seq))]:
            fp.write('#define AI_LLAMA_REF_%s %d\n' % (k, v))
        fp.write('#define AI_LLAMA_REF_ROPE_THETA %.1f\n' % ROPE_THETA)
        fp.write('static const int ai_llama_ref_seq[%d] = { %s };\n'
                 % (len(seq), ', '.join(str(v) for v in seq)))
        fp.write('static const double ai_llama_ref_logits[%d][%d] = {\n'
                 % (len(seq), VOCAB))
        for l in all_logits:
            fp.write('  { %s },\n' % ', '.join('%.9f' % v for v in l))
        fp.write('};\n#endif\n')
    print('tiny_llama.gguf: %d bytes, %d tensors, tokens=%s'
          % (len(out), len(tensors), seq))


if __name__ == '__main__':
    main()
