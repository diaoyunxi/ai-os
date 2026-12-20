/* 由 tools/make_gguf_upstream_ref.py 自动生成：独立 Python GGUF 规范解析。
   请勿手工编辑；生成脚本不调用任何 C / ggml 代码。 */
#ifndef AI_GGUF_UPSTREAM_REF_H
#define AI_GGUF_UPSTREAM_REF_H
#define AI_GU_REF_VERSION 3
#define AI_GU_REF_N_KV 21
#define AI_GU_REF_N_TENSORS 21
#define AI_GU_REF_DATA_OFF 2016ULL
#define AI_GU_REF_N_WANT_KEYS 12
#define AI_GU_REF_N_WANT_TENSORS 8
static const char *ai_gu_ref_keys[12] = { "ai.dim", "ai.eos_token", "ai.max_steps", "ai.n_ff", "ai.n_head", "ai.n_layer", "ai.prompt_token", "ai.rope_theta", "ai.t_array_u32", "ai.t_bool", "ai.t_f64", "ai.t_i16" };
static const int ai_gu_ref_key_gtypes[12] = { 4, 4, 4, 4, 4, 4, 4, 6, 9, 7, 12, 3 };
static const double ai_gu_ref_kv_num_0 = 64;
static const char *ai_gu_ref_kv_str_0 = "";
static const int ai_gu_ref_kv_arrn_0 = 0;
static const int ai_gu_ref_kv_arrt_0 = -1;
static const double ai_gu_ref_kv_num_1 = 1;
static const char *ai_gu_ref_kv_str_1 = "";
static const int ai_gu_ref_kv_arrn_1 = 0;
static const int ai_gu_ref_kv_arrt_1 = -1;
static const double ai_gu_ref_kv_num_2 = 6;
static const char *ai_gu_ref_kv_str_2 = "";
static const int ai_gu_ref_kv_arrn_2 = 0;
static const int ai_gu_ref_kv_arrt_2 = -1;
static const double ai_gu_ref_kv_num_3 = 96;
static const char *ai_gu_ref_kv_str_3 = "";
static const int ai_gu_ref_kv_arrn_3 = 0;
static const int ai_gu_ref_kv_arrt_3 = -1;
static const double ai_gu_ref_kv_num_4 = 4;
static const char *ai_gu_ref_kv_str_4 = "";
static const int ai_gu_ref_kv_arrn_4 = 0;
static const int ai_gu_ref_kv_arrt_4 = -1;
static const double ai_gu_ref_kv_num_5 = 2;
static const char *ai_gu_ref_kv_str_5 = "";
static const int ai_gu_ref_kv_arrn_5 = 0;
static const int ai_gu_ref_kv_arrt_5 = -1;
static const double ai_gu_ref_kv_num_6 = 3;
static const char *ai_gu_ref_kv_str_6 = "";
static const int ai_gu_ref_kv_arrn_6 = 0;
static const int ai_gu_ref_kv_arrt_6 = -1;
static const double ai_gu_ref_kv_num_7 = 10000;
static const char *ai_gu_ref_kv_str_7 = "";
static const int ai_gu_ref_kv_arrn_7 = 0;
static const int ai_gu_ref_kv_arrt_7 = -1;
static const double ai_gu_ref_kv_num_8 = 0;
static const char *ai_gu_ref_kv_str_8 = "";
static const int ai_gu_ref_kv_arrn_8 = 4;
static const int ai_gu_ref_kv_arrt_8 = 4;
static const double ai_gu_ref_kv_num_9 = 1;
static const char *ai_gu_ref_kv_str_9 = "";
static const int ai_gu_ref_kv_arrn_9 = 0;
static const int ai_gu_ref_kv_arrt_9 = -1;
static const double ai_gu_ref_kv_num_10 = 3333.3333333333335;
static const char *ai_gu_ref_kv_str_10 = "";
static const int ai_gu_ref_kv_arrn_10 = 0;
static const int ai_gu_ref_kv_arrt_10 = -1;
static const double ai_gu_ref_kv_num_11 = -257;
static const char *ai_gu_ref_kv_str_11 = "";
static const int ai_gu_ref_kv_arrn_11 = 0;
static const int ai_gu_ref_kv_arrt_11 = -1;
static const char *ai_gu_ref_tensors[8] = { "tok_embeddings.weight", "blk.0.attn_norm.weight", "blk.0.attn_q.weight", "blk.0.attn_k.weight", "blk.0.attn_v.weight", "blk.0.attn_o.weight", "blk.0.ffn_norm.weight", "blk.0.ffn_gate.weight" };
static const int ai_gu_ref_ttype_0 = 0;
static const int ai_gu_ref_tndim_0 = 2;
static const unsigned long long ai_gu_ref_tne_0[4] = { 64, 16, 1, 1 };
static const unsigned long long ai_gu_ref_toff_0 = 0ULL;
static const unsigned long long ai_gu_ref_tsize_0 = 4096ULL;
static const int ai_gu_ref_ttype_1 = 0;
static const int ai_gu_ref_tndim_1 = 1;
static const unsigned long long ai_gu_ref_tne_1[4] = { 64, 1, 1, 1 };
static const unsigned long long ai_gu_ref_toff_1 = 4096ULL;
static const unsigned long long ai_gu_ref_tsize_1 = 256ULL;
static const int ai_gu_ref_ttype_2 = 0;
static const int ai_gu_ref_tndim_2 = 2;
static const unsigned long long ai_gu_ref_tne_2[4] = { 64, 64, 1, 1 };
static const unsigned long long ai_gu_ref_toff_2 = 4352ULL;
static const unsigned long long ai_gu_ref_tsize_2 = 16384ULL;
static const int ai_gu_ref_ttype_3 = 0;
static const int ai_gu_ref_tndim_3 = 2;
static const unsigned long long ai_gu_ref_tne_3[4] = { 64, 64, 1, 1 };
static const unsigned long long ai_gu_ref_toff_3 = 20736ULL;
static const unsigned long long ai_gu_ref_tsize_3 = 16384ULL;
static const int ai_gu_ref_ttype_4 = 0;
static const int ai_gu_ref_tndim_4 = 2;
static const unsigned long long ai_gu_ref_tne_4[4] = { 64, 64, 1, 1 };
static const unsigned long long ai_gu_ref_toff_4 = 37120ULL;
static const unsigned long long ai_gu_ref_tsize_4 = 16384ULL;
static const int ai_gu_ref_ttype_5 = 0;
static const int ai_gu_ref_tndim_5 = 2;
static const unsigned long long ai_gu_ref_tne_5[4] = { 64, 64, 1, 1 };
static const unsigned long long ai_gu_ref_toff_5 = 53504ULL;
static const unsigned long long ai_gu_ref_tsize_5 = 16384ULL;
static const int ai_gu_ref_ttype_6 = 0;
static const int ai_gu_ref_tndim_6 = 1;
static const unsigned long long ai_gu_ref_tne_6[4] = { 64, 1, 1, 1 };
static const unsigned long long ai_gu_ref_toff_6 = 69888ULL;
static const unsigned long long ai_gu_ref_tsize_6 = 256ULL;
static const int ai_gu_ref_ttype_7 = 0;
static const int ai_gu_ref_tndim_7 = 2;
static const unsigned long long ai_gu_ref_tne_7[4] = { 64, 96, 1, 1 };
static const unsigned long long ai_gu_ref_toff_7 = 70144ULL;
static const unsigned long long ai_gu_ref_tsize_7 = 24576ULL;
#endif
