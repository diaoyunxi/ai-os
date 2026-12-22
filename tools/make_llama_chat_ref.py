#!/usr/bin/env python3
"""P20：用宿主 libstdc++ 编译的**同一份上游 llama-chat.cpp** 产出 golden，
转成 user/llama_chat_ref.h 供 AI OS mini-std 侧逐项比对。

不是自证：宿主侧用完整 libstdc++（std::map/stringstream/异常），目标侧
用 mini-std 编译同一份未修改上游源码；两边独立实现标准库语义。
"""
import os, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REF = os.path.join(ROOT, 'user', 'llama_chat_ref.h')
EMIT = os.path.join(ROOT, 'build', 'test_llama_chat_emit')

def cstr(s):
    out = ['"']
    for b in s:
        if b == 0x22: out.append('\\"')
        elif b == 0x5c: out.append('\\\\')
        elif b == 0x0a: out.append('\\n')
        elif b == 0x0d: out.append('\\r')
        elif b == 0x09: out.append('\\t')
        elif 32 <= b < 127: out.append(chr(b))
        else: out.append('\\%03o' % b)   # 八进制不会被后续 hex 字符吞并
    out.append('"')
    return ''.join(out)

def main():
    raw = subprocess.check_output([EMIT], text=True)
    tags, texts = [], []
    for line in raw.splitlines():
        if not line.strip(): continue
        tag, hx = line.split(' ', 1)
        tags.append(tag); texts.append(bytes.fromhex(hx.strip()))
    n = len(tags)
    out = ['/* 由 tools/make_llama_chat_ref.py 自动生成：宿主 libstdc++ 编译同一份',
           '   未修改上游 llama-chat.cpp 产出的 golden；请勿手工编辑。 */',
           '#ifndef AI_LLAMA_CHAT_REF_H', '#define AI_LLAMA_CHAT_REF_H',
           '#define AI_P20_N_ENTRY %d' % n,
           'static const char * const ai_p20_tags[%d] = {' % n,
           '  ' + ',\n  '.join(cstr(t.encode('utf-8')) for t in tags) + ' };',
           'static const char * const ai_p20_texts[%d] = {' % n,
           '  ' + ',\n  '.join(cstr(t) for t in texts) + ' };',
           '#endif']
    open(REF, 'w', encoding='utf-8').write('\n'.join(out) + '\n')
    print('llama chat golden: %d entries, %d bytes rendered text' %
          (n, sum(len(t) for t in texts)))
    for tag, t in list(zip(tags, texts))[:2]:
        print('  %s -> %d bytes' % (tag, len(t)))
    return 0

if __name__ == '__main__':
    sys.exit(main())
