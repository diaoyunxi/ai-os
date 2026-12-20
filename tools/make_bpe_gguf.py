#!/usr/bin/env python3
"""P12：真实 BPE 训练 -> 完整 tokenizer GGUF -> 独立 Python encode/decode 参考。

训练：对语料做 GPT-2 风格 byte-level 预分词，统计相邻 pair 频次，迭代
贪心合并最高频 pair，得到 merges 列表与词表（单字符 + 所有合并结果）。
GGUF：写入 tokenizer.ggml.{model,tokens,scores,merges,token_type,
bos/eos/unk_token_id,add_bos_token} 全套 KV + 1 张 F32 张量。
参考：用同一套规则但独立实现的 encode()/decode() 为测试文本生成期望
token 序列与还原文本，写入 user/bpe_ref.h。C 侧不得复用本文件代码。
"""
import os
import struct

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, 'build')
OUT = os.path.join(BUILD, 'bpe_tok.gguf')
REF = os.path.join(ROOT, 'user', 'bpe_ref.h')

ALIGN = 32
V_STR, V_ARRAY, V_U32, V_F32, V_I32, V_BOOL = 8, 9, 4, 6, 5, 7
NMERGE = 90

# ---- GPT-2 byte-to-unicode ----
def bytes_to_unicode():
    bs = (list(range(ord('!'), ord('~') + 1)) +
          list(range(ord('¡'), ord('¬') + 1)) +
          list(range(ord('®'), ord('ÿ') + 1)))
    cs = bs[:]
    n = 0
    for b in range(256):
        if b not in bs:
            bs.append(b); cs.append(256 + n); n += 1
    return dict(zip(bs, [chr(c) for c in cs]))

B2U = bytes_to_unicode()
U2B = {v: k for k, v in B2U.items()}


def to_bl(text):
    """UTF-8 字节流 -> byte-level 字符串（码点序列，Python str）"""
    return ''.join(B2U[b] for b in text.encode('utf-8'))


def from_bl(bl):
    return bytes(U2B[c] for c in bl).decode('utf-8', errors='replace')


# ---- 简化但确定的预分词类别（与 C 侧同规则，独立实现） ----
def cls(c):
    o = ord(c)
    if (ord('a') <= o <= ord('z')) or (ord('A') <= o <= ord('Z')):
        return 'L'
    if ord('0') <= o <= ord('9'):
        return 'N'
    if c in (' ', '\n', '\t', '\r'):
        return 'W'
    return 'O'


def pretokenize(bl):
    """L+ / N+ / [^LNW]+ / W+ 连续段切块（GPT-2 regex 的等价简化）"""
    out, i, n = [], 0, len(bl)
    while i < n:
        c = cls(bl[i])
        j = i + 1
        if c in ('L', 'N', 'W'):
            while j < n and cls(bl[j]) == c:
                j += 1
        else:
            while j < n and cls(bl[j]) == 'O':
                j += 1
        out.append(bl[i:j])
        i = j
    return out


TRAIN = (
    'AI OS boot ok; ring3 user land reads GGUF files. '
    'Hello 世界! 中文分词 123 456; aish shell runs on x86_64. '
    'Transformer: RoPE + SwiGLU + KV cache, greedy decode -> EOS. '
    'AI OS is up. AI OS is up. AI OS is up. '
    'the quick brown fox jumps over the lazy dog; '
    'packed Q4_K Q6_K Q8_K quant blocks, demand paging fault-around 16. '
)

TESTS = [
    'AI OS is up.',
    'Hello 世界! 123',
    'Transformer: RoPE + SwiGLU',
    'the quick brown fox',
    '中文分词 456',
    'aish shell runs on x86_64.',
]


def train_bpe(corpus, nm):
    pieces = pretokenize(to_bl(corpus))
    vocab = set()
    for p in pieces:
        vocab.update(p)
    merges = []
    cur = [list(p) for p in pieces]
    for _ in range(nm):
        freq = {}
        for word in cur:
            for a, b in zip(word, word[1:]):
                freq[(a, b)] = freq.get((a, b), 0) + 1
        if not freq:
            break
        pair = min(freq, key=lambda k: (-freq[k], k))
        if freq[pair] < 1:
            break
        merged = pair[0] + pair[1]
        merges.append(pair)
        vocab.add(merged)
        nxt = []
        for word in cur:
            out, i = [], 0
            while i < len(word):
                if i + 1 < len(word) and (word[i], word[i + 1]) == pair:
                    out.append(merged); i += 2
                else:
                    out.append(word[i]); i += 1
            nxt.append(out)
        cur = nxt
    return merges, sorted(vocab)


def encode(text, tokens, ranks):
    idx = {t: i for i, t in enumerate(tokens)}
    out = []
    for piece in pretokenize(to_bl(text)):
        word = list(piece)
        while len(word) >= 2:
            best, br = None, 10 ** 9
            for i in range(len(word) - 1):
                r = ranks.get((word[i], word[i + 1]), 10 ** 9)
                if r < br:
                    br, best = r, i
            if best is None or br >= 10 ** 9:
                break
            word[best:best + 2] = [word[best] + word[best + 1]]
        for w in word:
            out.append(idx[w])
    return out


def decode(ids, tokens):
    return from_bl(''.join(tokens[i] for i in ids))


# ---- GGUF 写入 ----
def s(x):
    b = x.encode('utf-8')
    return struct.pack('<Q', len(b)) + b


def u32(x): return struct.pack('<I', x)
def f32(x): return struct.pack('<f', x)
def i32(x): return struct.pack('<i', x)


def main():
    os.makedirs(BUILD, exist_ok=True)
    merges, vocab = train_bpe(TRAIN, NMERGE)
    ranks = {p: i for i, p in enumerate(merges)}
    # 词表顺序：单字符（按 byte-level 码点排序）在前，合并结果按 rank 顺序
    singles = sorted(c for c in vocab if len(c) == 1)
    others = [a + b for a, b in merges]
    tokens = singles + others
    assert len(set(tokens)) == len(tokens)
    bos, eos, unk = 1, 2, 0
    print('vocab=%d merges=%d' % (len(tokens), len(merges)))
    for t in TESTS:
        ids = encode(t, tokens, ranks)
        back = decode(ids, tokens)
        assert back == t, (t, back)
        print('  %-32s -> %d tokens' % (repr(t), len(ids)))

    scores = [float(-r) for r in range(len(tokens))]
    types = [1] * len(tokens)   # 1 = NORMAL
    merges_str = [a + ' ' + b for a, b in merges]

    def arr_str(items):
        return (u32(V_ARRAY) + u32(V_STR) + struct.pack('<Q', len(items)) +
                b''.join(s(x) for x in items))

    def arr_f32(items):
        return (u32(V_ARRAY) + u32(V_F32) + struct.pack('<Q', len(items)) +
                b''.join(f32(x) for x in items))

    def arr_i32(items):
        return (u32(V_ARRAY) + u32(V_I32) + struct.pack('<Q', len(items)) +
                b''.join(i32(x) for x in items))

    kv = [
        s('general.architecture') + u32(V_STR) + s('ai-bpe-tokenizer'),
        s('general.alignment') + u32(V_U32) + u32(ALIGN),
        s('tokenizer.ggml.model') + u32(V_STR) + s('gpt2'),
        s('tokenizer.ggml.tokens') + arr_str(tokens),
        s('tokenizer.ggml.scores') + arr_f32(scores),
        s('tokenizer.ggml.merges') + arr_str(merges_str),
        s('tokenizer.ggml.token_type') + arr_i32(types),
        s('tokenizer.ggml.bos_token_id') + u32(V_U32) + u32(bos),
        s('tokenizer.ggml.eos_token_id') + u32(V_U32) + u32(eos),
        s('tokenizer.ggml.unk_token_id') + u32(V_U32) + u32(unk),
        s('tokenizer.ggml.add_bos_token') + u32(V_BOOL) + struct.pack('<B', 0),
    ]

    # 1 张 F32 张量，让它是个"真模型文件"
    data = bytearray()
    while len(data) % ALIGN:
        data.append(0)
    toff = len(data)
    for v in (0.5, 1.5, 2.5, 3.5):
        data += f32(v)
    tensor = (s('token_embeddings.weight') + u32(2) +
              struct.pack('<Q', 4) + struct.pack('<Q', 1) +
              u32(0) + struct.pack('<Q', toff))
    out = bytearray()
    out += struct.pack('<4sIQQ', b'GGUF', 3, 1, len(kv))
    for k in kv:
        out += k
    out += tensor
    while len(out) % ALIGN:
        out.append(0)
    out += data
    open(OUT, 'wb').write(out)
    print('%s: %d bytes, kv=%d' % (os.path.basename(OUT), len(out), len(kv)))

    with open(REF, 'w', encoding='utf-8') as fp:
        fp.write('/* 由 tools/make_bpe_gguf.py 生成；独立 Python BPE 参考，勿手改 */\n')
        fp.write('#ifndef AI_BPE_REF_H\n#define AI_BPE_REF_H\n')
        fp.write('#define AI_BPE_NTESTS %d\n#define AI_BPE_MAXIDS 64\n'
                 '#define AI_BPE_NVOCAB %d\n#define AI_BPE_NMERGES %d\n'
                 % (len(TESTS), len(tokens), len(merges)))
        fp.write('#define AI_BPE_BOS %d\n#define AI_BPE_EOS %d\n'
                 '#define AI_BPE_UNK %d\n' % (bos, eos, unk))
        fp.write('static const char *ai_bpe_tests[AI_BPE_NTESTS] = {\n')
        for t in TESTS:
            fp.write('  "%s",\n' % t.replace('\\', '\\\\').replace('"', '\\"'))
        fp.write('};\n')
        fp.write('static const struct { int n; int ids[AI_BPE_MAXIDS]; } '
                 'ai_bpe_expected[AI_BPE_NTESTS] = {\n')
        for t in TESTS:
            ids = encode(t, tokens, ranks)
            assert len(ids) < 64
            fp.write('  { %d, { %s } },\n' % (len(ids), ', '.join(str(i) for i in ids)))
        fp.write('};\n#endif\n')
    print('wrote', REF)


if __name__ == '__main__':
    main()
