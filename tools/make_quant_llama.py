#!/usr/bin/env python3
"""P13：真实张量命名 + Q4_0 量化权重的 Llama 风格 GGUF + 独立 Python 参考。

--emit-w     生成 F32 权重（q13_w.f32），供上游量化器 make_q13_blobs 使用
--emit-gguf  读 q13_deq.f32（实际生效权重）与 q13_q4.bin（Q4_0 块），
             用独立 Python double 逐层重算参考 logits / token 序列，
             产出 build/tiny_llama_q4.gguf 与 user/q13_ref.h

权重线性层为 Q4_0（GGML_TYPE_Q4_0=2），norm/embedding 保留 F32；
张量命名与主流 Llama GGUF 一致（blk.N.attn_{norm,q,k,v,o}.weight、
blk.N.ffn_{norm,gate,up,down}.weight、tok_embeddings/output/out_norm）。
"""
import math
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, 'build')
REF = os.path.join(ROOT, 'user', 'q13_ref.h')

DIM, NH, NL, NFF, VOCAB = 64, 4, 2, 96, 16
HD = DIM // NH
PROMPT, EOS, MAX_STEPS = 3, 1, 6
THETA = 10000.0
ALIGN = 32
GGML_Q4_0 = 2
QK4_0 = 32
BLK_Q4_0 = 18
V_U32, V_F32, V_STR, V_ARRAY, V_BOOL = 4, 6, 8, 9, 7

NAMES = []
for l in range(NL):
    p = 'blk.%d.' % l
    NAMES += [p + x for x in ('attn_norm.weight', 'attn_q.weight',
                              'attn_k.weight', 'attn_v.weight',
                              'attn_o.weight', 'ffn_norm.weight',
                              'ffn_gate.weight', 'ffn_up.weight',
                              'ffn_down.weight')]
NAMES += ['out_norm.weight', 'output.weight']
LAYOUT = [('tok_embeddings.weight', 0, VOCAB, DIM)]
for l in range(NL):
    p = 'blk.%d.' % l
    LAYOUT += [(p + 'attn_norm.weight', 0, 1, DIM),
               (p + 'attn_q.weight', GGML_Q4_0, DIM, DIM),
               (p + 'attn_k.weight', GGML_Q4_0, DIM, DIM),
               (p + 'attn_v.weight', GGML_Q4_0, DIM, DIM),
               (p + 'attn_o.weight', GGML_Q4_0, DIM, DIM),
               (p + 'ffn_norm.weight', 0, 1, DIM),
               (p + 'ffn_gate.weight', GGML_Q4_0, NFF, DIM),
               (p + 'ffn_up.weight', GGML_Q4_0, NFF, DIM),
               (p + 'ffn_down.weight', GGML_Q4_0, DIM, NFF)]
LAYOUT += [('out_norm.weight', 0, 1, DIM),
           ('output.weight', GGML_Q4_0, VOCAB, DIM)]
assert len(LAYOUT) == 21


def s(x):
    b = x.encode('utf-8')
    return struct.pack('<Q', len(b)) + b


def u32(x): return struct.pack('<I', x)
def f32(x): return struct.pack('<f', x)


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


def build_weights():
    """返回 (name -> [rows][n] F32 矩阵)，与 q13_layout 顺序一致"""
    m = {}
    m['tok_embeddings.weight'] = [gen_vec(DIM, 1234 + r * 131, 0.9)
                                  for r in range(VOCAB)]
    for l in range(NL):
        sd = 3000 + l * 10000
        p = 'blk.%d.' % l
        m[p + 'attn_norm.weight'] = [[0.75 + 0.25 * math.sin(j * .11)
                                      for j in range(DIM)]]
        m[p + 'attn_q.weight'] = gen_mat(DIM, DIM, sd + 100, .10)
        m[p + 'attn_k.weight'] = gen_mat(DIM, DIM, sd + 200, .10)
        m[p + 'attn_v.weight'] = gen_mat(DIM, DIM, sd + 300, .10)
        m[p + 'attn_o.weight'] = gen_mat(DIM, DIM, sd + 400, .10)
        m[p + 'ffn_norm.weight'] = [[0.8 + 0.2 * math.cos(j * .07)
                                     for j in range(DIM)]]
        m[p + 'ffn_gate.weight'] = gen_mat(NFF, DIM, sd + 500, .08)
        m[p + 'ffn_up.weight'] = gen_mat(NFF, DIM, sd + 600, .08)
        m[p + 'ffn_down.weight'] = gen_mat(DIM, NFF, sd + 700, .08)
    m['out_norm.weight'] = [[0.85 + 0.15 * math.sin(j * .05 + .3)
                             for j in range(DIM)]]
    # 置换映射：让 greedy 沿预设链推进
    f = list(range(VOCAB))
    chain = [PROMPT, 7, 11, 2, 8, EOS]
    for a, b in zip(chain, chain[1:]):
        f[a] = b
    free = [x for x in range(VOCAB) if x not in set(f)]
    f[chain[-1]] = free[0]
    def rms(x, nrm):
        inv = 1.0 / math.sqrt(sum(v * v for v in x) / len(x) + 1e-5)
        return [x[j] * nrm[j] * inv for j in range(len(x))]
    on = m['out_norm.weight'][0]
    wout = [[0.0] * DIM for _ in range(VOCAB)]
    for t in range(VOCAB):
        wout[f[t]] = [3.0 * v for v in rms(m['tok_embeddings.weight'][t], on)]
    m['output.weight'] = wout
    return m


def emit_w():
    m = build_weights()
    with open(os.path.join(BUILD, 'q13_w.f32'), 'wb') as fp:
        for name, ty, rows, n in LAYOUT:
            mat = m[name]
            assert len(mat) == rows and all(len(r) == n for r in mat)
            for r in mat:
                fp.write(struct.pack('<%df' % n, *r))
    print('q13_w.f32: %d tensors' % len(LAYOUT))


def read_deq():
    p = os.path.join(BUILD, 'q13_deq.f32')
    d = open(p, 'rb').read()
    out, off = {}, 0
    for name, ty, rows, n in LAYOUT:
        sz = rows * n * 4
        vals = struct.unpack_from('<%df' % (rows * n), d, off)
        off += sz
        out[name] = [list(vals[i * n:(i + 1) * n]) for i in range(rows)]
    assert off == len(d)
    return out


def rms(x, nrm):
    inv = 1.0 / math.sqrt(sum(v * v for v in x) / len(x) + 1e-5)
    return [x[j] * nrm[j] * inv for j in range(len(x))]


def gemv(mat, x):
    n = len(x)
    return [sum(mat[i][j] * x[j] for j in range(n)) for i in range(len(mat))]


def softmax(v):
    mx = max(v)
    e = [math.exp(a - mx) for a in v]
    z = sum(e)
    return [a / z for a in e]


def silu(z): return z / (1.0 + math.exp(-z))


def rope(vec, pos):
    out = list(vec)
    for h in range(NH):
        for i in range(HD // 2):
            theta = 1.0 / (THETA ** (2.0 * i / HD))
            ang = pos * theta
            c, sn = math.cos(ang), math.sin(ang)
            a, b = out[h * HD + 2 * i], out[h * HD + 2 * i + 1]
            out[h * HD + 2 * i] = a * c - b * sn
            out[h * HD + 2 * i + 1] = a * sn + b * c
    return out


def reference(m):
    """独立 Python double 逐层重算（用反量化后的实际生效权重）"""
    caches = [{'k': [], 'v': []} for _ in range(NL)]
    def get(name): return m[name]
    tok, seq, lgs = PROMPT, [], []
    for step in range(MAX_STEPS):
        x = list(get('tok_embeddings.weight')[tok])
        for l in range(NL):
            p = 'blk.%d.' % l
            xn = rms(x, get(p + 'attn_norm.weight')[0])
            q, k, v = (gemv(get(p + w + '.weight'), xn)
                       for w in ('attn_q', 'attn_k', 'attn_v'))
            q, k = rope(q, step), rope(k, step)
            caches[l]['k'].append(k); caches[l]['v'].append(v)
            o = [0.0] * DIM
            for h in range(NH):
                lo = h * HD
                sc = [sum(q[lo + j] * kk[lo + j] for j in range(HD)) /
                      math.sqrt(HD) for kk in caches[l]['k']]
                pr = softmax(sc)
                for j in range(HD):
                    o[lo + j] = sum(pr[t] * caches[l]['v'][t][lo + j]
                                    for t in range(len(pr)))
            ao = gemv(get(p + 'attn_o.weight'), o)
            x = [xn[j] + ao[j] for j in range(DIM)]
            hn = rms(x, get(p + 'ffn_norm.weight')[0])
            g = gemv(get(p + 'ffn_gate.weight'), hn)
            u = gemv(get(p + 'ffn_up.weight'), hn)
            act = [silu(g[j]) * u[j] for j in range(NFF)]
            ff = gemv(get(p + 'ffn_down.weight'), act)
            x = [x[j] + ff[j] for j in range(DIM)]
        lg = gemv(get('output.weight'), rms(x, get('out_norm.weight')[0]))
        nxt = max(range(VOCAB), key=lambda i: lg[i])
        lgs.append(lg); seq.append(nxt)
        tok = nxt
        if nxt == EOS:
            break
    return seq, lgs


def emit_gguf():
    m = read_deq()
    seq, lgs = reference(m)
    assert len(seq) >= 4 and seq[0] != PROMPT, seq
    for k, lg in enumerate(lgs):
        assert max(range(VOCAB), key=lambda i: lg[i]) == seq[k]
    print('reference tokens:', seq)

    q4 = open(os.path.join(BUILD, 'q13_q4.bin'), 'rb').read()
    # 按清单顺序切出每个 Q4_0 张量的块
    qparts, qoff = {}, 0
    for name, ty, rows, n in LAYOUT:
        if ty == GGML_Q4_0:
            row = (n // QK4_0) * BLK_Q4_0
            sz = rows * row
            qparts[name] = q4[qoff:qoff + sz]
            qoff += sz
            assert row == 18 * (n // 32)
    assert qoff == len(q4), (qoff, len(q4))

    kv = [
        s('general.architecture') + u32(V_STR) + s('ai-llama-q4_0'),
        s('general.alignment') + u32(V_U32) + u32(ALIGN),
        s('ai.weight_type') + u32(V_STR) + s('Q4_0'),
        s('ai.dim') + u32(V_U32) + u32(DIM),
        s('ai.n_head') + u32(V_U32) + u32(NH),
        s('ai.n_layer') + u32(V_U32) + u32(NL),
        s('ai.n_ff') + u32(V_U32) + u32(NFF),
        s('ai.vocab') + u32(V_U32) + u32(VOCAB),
        s('ai.prompt_token') + u32(V_U32) + u32(PROMPT),
        s('ai.eos_token') + u32(V_U32) + u32(EOS),
        s('ai.max_steps') + u32(V_U32) + u32(MAX_STEPS),
        s('ai.rope_theta') + u32(V_F32) + f32(THETA),
        s('tokenizer.ggml.add_bos_token') + u32(V_BOOL) + struct.pack('<B', 0),
    ]

    data, infos = bytearray(), []
    for name, ty, rows, n in LAYOUT:
        while len(data) % ALIGN:
            data.append(0)
        off = len(data)
        if ty == 0:
            for r in m[name]:
                data += struct.pack('<%df' % n, *[float(v) for v in r])
        else:
            data += qparts[name]
        # GGUF dims 顺序：ne[0]=n, ne[1]=rows
        infos.append((name, [n, rows], ty, off))
    out = bytearray()
    out += struct.pack('<4sIQQ', b'GGUF', 3, len(infos), len(kv))
    for k in kv:
        out += k
    for name, dims, ty, off in infos:
        out += s(name) + u32(len(dims))
        for d in dims:
            out += struct.pack('<Q', d)
        out += u32(ty) + struct.pack('<Q', off)
    while len(out) % ALIGN:
        out.append(0)
    out += data
    path = os.path.join(BUILD, 'tiny_llama_q4.gguf')
    open(path, 'wb').write(out)

    MAXS = 7
    with open(REF, 'w', encoding='utf-8') as fp:
        fp.write('/* 由 tools/make_quant_llama.py 生成；独立 Python double 参考，勿手改 */\n')
        fp.write('#ifndef AI_Q13_REF_H\n#define AI_Q13_REF_H\n')
        for k, v in [('DIM', DIM), ('NHEAD', NH), ('HEADDIM', HD),
                     ('NLAYER', NL), ('NFF', NFF), ('VOCAB', VOCAB),
                     ('PROMPT', PROMPT), ('EOS', EOS),
                     ('MAX_STEPS', MAX_STEPS), ('SEQ_LEN', len(seq)),
                     ('NTENSOR', len(LAYOUT)), ('NQ4', len(qparts))]:
            fp.write('#define AI_Q13_REF_%s %d\n' % (k, v))
        fp.write('#define AI_Q13_REF_ROPE_THETA %.1f\n' % THETA)
        fp.write('static const int ai_q13_ref_seq[%d] = { %s };\n'
                 % (len(seq), ', '.join(str(v) for v in seq)))
        fp.write('static const double ai_q13_ref_logits[%d][%d] = {\n'
                 % (MAXS, VOCAB))
        for k in range(MAXS):
            row = lgs[k] if k < len(lgs) else [0.0] * VOCAB
            fp.write('  { %s },\n' % ', '.join('%.9f' % v for v in row))
        fp.write('};\n#endif\n')
    print('%s: %d bytes, tensors=%d kv=%d, q4 tensors=%d'
          % (os.path.basename(path), len(out), len(infos), len(kv), len(qparts)))
    print('wrote', REF)


if __name__ == '__main__':
    os.makedirs(BUILD, exist_ok=True)
    if '--emit-w' in sys.argv:
        emit_w()
    elif '--emit-gguf' in sys.argv:
        emit_gguf()
    else:
        print('usage: --emit-w | --emit-gguf')
        sys.exit(2)
