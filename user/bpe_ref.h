/* 由 tools/make_bpe_gguf.py 生成；独立 Python BPE 参考，勿手改 */
#ifndef AI_BPE_REF_H
#define AI_BPE_REF_H
#define AI_BPE_NTESTS 6
#define AI_BPE_MAXIDS 64
#define AI_BPE_NVOCAB 164
#define AI_BPE_NMERGES 90
#define AI_BPE_BOS 1
#define AI_BPE_EOS 2
#define AI_BPE_UNK 0
static const char *ai_bpe_tests[AI_BPE_NTESTS] = {
  "AI OS is up.",
  "Hello 世界! 123",
  "Transformer: RoPE + SwiGLU",
  "the quick brown fox",
  "中文分词 456",
  "aish shell runs on x86_64.",
};
static const struct { int n; int ids[AI_BPE_MAXIDS]; } ai_bpe_expected[AI_BPE_NTESTS] = {
  { 8, { 76, 65, 75, 65, 79, 65, 84, 4 } },
  { 9, { 132, 101, 72, 63, 71, 69, 0, 65, 118 } },
  { 5, { 146, 123, 136, 100, 139 } },
  { 13, { 97, 65, 94, 40, 81, 65, 33, 96, 54, 45, 65, 89, 55 } },
  { 13, { 99, 73, 62, 72, 67, 61, 68, 66, 64, 58, 70, 65, 120 } },
  { 18, { 155, 65, 50, 78, 92, 65, 49, 98, 50, 65, 46, 45, 65, 55, 122, 31, 121, 4 } },
};
#endif
