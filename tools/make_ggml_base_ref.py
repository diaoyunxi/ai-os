#!/usr/bin/env python3
"""P14 独立 Python 参考：按 ggml 规范重实现 Q4_0/Q8_0 量化与点积。

不导入/调用任何仓库 C 代码或 ggml 库：按上游 ggml-quants.c 与
ggml-cpu/quants.c 公开算法规范，用 float32 显式舍入重算：
  - x[64] 输入
  - ggml_quantize_chunk(GGML_TYPE_Q4_0) 应产出的 36 字节
  - quantize_row_q8_0 应产出的 68 字节
  - ggml_vec_dot_q4_0_q8_0 的期望结果

同时给出 ggml_build_forward_expand 的期望节点数：按上游语义，
只有带 op 的计算节点进入 nodes，两个输入 leaf 进入 leafs，故为 1。
"""
import math
import os
import struct

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'user', 'ggml_base_ref.h')
N = 64
QK4_0, BLK4 = 32, 18
QK8_0, BLK8 = 32, 34


def f32(v):
    return struct.unpack('<f', struct.pack('<f', v))[0]


def fp16_bits(v):
    """round-to-nearest-even float32 -> fp16 位模式"""
    v = f32(v)
    u = struct.unpack('<I', struct.pack('<f', v))[0]
    sign = (u >> 16) & 0x8000
    exp = (u >> 23) & 0xff
    mant = u & 0x7fffff
    if exp == 255:
        return sign | 0x7c00 | (0x200 if mant else 0)
    e = exp - 127 + 15
    if e >= 31:
        return sign | 0x7c00
    if e <= 0:
        if e < -10:
            return sign
        mant |= 0x800000
        shift = 14 - e
        half = 1 << (shift - 1)
        m = mant >> shift
        if (mant & (half - 1)) > half or ((mant & (half - 1)) == half and (m & 1)):
            m += 1
        return sign | m
    m = mant >> 13
    if (mant & 0xfff) > 0x800 or ((mant & 0xfff) == 0x800 and (m & 1)):
        m += 1
        if m == 0x400:
            m = 0; e += 1
            if e >= 31:
                return sign | 0x7c00
    return sign | (e << 10) | m


def fp16_to_f32(h):
    sign = -1.0 if (h & 0x8000) else 1.0
    e = (h >> 10) & 0x1f
    m = h & 0x3ff
    if e == 0:
        v = math.ldexp(m, -24)
    elif e == 31:
        v = math.inf if m == 0 else math.nan
    else:
        v = math.ldexp(1024 + m, e - 25)
    return f32(sign * v)


def q4_0_block(xs):
    """返回 (d_fp16_bits, qs[16])，与 quantize_row_q4_0_ref 同算法"""
    amax, mx = 0.0, 0.0
    for j in range(QK4_0):
        v = f32(xs[j])
        if amax < abs(v):
            amax, mx = abs(v), v
    d = f32(mx / f32(-8))
    idv = f32(1.0 / d) if d != 0 else 0.0
    qs = [0] * 16
    for j in range(QK4_0 // 2):
        x0 = f32(f32(xs[j]) * idv)
        x1 = f32(f32(xs[QK4_0 // 2 + j]) * idv)
        # (int8_t)(x + 8.5f)：C 向零截断
        i0 = int(f32(x0 + f32(8.5)))
        i1 = int(f32(x1 + f32(8.5)))
        i0 = min(15, i0 & 0xff if i0 & 0x80 == 0 else i0)
        i1 = min(15, i1)
        qs[j] = i0 | (i1 << 4)
    return fp16_bits(d), qs


def q8_0_block(xs):
    amax = 0.0
    for j in range(QK8_0):
        amax = max(amax, abs(f32(xs[j])))
    d = f32(amax / f32(127))
    idv = f32(1.0 / d) if d else 0.0
    qs = []
    for j in range(QK8_0):
        x0 = f32(f32(xs[j]) * idv)
        # roundf: half away from zero
        v = math.floor(abs(x0) + 0.5)
        if x0 < 0:
            v = -v
        v = max(-128, min(127, int(v)))
        qs.append(v & 0xff)
    return fp16_bits(d), qs


def main():
    # 远离 nibble 边界、分布确定的输入
    x = [f32(0.3 + 0.1 * (j % 7) - 0.05 * (j % 3)) for j in range(N)]
    q4 = bytearray()
    d4 = []
    for i in range(N // QK4_0):
        h, qs = q4_0_block(x[i * QK4_0:(i + 1) * QK4_0])
        q4 += struct.pack('<H', h) + bytes(qs)
        d4.append((fp16_to_f32(h), qs))
    assert len(q4) == (N // QK4_0) * BLK4

    q8 = []
    for i in range(N // QK8_0):
        q8.append(q8_0_block(x[i * QK8_0:(i + 1) * QK8_0]))

    # ggml_vec_dot_q4_0_q8_0_generic：逐块整数累加后乘两个 d（f32 累加）
    sumf = 0.0
    for ib in range(N // QK8_0):
        sumi0 = sumi1 = 0
        hd, qs4 = d4[ib]
        hd8, qs8 = q8[ib]
        for j in range(QK8_0 // 2):
            v0 = (qs4[j] & 0x0f) - 8
            v1 = (qs4[j] >> 4) - 8
            y0 = qs8[j] if qs8[j] < 128 else qs8[j] - 256
            y1 = qs8[j + QK8_0 // 2]
            if y1 >= 128:
                y1 -= 256
            sumi0 += v0 * y0
            sumi1 += v1 * y1
        sumf = f32(sumf + f32(f32((sumi0 + sumi1) * hd) * fp16_to_f32(hd8)))
    dot = sumf

    with open(OUT, 'w', encoding='utf-8') as fp:
        fp.write('/* 由 tools/make_ggml_base_ref.py 生成；独立 Python 规范实现，勿手改 */\n')
        fp.write('#ifndef AI_GGML_BASE_REF_H\n#define AI_GGML_BASE_REF_H\n')
        fp.write('#define AI_BASE_REF_N %d\n' % N)
        fp.write('#define AI_BASE_REF_Q4_BYTES %d\n' % len(q4))
        fp.write('/* ggml_build_forward_expand：仅 mul_mat 计算节点进 nodes（leaf 在 leafs） */\n')
        fp.write('#define AI_BASE_REF_NNODES 1\n')
        fp.write('static const float ai_base_ref_x[AI_BASE_REF_N] = {\n  ')
        fp.write(', '.join('%.9ff' % v for v in x))
        fp.write('\n};\n')
        fp.write('static const unsigned char ai_base_ref_q4[AI_BASE_REF_Q4_BYTES] = {\n  ')
        fp.write(', '.join('0x%02x' % b for b in q4))
        fp.write('\n};\n')
        fp.write('static const double ai_base_ref_dot = %.9f;\n' % dot)
        fp.write('#endif\n')
    print('x[0..3]=', x[:4])
    print('q4 bytes[%d] first8=' % len(q4),
          ' '.join('%02x' % b for b in q4[:8]))
    print('expected dot=%.6f' % dot)
    print('wrote', OUT)


if __name__ == '__main__':
    main()
