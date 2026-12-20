#!/usr/bin/env python3
"""P15：为「上游 ggml-cpu 计算图执行」生成独立 Python double 参考。

不调用任何 C / ggml 代码。按 ggml 的内存语义（ne0 变化最快，column-major）
用纯 double 重实现 mul_mat / 广播 add / silu / softmax / scale / rms_norm，
产出 user/ggml_cpu_ref.h 的输入数组与 24 个期望输出值。
参考链路与既有各阶段一致：Python double -> 宿主回归 -> 交叉 ELF -> 实机断言。
"""
import math

N = 6          # ne0：列向量长度 / w 的行数
M = 4          # ne1：batch 列数
EPS = 1e-5
SCALE = 2.0

def x_flat():
    # flat[j*N + i]，i=ne0 索引，j=ne1 索引
    return [0.5 * math.sin((i + 1) * 0.7 + j * 0.31)
            for j in range(M) for i in range(N)]

def w_flat():
    # flat[r*N + k]，r = ne1（输出行），k = ne0（累加维度）
    return [0.37 * math.cos((k + 1) * 0.29 + r * 0.83) - 0.11
            for r in range(N) for k in range(N)]

def bias_flat():
    return [0.05 * (i + 1) * (-1 if i % 2 else 1) for i in range(N)]

x, w, bias = x_flat(), w_flat(), bias_flat()

# ggml_mul_mat(a=w[N,N], b=x[N,M]) -> dst[N,M]
# dst_flat[j*N + i] = sum_k w_flat[i*N + k] * x_flat[j*N + k]
a = [sum(w[i * N + k] * x[j * N + k] for k in range(N))
     for j in range(M) for i in range(N)]

# ggml_add(a, bias[N])：bias 沿 ne1 广播
b = [a[j * N + i] + bias[i] for j in range(M) for i in range(N)]

# ggml_silu
c = [v / (1.0 + math.exp(-v)) for v in b]

# ggml_soft_max：沿 ne0（每列 j 内对 i 做 softmax）
d = [0.0] * (M * N)
for j in range(M):
    col = [c[j * N + i] for i in range(N)]
    mx = max(col)
    ex = [math.exp(v - mx) for v in col]
    s = sum(ex)
    for i in range(N):
        d[j * N + i] = ex[i] / s

# ggml_scale
e = [v * SCALE for v in d]

# ggml_rms_norm：沿 ne0，eps 在平方均值里
f = [0.0] * (M * N)
for j in range(M):
    ss = sum(e[j * N + i] ** 2 for i in range(N)) / N
    inv = 1.0 / math.sqrt(ss + EPS)
    for i in range(N):
        f[j * N + i] = e[j * N + i] * inv

# 末节点 out = ggml_add(f, c)
out = [f[j * N + i] + c[j * N + i] for j in range(M) for i in range(N)]

def emit(name, vals):
    body = ", ".join("%.9g" % v for v in vals)
    return "static const double %s[%d] = { %s };\n" % (name, len(vals), body)

h = """/* 由 tools/make_ggml_cpu_ref.py 自动生成：独立 Python double 参考。
   请勿手工编辑；生成脚本不调用任何 C / ggml 代码。 */
#ifndef AI_GGML_CPU_REF_H
#define AI_GGML_CPU_REF_H
#define AI_CPU_N %d
#define AI_CPU_M %d
#define AI_CPU_EPS %g
#define AI_CPU_SCALE %g
#define AI_CPU_NODES 7
%s
%s
%s
%s
#endif
""" % (N, M, EPS, SCALE,
       emit("ai_cpu_ref_x", x), emit("ai_cpu_ref_w", w),
       emit("ai_cpu_ref_bias", bias), emit("ai_cpu_ref_out", out))
open("user/ggml_cpu_ref.h", "w").write(h)
print("ggml cpu ref: %d inputs, %d expected outputs, 7 nodes" %
      (len(x) + len(w) + len(bias), len(out)))
