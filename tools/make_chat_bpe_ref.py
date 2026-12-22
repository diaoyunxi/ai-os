#!/usr/bin/env python3
"""P21：上游 chat template -> BPE tokenizer 端到端链路的独立 Python 参考。

不调用任何 C / ggml / llama 代码：
  - chatml 渲染按 GGUF/llama.cpp 的内置模板语义用纯 Python 重实现
  - BPE 规则复用 tools/make_bpe_gguf.py 的 Python 实现（与 C 侧同规则、
    不共享代码），未知符号按 C 侧 token_id() 的 unk 兜底
生成 user/chat_bpe_ref.h，供宿主回归与 AI OS ring3 实机共用。
"""
import os, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import make_bpe_gguf as B

REF = os.path.join(ROOT, 'user', 'chat_bpe_ref.h')
UNK = 0

# ---- 独立重实现 llama.cpp 的 LLM_CHAT_TEMPLATE_CHATML 分支 ----
CHAT = [
    ('system', 'You are helpful'),
    ('user', 'Hello AI OS'),
    ('assistant', 'boot ok'),
    ('user', 'run GGUF'),
]

def render_chatml(chat, add_ass):
    out = ''
    for role, content in chat:
        out += '<|im_start|>' + role + '\n' + content + '<|im_end|>\n'
    if add_ass:
        out += '<|im_start|>assistant\n'
    return out

def encode_c_sem(text, tokens, ranks):
    """与 C 侧 ai_bpe_encode 同语义：未登录符号回落到 unk(0)。"""
    idx = {t: i for i, t in enumerate(tokens)}
    out = []
    for piece in B.pretokenize(B.to_bl(text)):
        word = list(piece)
        while len(word) >= 2:
            best, br = None, 10 ** 9
            for i in range(len(word) - 1):
                r = ranks.get((word[i], word[i + 1]), 10 ** 9)
                if r < br: br, best = r, i
            if best is None or br >= 10 ** 9: break
            word[best:best + 2] = [word[best] + word[best + 1]]
        for w in word: out.append(idx.get(w, UNK))
    return out

def decode_c_sem(ids, tokens):
    return B.decode(ids, tokens)

def cstr(s):
    out = ['"']
    for b in s.encode('utf-8'):
        if b == 0x22: out.append('\\"')
        elif b == 0x5c: out.append('\\\\')
        elif b == 0x0a: out.append('\\n')
        elif b == 0x0d: out.append('\\r')
        elif b == 0x09: out.append('\\t')
        elif 32 <= b < 127: out.append(chr(b))
        else: out.append('\\%03o' % b)
    out.append('"')
    return ''.join(out)

def main():
    merges, vocab = B.train_bpe(B.TRAIN, B.NMERGE)
    ranks = {p: i for i, p in enumerate(merges)}
    singles = sorted(c for c in vocab if len(c) == 1)
    tokens = singles + [a + b for a, b in merges]
    assert len(set(tokens)) == len(tokens)

    cases = []
    for add_ass in (0, 1):
        text = render_chatml(CHAT, add_ass)
        ids = encode_c_sem(text, tokens, ranks)
        back = decode_c_sem(ids, tokens)
        cases.append((text, ids, back))
        print('  chatml add_ass=%d: %d chars -> %d tokens -> %d chars back' %
              (add_ass, len(text), len(ids), len(back.encode('utf-8'))))

    out = ['/* 由 tools/make_chat_bpe_ref.py 自动生成：独立 Python 参考，勿手改 */',
           '#ifndef AI_CHAT_BPE_REF_H', '#define AI_CHAT_BPE_REF_H',
           '#define AI_P21_NCASE %d' % len(cases)]
    for i, (text, ids, back) in enumerate(cases):
        out.append('static const char * const ai_p21_chat_%d = %s;' % (i, cstr(text)))
        out.append('static const int ai_p21_ids_%d[] = { %s };' %
                   (i, ', '.join(str(v) for v in ids)))
        out.append('#define AI_P21_NIDS_%d %d' % (i, len(ids)))
        out.append('static const char * const ai_p21_back_%d = %s;' % (i, cstr(back)))
    out.append('#endif')
    open(REF, 'w', encoding='utf-8').write('\n'.join(out) + '\n')
    print('chat bpe ref: %d cases, vocab=%d merges=%d' %
          (len(cases), len(tokens), len(merges)))
    return 0

if __name__ == '__main__':
    sys.exit(main())
