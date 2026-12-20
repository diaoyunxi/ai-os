#!/usr/bin/env python3
"""P11：生成两份不同规格的真实 Llama 风格 GGUF + 独立 Python double 参考。

规格 A: dim=64 heads=4 layers=2 ff=96 vocab=16
规格 B: dim=48 heads=3 layers=3 ff=64 vocab=20 rope_theta=500

两份模型结构完全相同（RoPE + 多层 causal KV cache + SwiGLU FFN + 双残差），
但所有维度/层数/位置编码基数都由 GGUF KV 元数据决定。参考 logits 与 token
序列由本脚本独立 double 逐层重算写入 user/llama_specs_ref.h，不调用 C 代码。

GGUF KV 里刻意放齐 13 种 value type（含 ARRAY of STRING / ARRAY of U32、
BOOL/I8/U8/I16/U16/I32/U64/I64/F64），用来验证通用加载器的 skip_value
不会在任何已知类型上错位。
"""
import math
import os
import struct

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, 'build')
REF = os.path.join(ROOT, 'user', 'llama_specs_ref.h')

ALIGN = 32
GGUF_F32 = 0
V_U8, V_I8, V_U16, V_I16, V_U32, V_I32, V_F32, V_BOOL = range(8)
V_STR, V_ARRAY, V_U64, V_I64, V_F64 = 8, 9, 10, 11, 12


def s(x):
    b = x.encode('utf-8')
    return struct.pack('<Q', len(b)) + b


def u32(x): return struct.pack('<I', x)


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
    inv = 1.0 / math.sqrt(ss + 1e-5)
    return [x[j] * nrm[j] * inv for j in range(len(x))]


def gemv(mat, x):
    n = len(x)
    return [sum(mat[i][j] * x[j] for j in range(n)) for i in range(len(mat))]


def softmax(v):
    m = max(v)
    e = [math.exp(a - m) for a in v]
    z = sum(e)
    return [a / z for a in e]


def silu(z): return z / (1.0 + math.exp(-z))


class Spec:
    def __init__(self, name, dim, nh, nl, ff, vocab, prompt, eos, max_steps,
                 theta, seed):
        self.name, self.dim, self.nh, self.nl, self.ff = name, dim, nh, nl, ff
        self.vocab, self.prompt, self.eos = vocab, prompt, eos
        self.max_steps, self.theta, self.seed = max_steps, theta, seed
        self.hd = dim // nh
        self.tokens = ['<pad>', '</s>', '<s>', 'a', 'b', ' ', 'ai', 'os',
                       'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j',
                       'k', 'l', 'm', 'n'][:vocab]

    def rope(self, vec, pos):
        out = list(vec)
        for h in range(self.nh):
            for i in range(self.hd // 2):
                theta = 1.0 / (self.theta ** (2.0 * i / self.hd))
                ang = pos * theta
                c, sn = math.cos(ang), math.sin(ang)
                a, b = out[h * self.hd + 2 * i], out[h * self.hd + 2 * i + 1]
                out[h * self.hd + 2 * i] = a * c - b * sn
                out[h * self.hd + 2 * i + 1] = a * sn + b * c
        return out


class Block:
    def __init__(self, sp, seed):
        D, F = sp.dim, sp.ff
        self.an = [0.75 + 0.25 * math.sin(j * 0.11) for j in range(D)]
        self.wq = gen_mat(D, D, seed + 100, 0.10)
        self.wk = gen_mat(D, D, seed + 200, 0.10)
        self.wv = gen_mat(D, D, seed + 300, 0.10)
        self.wo = gen_mat(D, D, seed + 400, 0.10)
        self.fn = [0.8 + 0.2 * math.cos(j * 0.07) for j in range(D)]
        self.wg = gen_mat(F, D, seed + 500, 0.08)
        self.wu = gen_mat(F, D, seed + 600, 0.08)
        self.wd = gen_mat(D, F, seed + 700, 0.08)
        self.kc, self.vc = [], []

    def step(self, x, pos, sp):
        D, HD, F = sp.dim, sp.hd, sp.ff
        xn = rms(x, self.an)
        q, k, v = gemv(self.wq, xn), gemv(self.wk, xn), gemv(self.wv, xn)
        q, k = sp.rope(q, pos), sp.rope(k, pos)
        self.kc.append(k); self.vc.append(v)
        o = [0.0] * D
        for h in range(sp.nh):
            lo = h * HD
            sc = [sum(q[lo + j] * kk[lo + j] for j in range(HD)) / math.sqrt(HD)
                  for kk in self.kc]
            p = softmax(sc)
            for j in range(HD):
                o[lo + j] = sum(p[t] * self.vc[t][lo + j] for t in range(len(p)))
        h = [xn[j] + gemv(self.wo, o)[j] for j in range(D)]
        hn = rms(h, self.fn)
        g, u = gemv(self.wg, hn), gemv(self.wu, hn)
        act = [silu(g[j]) * u[j] for j in range(F)]
        f = gemv(self.wd, act)
        return [h[j] + f[j] for j in range(D)]


class Model:
    def __init__(self, sp):
        self.sp = sp
        self.emb = [gen_vec(sp.dim, sp.seed + r * 131, 0.9)
                    for r in range(sp.vocab)]
        self.blocks = [Block(sp, sp.seed + 3000 + l * 10000)
                       for l in range(sp.nl)]
        self.on = [0.85 + 0.15 * math.sin(j * 0.05 + 0.3) for j in range(sp.dim)]
        f = list(range(sp.vocab))
        chain = [sp.prompt, 7, 11, 2, 8, sp.eos]
        for a, b in zip(chain, chain[1:]):
            f[a] = b
        free = [x for x in range(sp.vocab) if x not in set(f)]
        f[chain[-1]] = free[0]
        self.wout = [[0.0] * sp.dim for _ in range(sp.vocab)]
        for t in range(sp.vocab):
            u = rms(self.emb[t], self.on)
            self.wout[f[t]] = [3.0 * v for v in u]

    def step(self, tok, pos):
        x = list(self.emb[tok])
        for b in self.blocks:
            x = b.step(x, pos, self.sp)
        return gemv(self.wout, rms(x, self.on))

    def tensors(self):
        D, F, V = self.sp.dim, self.sp.ff, self.sp.vocab
        out = [('tok_embeddings.weight', [D, V],
                [v for r in self.emb for v in r])]
        for l, b in enumerate(self.blocks):
            p = 'blk.%d.' % l
            out += [
                (p + 'attn_norm.weight', [D], b.an),
                (p + 'attn_q.weight', [D, D], [v for r in b.wq for v in r]),
                (p + 'attn_k.weight', [D, D], [v for r in b.wk for v in r]),
                (p + 'attn_v.weight', [D, D], [v for r in b.wv for v in r]),
                (p + 'attn_o.weight', [D, D], [v for r in b.wo for v in r]),
                (p + 'ffn_norm.weight', [D], b.fn),
                (p + 'ffn_gate.weight', [D, F], [v for r in b.wg for v in r]),
                (p + 'ffn_up.weight', [D, F], [v for r in b.wu for v in r]),
                (p + 'ffn_down.weight', [F, D], [v for r in b.wd for v in r]),
            ]
        out += [('out_norm.weight', [D], self.on),
                ('output.weight', [D, V], [v for r in self.wout for v in r])]
        return out

    def kv(self):
        sp = self.sp
        return [
            s('general.architecture') + u32(V_STR) + s('ai-tiny-llama-generic'),
            s('general.alignment') + u32(V_U64) + struct.pack('<Q', ALIGN),
            s('ai.dim') + u32(V_U32) + u32(sp.dim),
            s('ai.n_head') + u32(V_U32) + u32(sp.nh),
            s('ai.n_layer') + u32(V_U32) + u32(sp.nl),
            s('ai.n_ff') + u32(V_U32) + u32(sp.ff),
            s('ai.vocab') + u32(V_U32) + u32(sp.vocab),
            s('ai.prompt_token') + u32(V_U32) + u32(sp.prompt),
            s('ai.eos_token') + u32(V_U32) + u32(sp.eos),
            s('ai.max_steps') + u32(V_U32) + u32(sp.max_steps),
            s('ai.rope_theta') + u32(V_F32) + struct.pack('<f', sp.theta),
            s('tokenizer.ggml.tokens') + u32(V_ARRAY) + u32(V_STR)
            + struct.pack('<Q', len(sp.tokens)) + b''.join(s(t) for t in sp.tokens),
            # 其余 value type：验证通用加载器的 skip_value 不错位
            s('ai.t_u8') + u32(V_U8) + struct.pack('<B', 7),
            s('ai.t_i8') + u32(V_I8) + struct.pack('<b', -3),
            s('ai.t_u16') + u32(V_U16) + struct.pack('<H', 513),
            s('ai.t_i16') + u32(V_I16) + struct.pack('<h', -257),
            s('ai.t_i32') + u32(V_I32) + struct.pack('<i', -65536),
            s('ai.t_bool') + u32(V_BOOL) + struct.pack('<B', 1),
            s('ai.t_i64') + u32(V_I64) + struct.pack('<q', -1234567890123),
            s('ai.t_f64') + u32(V_F64) + struct.pack('<d', sp.theta / 3.0),
            s('ai.t_array_u32') + u32(V_ARRAY) + u32(V_U32)
            + struct.pack('<Q', 4) + b''.join(u32(v) for v in (1, 2, sp.dim, sp.ff)),
        ]


def write_gguf(sp, m):
    tensors, kv = m.tensors(), m.kv()
    data, infos = bytearray(), []
    for name, dims, flat in tensors:
        while len(data) % ALIGN:
            data.append(0)
        off = len(data)
        data += struct.pack('<%df' % len(flat), *flat)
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
    path = os.path.join(BUILD, 'tiny_llama_%s.gguf' % sp.name)
    open(path, 'wb').write(out)
    return path, len(tensors), len(kv), len(out)


def main():
    os.makedirs(BUILD, exist_ok=True)
    specs = [
        Spec('a', 64, 4, 2, 96, 16, 3, 1, 6, 10000.0, 1234),
        Spec('b', 48, 3, 3, 64, 20, 5, 1, 7, 500.0, 9876),
    ]
    MAXS, MAXV = 7, 20
    results = []
    for sp in specs:
        m = Model(sp)
        tok, seq, all_logits = sp.prompt, [], []
        for step in range(sp.max_steps):
            lg = m.step(tok, step)
            nxt = max(range(sp.vocab), key=lambda i: lg[i])
            all_logits.append(lg)
            seq.append(nxt)
            tok = nxt
            if nxt == sp.eos:
                break
        assert len(seq) >= 4 and seq[0] != sp.prompt, (sp.name, seq)
        for k, l in enumerate(all_logits):
            srt = sorted(range(sp.vocab), key=lambda i: -l[i])
            assert srt[0] == seq[k]
        path, nt, nkv, sz = write_gguf(sp, m)
        results.append((sp, seq, all_logits, nt, nkv, sz))
        print('%s: %s tensors=%d kv=%d bytes=%d tokens=%s'
              % (sp.name, os.path.basename(path), nt, nkv, sz, seq))

    with open(REF, 'w', encoding='utf-8') as fp:
        fp.write('/* 由 tools/make_llama_specs.py 生成；独立 Python double 参考，勿手改 */\n')
        fp.write('#ifndef AI_LLAMA_SPECS_REF_H\n#define AI_LLAMA_SPECS_REF_H\n')
        fp.write('#define AI_SPECS 2\n#define AI_SPEC_MAX_STEPS %d\n'
                 '#define AI_SPEC_MAX_VOCAB %d\n' % (MAXS, MAXV))
        fp.write('struct ai_spec_ref {\n')
        for f in ('dim', 'nh', 'nl', 'ff', 'vocab', 'prompt', 'eos',
                  'max_steps', 'seq_len', 'ntensors', 'nkv'):
            fp.write('    int %s;\n' % f)
        fp.write('    float rope_theta;\n')
        fp.write('    int seq[AI_SPEC_MAX_STEPS];\n')
        fp.write('    double logits[AI_SPEC_MAX_STEPS][AI_SPEC_MAX_VOCAB];\n')
        fp.write('};\n')
        fp.write('static const struct ai_spec_ref ai_spec_refs[AI_SPECS] = {\n')
        for sp, seq, lgs, nt, nkv, sz in results:
            fp.write('  { %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %.1ff,\n'
                     % (sp.dim, sp.nh, sp.nl, sp.ff, sp.vocab, sp.prompt,
                        sp.eos, sp.max_steps, len(seq), nt, nkv, sp.theta))
            fp.write('    { %s },\n' % ', '.join(
                str(seq[i]) if i < len(seq) else '-1' for i in range(MAXS)))
            fp.write('    {\n')
            for k in range(MAXS):
                row = lgs[k] if k < len(lgs) else []
                fp.write('      { %s },\n' % ', '.join(
                    '%.9f' % row[v] if v < len(row) else '0.0'
                    for v in range(MAXV)))
            fp.write('    } },\n')
        fp.write('};\n#endif\n')
    print('wrote', REF)


if __name__ == '__main__':
    main()
