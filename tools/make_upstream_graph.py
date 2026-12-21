#!/usr/bin/env python3
"""P17：生成「上游 gguf.cpp 加载器 -> 上游 ggml-cpu 计算图」的真实 GGUF，
并产出独立 Python double 参考头。

链路与既有各阶段一致：Python 规范解析 -> 宿主回归 -> 交叉 ELF -> 实机断言。
本脚本不调用任何 C / ggml 代码；参考值由纯 double 重实现 7 个算子得到，
且输入是从写好的 GGUF 文件里按规范重新读出来的（不是直接用生成器内存变量）。
"""
import math, os, struct

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, 'build')
OUT = os.path.join(BUILD, 'upstream_graph.gguf')
REF = os.path.join(ROOT, 'user', 'upstream_graph_ref.h')
ALIGN = 32

N, M = 6, 4
EPS, SCALE = 1e-5, 2.0

V_U32, V_F32, V_STR, V_ARRAY, V_BOOL = 4, 6, 8, 9, 7
GGUF_F32 = 0

def u32(x): return struct.pack('<I', x)
def u64(x): return struct.pack('<Q', x)
def f32(x): return struct.pack('<f', x)
def s(x):
    b = x.encode('utf-8'); return u64(len(b)) + b

def x_flat():
    return [0.5 * math.sin((i + 1) * 0.7 + j * 0.31)
            for j in range(M) for i in range(N)]
def w_flat():
    return [0.37 * math.cos((k + 1) * 0.29 + r * 0.83) - 0.11
            for r in range(N) for k in range(N)]
def bias_flat():
    return [0.05 * (i + 1) * (-1 if i % 2 else 1) for i in range(N)]

tensors = [('x.weight', [N, M], x_flat()),
           ('w.weight', [N, N], w_flat()),
           ('bias.weight', [N], bias_flat())]
kv = [
    s('general.architecture') + u32(V_STR) + s('ai-upstream-graph'),
    s('general.alignment') + u32(V_U32) + u32(ALIGN),
    s('ai.dim') + u32(V_U32) + u32(N),
    s('ai.n_batch') + u32(V_U32) + u32(M),
    s('ai.scale') + u32(V_F32) + f32(SCALE),
    s('ai.eps') + u32(V_F32) + f32(EPS),
    s('ai.use_upstream_loader') + u32(V_BOOL) + struct.pack('<B', 1),
]

def GGML_PAD(n, a): return (n + a - 1) // a * a

data = bytearray(); infos = []
for name, dims, flat in tensors:
    # 上游 gguf_init_from_reader 用 ctx->size 累加 GGML_PAD(ggml_nbytes, alignment)
    # 并要求每个 tensor info.offset == 累加值；数据区布局必须严格一致。
    while len(data) % ALIGN: data.append(0)
    off = len(data)
    blob = struct.pack('<%df' % len(flat), *flat)
    data += blob
    n = len(blob); pad = GGML_PAD(n, ALIGN) - n
    data += bytes(pad)
    infos.append((name, dims, off))

out = bytearray()
out += struct.pack('<4sIQQ', b'GGUF', 3, len(tensors), len(kv))
for k in kv: out += k
for name, dims, off in infos:
    out += s(name) + u32(len(dims))
    for d in dims: out += u64(d)
    out += u32(GGUF_F32) + u64(off)
while len(out) % ALIGN: out.append(0)
data_off = len(out)
out += data
os.makedirs(BUILD, exist_ok=True)
open(OUT, 'wb').write(out)

# ---------------- 独立按 GGUF 规范重新解析刚写出的文件 ----------------
d = open(OUT, 'rb').read(); pos = 0
def take(fmt):
    global pos
    n = struct.calcsize(fmt); v = struct.unpack_from(fmt, d, pos)[0]; pos += n
    return v
def read_val(t):
    global pos
    if t == 8:
        n = take('<Q'); v = d[pos:pos+n].decode('utf-8'); pos += n; return v
    if t == 9:
        et = take('<I'); n = take('<Q'); return [read_val(et) for _ in range(n)]
    return take({4:'<I', 6:'<f', 7:'<?'}[t])

magic, ver, nt, nkv = take('<I'), take('<I'), take('<Q'), take('<Q')
assert magic == 0x46554747
kvs = {}
for _ in range(nkv):
    kn = take('<Q'); k = d[pos:pos+kn].decode('utf-8'); pos += kn
    t = take('<I'); kvs[k] = read_val(t)
tinfo = []
for _ in range(nt):
    nn = take('<Q'); name = d[pos:pos+nn].decode('utf-8'); pos += nn
    nd = take('<I'); ne = [take('<Q') for _ in range(nd)]
    typ = take('<I'); off = take('<Q')
    tinfo.append((name, ne, typ, off))
do = (pos + kvs['general.alignment'] - 1) & ~(kvs['general.alignment'] - 1)
assert do == data_off

def tensor_data(name):
    for n, ne, typ, off in tinfo:
        if n == name:
            cnt = 1
            for x in ne: cnt *= x
            return list(struct.unpack_from('<%df' % cnt, d, do + off))
    raise KeyError(name)

X, W, B = tensor_data('x.weight'), tensor_data('w.weight'), tensor_data('bias.weight')
a = [sum(W[i * N + k] * X[j * N + k] for k in range(N))
     for j in range(M) for i in range(N)]
b = [a[j * N + i] + B[i] for j in range(M) for i in range(N)]
c = [v / (1.0 + math.exp(-v)) for v in b]
dd = [0.0] * (M * N)
for j in range(M):
    col = [c[j * N + i] for i in range(N)]; mx = max(col)
    ex = [math.exp(v - mx) for v in col]; ss = sum(ex)
    for i in range(N): dd[j * N + i] = ex[i] / ss
e = [v * SCALE for v in dd]
f = [0.0] * (M * N)
for j in range(M):
    ss = sum(e[j * N + i] ** 2 for i in range(N)) / N
    inv = 1.0 / math.sqrt(ss + EPS)
    for i in range(N): f[j * N + i] = e[j * N + i] * inv
outv = [f[j * N + i] + c[j * N + i] for j in range(M) for i in range(N)]

def arr(name, vals, fmt='%.9g'):
    return 'static const double %s[%d] = { %s };\n' % (
        name, len(vals), ', '.join(fmt % v for v in vals))

h = ['/* 由 tools/make_upstream_graph.py 自动生成：独立 Python GGUF 规范解析 + double 参考。',
     '   请勿手工编辑；生成脚本不调用任何 C / ggml 代码。 */',
     '#ifndef AI_UPSTREAM_GRAPH_REF_H', '#define AI_UPSTREAM_GRAPH_REF_H',
     '#define AI_UG_N %d' % N, '#define AI_UG_M %d' % M,
     '#define AI_UG_EPS %g' % EPS, '#define AI_UG_SCALE %g' % SCALE,
     '#define AI_UG_VERSION %d' % ver, '#define AI_UG_N_KV %d' % nkv,
     '#define AI_UG_N_TENSORS %d' % nt,
     '#define AI_UG_DATA_OFF %dULL' % do, '#define AI_UG_ALIGNMENT %d' % kvs['general.alignment'],
     '#define AI_UG_ARCH "ai-upstream-graph"',
     '#define AI_UG_NODES 7']
for i, (name, ne, typ, off) in enumerate(tinfo):
    cnt = 1
    for x in ne: cnt *= x
    h.append('#define AI_UG_T%d_NAME "%s"' % (i, name))
    h.append('#define AI_UG_T%d_NDIM %d' % (i, len(ne)))
    h.append('#define AI_UG_T%d_NE0 %d' % (i, ne[0]))
    h.append('#define AI_UG_T%d_NE1 %d' % (i, ne[1] if len(ne) > 1 else 1))
    h.append('#define AI_UG_T%d_TYPE %d' % (i, typ))
    h.append('#define AI_UG_T%d_OFFSET %dULL' % (i, off))
    h.append('#define AI_UG_T%d_NBYTES %dULL' % (i, cnt * 4))
h.append(arr('ai_ug_ref_out', outv, '%.17g'))
h.append('#endif')
open(REF, 'w').write('\n'.join(h) + '\n')
print('upstream graph GGUF: %d bytes, ver=%d kv=%d tensors=%d data_off=%d' %
      (len(out), ver, nkv, nt, do))
print('ref: %d outputs, %.6f .. %.6f' % (len(outv), min(outv), max(outv)))
