#ifndef AI_Q13_LAYOUT_H
#define AI_Q13_LAYOUT_H
/* P13 量化 Llama 模型的张量清单：C 工具与 Python 生成器共同遵守。
   dim=64, n_head=4, n_layer=2, n_ff=96, vocab=16。
   Q4_0 要求每行元素数是 32 的倍数：64 与 96 都满足。 */
#define Q13_DIM    64
#define Q13_NHEAD  4
#define Q13_NLAYER 2
#define Q13_NFF    96
#define Q13_VOCAB  16
#define Q13_NTENSOR 21

struct q13_item {
    const char *name;
    int   type;      /* 0 = F32, GGML_TYPE_Q4_0 = 2 */
    int   rows;
    int   n;
};
static const struct q13_item q13_layout[Q13_NTENSOR] = {
    { "tok_embeddings.weight",    0, Q13_VOCAB, Q13_DIM },
    { "blk.0.attn_norm.weight",   0, 1, Q13_DIM },
    { "blk.0.attn_q.weight",      2, Q13_DIM, Q13_DIM },
    { "blk.0.attn_k.weight",      2, Q13_DIM, Q13_DIM },
    { "blk.0.attn_v.weight",      2, Q13_DIM, Q13_DIM },
    { "blk.0.attn_o.weight",      2, Q13_DIM, Q13_DIM },
    { "blk.0.ffn_norm.weight",    0, 1, Q13_DIM },
    { "blk.0.ffn_gate.weight",    2, Q13_NFF, Q13_DIM },
    { "blk.0.ffn_up.weight",      2, Q13_NFF, Q13_DIM },
    { "blk.0.ffn_down.weight",    2, Q13_DIM, Q13_NFF },
    { "blk.1.attn_norm.weight",   0, 1, Q13_DIM },
    { "blk.1.attn_q.weight",      2, Q13_DIM, Q13_DIM },
    { "blk.1.attn_k.weight",      2, Q13_DIM, Q13_DIM },
    { "blk.1.attn_v.weight",      2, Q13_DIM, Q13_DIM },
    { "blk.1.attn_o.weight",      2, Q13_DIM, Q13_DIM },
    { "blk.1.ffn_norm.weight",    0, 1, Q13_DIM },
    { "blk.1.ffn_gate.weight",    2, Q13_NFF, Q13_DIM },
    { "blk.1.ffn_up.weight",      2, Q13_NFF, Q13_DIM },
    { "blk.1.ffn_down.weight",    2, Q13_DIM, Q13_NFF },
    { "out_norm.weight",          0, 1, Q13_DIM },
    { "output.weight",            2, Q13_VOCAB, Q13_DIM },
};
#endif
