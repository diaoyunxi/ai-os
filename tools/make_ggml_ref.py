#!/usr/bin/env python3
"""生成 ggml 标量算子探针的参考输出（纯 Python 双精度，独立于 C 实现）。

输出 user/ggml_ref.h；make test-ggml-scalar 会重新生成并比对，防止参考值
被 C 实现反向"自证"。算子定义与 ggml 标量后端一致：
  Q8_0/Q4_0 反量化、fp16 转换、RMSNorm、softmax、SiLU、GEMV、add、mul
"""
import math
import struct

N = 8
RMS_X = [0.5, -1.0, 2.0, 0.25, -0.75, 1.5, -2.0, 0.125]
RMS_W = [0.8, 1.2, 0.5, 1.0, 0.9, 1.1, 0.7, 1.3]
SM_X = [1.0, 2.0, 0.5, -1.0, 0.0, 1.5, -0.5, 0.25]
Q8_D = 0.25
Q8_QS = list(range(-8, 24))          # 32 个 int8
Q4_D = 0.5
Q4_QS = [(i % 16) - 8 for i in range(32)]  # 32 个 4bit 有符号，两轮 -8..7
F16 = [0x3c00, 0x4000, 0x3800, 0xbc00, 0x0001, 0x7bff, 0x0000, 0x3555]
W = [[0.1 * (r + 1) + 0.01 * (c + 1) for c in range(N)] for r in range(4)]
GEMV_X = [0.5, -0.25, 1.0, 0.75, -1.5, 0.125, 2.0, -0.5]
A = [1.0, -2.0, 0.5, 3.0, -0.25, 1.5, 0.0, -1.0]
B = [0.5, 0.25, -1.0, 2.0, 1.5, -0.75, 0.125, -0.5]


def half_to_float(h):
    s = -1.0 if h & 0x8000 else 1.0
    e, m = (h >> 10) & 31, h & 1023
    if e == 0:
        return s * m * 2.0 ** -24
    if e == 31:
        return float('nan') if m else s * float('inf')
    return s * (1.0 + m / 1024.0) * 2.0 ** (e - 15)


def compute():
    return {
        'q8_0': [Q8_D * q for q in Q8_QS],
        'q4_0': [Q4_D * q for q in Q4_QS],
        'f16': [half_to_float(h) for h in F16],
        'rms_norm': [x * w / math.sqrt(sum(v * v for v in RMS_X) / N + 1e-5)
                     for x, w in zip(RMS_X, RMS_W)],
        'softmax': [math.exp(v - max(SM_X)) /
                    sum(math.exp(u - max(SM_X)) for u in SM_X) for v in SM_X],
        'silu': [v / (1.0 + math.exp(-v)) for v in SM_X],
        'gemv': [sum(w * x for w, x in zip(row, GEMV_X)) for row in W],
        'add': [a + b for a, b in zip(A, B)],
        'mul': [a * b for a, b in zip(A, B)],
    }


def flit(v, typ='float'):
    """C 浮点字面量：整数值也带小数点，避免出现 '1f' 这种非法后缀"""
    t = '%.9g' % v
    if '.' not in t and 'e' not in t and 'E' not in t:
        t += '.0'
    return t + ('f' if typ == 'float' else '')


def emit(vals):
    lines = ['/* 由 tools/make_ggml_ref.py 生成，勿手改 */',
             '#ifndef AI_GGML_REF_H', '#define AI_GGML_REF_H', '']
    for name, arr in vals.items():
        lines.append('static const float ref_%s[] = {' % name)
        for i in range(0, len(arr), 4):
            chunk = arr[i:i + 4]
            lines.append('    ' + ', '.join(flit(v) for v in chunk) + ',')
        lines.append('};')
        lines.append('#define REF_%s_N %d' % (name.upper(), len(arr)))
        lines.append('')
    lines.append('#endif')
    return '\n'.join(lines) + '\n'


def inputs_header():
    """C 侧固定输入（与上面 Python 定义一一对应）"""
    def arr(name, xs, typ='float'):
        return 'static const %s %s[] = {%s};\n' % (
            typ, name, ', '.join(flit(v, 'float' if typ == 'float' else 'int') for v in xs))
    out = ['/* ggml 标量算子固定输入，由 tools/make_ggml_ref.py 同步 */',
           '#ifndef AI_GGML_INPUTS_H', '#define AI_GGML_INPUTS_H', '']
    out.append(arr('in_rms_x', RMS_X))
    out.append(arr('in_rms_w', RMS_W))
    out.append(arr('in_sm_x', SM_X))
    out.append(arr('in_gemv_x', GEMV_X))
    out += [arr('in_w%d' % r, W[r]) for r in range(4)]
    out.append(arr('in_a', A))
    out.append(arr('in_b', B))
    out.append(arr('in_q8_qs', Q8_QS, 'int8_t'))
    out.append(arr('in_q4_qs', Q4_QS, 'int8_t'))
    out.append('static const uint16_t in_f16[] = {%s};\n' %
               ', '.join('0x%04x' % h for h in F16))
    out.append('#define GGML_Q8_D ' + flit(Q8_D))
    out.append('#define GGML_Q4_D ' + flit(Q4_D))
    out.append('#define GGML_EPS 1e-5f')
    out.append('#define GGML_N %d' % N)
    out.append('#endif')
    return '\n'.join(out) + '\n'


if __name__ == '__main__':
    open('user/ggml_ref.h', 'w').write(emit(compute()))
    open('user/ggml_inputs.h', 'w').write(inputs_header())
    print('ggml_ref.h: %d op references, ggml_inputs.h: fixed inputs' %
          len(compute()))
