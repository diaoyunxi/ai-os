#!/usr/bin/env python3
"""生成 ggml 上游量化层在 AI OS 目标上的参考校验值。

参考值来自：把同一份未修改的上游 ggml-quants.c + 我们的 glue 用宿主 gcc
编译运行（链接宿主 libm），对固定输入跑 10 种真实量化的
quantize_row_*_ref -> dequantize_row_*，取量化块与反量化输出的组合校验和。
AI OS 目标机上再跑同一组函数，逐项比对此头文件。
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = ['-I', ROOT + '/include',
       '-I', ROOT + '/third_party/ggml/include',
       '-I', ROOT + '/third_party/ggml/src',
       '-I', ROOT + '/third_party/ggml/src/ggml-cpu']
HEADER = ROOT + '/user/ggml_upstream_ref.h'


def placeholders():
    names = ['q4_0', 'q4_1', 'q5_0', 'q8_0', 'q2_K', 'q3_K',
             'q4_K', 'q5_K', 'q6_K', 'iq4_nl']
    return names, ''.join('#define REF_%s 0u\n' % n for n in names)


def emit(values):
    out = ['/* 由 tools/make_ggml_upstream_ref.py 生成，勿手改 */',
           '#ifndef AI_GGML_UPSTREAM_REF_H',
           '#define AI_GGML_UPSTREAM_REF_H', '']
    for name, v in values.items():
        out.append('#define REF_%s 0x%08xu' % (name, v))
    out += ['', '#endif', '']
    return '\n'.join(out)


def main():
    names, stub = placeholders()
    open(HEADER, 'w').write('/* placeholder */\n' + stub)
    with tempfile.TemporaryDirectory() as td:
        def cc(*args):
            subprocess.run(['gcc', '-O2', '-std=gnu11', *args],
                           check=True, cwd=ROOT)
        cc(*INC, '-c', 'third_party/ggml/src/ggml-quants.c', '-o', td + '/q.o')
        cc(*INC, '-c', 'user/ggml_upstream_glue.c', '-o', td + '/g.o')
        cc('-DAI_GGML_REF_GEN', *INC, '-c', 'user/ggml_upstream_test.c',
           '-o', td + '/t.o')
        subprocess.run(['gcc', td + '/q.o', td + '/g.o', td + '/t.o',
                        '-lm', '-o', td + '/refgen'], check=True)
        out = subprocess.check_output([td + '/refgen'], text=True)
    values = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] in names:
            values[parts[0]] = int(parts[1], 16)
    assert set(values) == set(names), '参考项不完整: %s' % (set(names) - set(values))
    open(HEADER, 'w').write(emit(values))
    print('ggml_upstream_ref.h: %d upstream quantizer checksums' % len(values))
    for n in names:
        print('  %-8s 0x%08x' % (n, values[n]))
    return 0


if __name__ == '__main__':
    sys.exit(main())
