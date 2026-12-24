#!/usr/bin/env python3
"""P25：SIMD 变体验证的独立 Python double 参考（不调用任何 C/ggml 代码）。

语义与上游 Q8_0 vec_dot 一致：sum(qs1[i] * qs2[i]) * d1 * d2。
q 取 int8 范围的小整数，d1/d2 取 2 的幂，使 float 累加与 double 参考
逐位一致，从而任何变体的差异都只来自指令集实现而非数值容差。
"""
N = 64
D1 = 0.25
D2 = 0.5

q1 = [((i * 7 + 3) % 17) - 8 for i in range(N)]
q2 = [((i * 11 + 5) % 15) - 7 for i in range(N)]
dot = sum(a * b for a, b in zip(q1, q2)) * D1 * D2

out = []
out.append("/* tools/make_simd_variants_ref.py 自动生成：独立 Python double 参考，请勿手工编辑 */")
out.append("#ifndef AI_SIMD_VARIANTS_REF_H")
out.append("#define AI_SIMD_VARIANTS_REF_H")
out.append("#define AI_SIMD_N %d" % N)
out.append("#define AI_SIMD_D1 %.9g" % D1)
out.append("#define AI_SIMD_D2 %.9g" % D2)
out.append("static const int ai_simd_ref_q1[AI_SIMD_N] = { %s };" %
           ", ".join(str(x) for x in q1))
out.append("static const int ai_simd_ref_q2[AI_SIMD_N] = { %s };" %
           ", ".join(str(x) for x in q2))
out.append("static const double ai_simd_ref_dot = %.9g;" % dot)
out.append("#endif")
with open("user/simd_variants_ref.h", "w") as f:
    f.write("\n".join(out) + "\n")
print("simd variants ref: N=%d dot=%.9g (independent Python double)" % (N, dot))
