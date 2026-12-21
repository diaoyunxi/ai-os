#!/usr/bin/env python3
"""P18：为「上游 llama-hparams.cpp」生成独立 Python 语义参考与 C 初始化宏。

不调用任何 C / ggml / llama 代码：按 llama.cpp 的 llama-hparams.cpp 中每个
方法的语义，用纯 Python 重算 3 份模型配置的全部期望值。同时由同一份配置
生成 C 侧的字段初始化宏（只含输入，is_swa_impl/is_recr_impl 仍由上游
set_swa_pattern/set_recr_pattern 自己算），避免两边手抄配置漂移。

产物：user/llama_hparams_ref.h
链路与既有阶段一致：Python 参考 -> 宿主回归 -> 交叉 ELF -> 实机硬断言。
"""
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REF = os.path.join(ROOT, 'user', 'llama_hparams_ref.h')
MAXL = 6          # 本阶段配置的最大 n_layer_all
U32 = (1 << 32) - 1

def u32(x): return x & U32

def cfg(**kw):
    d = dict(
        n_layer_all=6, n_layer_nextn=0, n_embd=64,
        n_embd_inp_impl=0, n_embd_inp_enc_impl=0, n_embd_out_impl=0,
        n_deepstack_layers=0,
        n_head_arr=[4]*MAXL, n_head_kv_arr=[4]*MAXL,
        n_ff_arr=[96]*MAXL, n_ff_exp_arr=[0]*MAXL, n_expert_used_arr=[0]*MAXL,
        n_embd_head_k_full=16, n_embd_head_v_full=16,
        n_embd_head_k_swa=8,  n_embd_head_v_swa=8,
        n_rot_full=32, n_rot_swa=16,
        n_embd_head_k_mla_impl=0, n_embd_head_v_mla_impl=0,
        rope_pattern=[1]*MAXL, kv_source_impl=list(range(MAXL)),
        is_indexer_full_impl=[0]*MAXL, router_layer=-1,
        rope_type=2, rope_sections=[0,0,0,0],
        swa_pattern=0, swa_dense_first=False,
        recr_pattern=0, recr_dense_first=False,
        ple_bits=[], ple_n_heads=0, ple_conv_kernel=0,
        ple_ngram_size=0, dsv4_hc_mult=0,
        wkv_head_size=0, token_shift_count=2,
        n_sconv_channels=0, n_shortconv_l_cache=0,
        n_cca_qk=0, ssm_d_conv=0, ssm_d_inner=0, ssm_n_group=0, ssm_d_state=0,
        n_embd_head_kda=0, n_embd_head_la=0,
    )
    d.update(kw)
    for k, v in d.items():
        if isinstance(v, list) and len(v) < MAXL and k != 'rope_sections':
            d[k] = list(v) + [v[-1] if v else 0] * (MAXL - len(v))
    return d

CFG = [
    # A：dense/SWA 混合 + M-RoPE + 变长 GQA + 专家
    cfg(n_layer_all=6, n_layer_nextn=1, n_embd=64,
        n_head_arr=[4,4,4,2,2,2], n_head_kv_arr=[4,2,1,2,1,1],
        n_ff_arr=[96,96,64,64,32,32], n_ff_exp_arr=[48,32,32,16,16,0],
        n_expert_used_arr=[0,2,4,1,3,0],
        rope_pattern=[1,1,0,1,0,1], kv_source_impl=[0,0,2,3,3,5],
        is_indexer_full_impl=[1,0,1,0,1,0], router_layer=3,
        rope_type=8, rope_sections=[16,16,8,8],
        swa_pattern=3, swa_dense_first=False,
        recr_pattern=2, recr_dense_first=True,
        ple_bits=[1,4], ple_n_heads=4, ple_conv_kernel=3,
        ple_ngram_size=2, dsv4_hc_mult=2,
        n_deepstack_layers=1, n_embd_inp_enc_impl=80, n_embd_out_impl=48,
        n_rot_full=32, n_rot_swa=16),
    # B：MLA + 短卷积 recurrent 状态 + 全 SWA + RoPE NEOX
    cfg(n_layer_all=4, n_layer_nextn=0, n_embd=32,
        n_head_arr=[8,8,4,4], n_head_kv_arr=[1,1,1,1],
        n_ff_arr=[64,64,32,32], n_ff_exp_arr=[0,0,0,0],
        n_expert_used_arr=[0,0,0,0],
        n_embd_head_k_full=24, n_embd_head_v_full=24,
        n_embd_head_k_swa=12, n_embd_head_v_swa=12,
        n_embd_head_k_mla_impl=64, n_embd_head_v_mla_impl=48,
        rope_pattern=[1,1,1,1], kv_source_impl=[0,1,2,3],
        rope_type=2, rope_sections=[0,0,0,0],
        swa_pattern=0, swa_dense_first=True,
        recr_pattern=3, recr_dense_first=False,
        n_shortconv_l_cache=4, ssm_d_conv=3, ssm_d_inner=16,
        ssm_n_group=2, ssm_d_state=8),
    # C：RWKV + IMROPE + 异形 KV 复用
    cfg(n_layer_all=5, n_layer_nextn=2, n_embd=48,
        n_head_arr=[6,6,3,3,3], n_head_kv_arr=[6,3,3,1,1],
        n_ff_arr=[72,72,48,48,24], n_ff_exp_arr=[24,24,12,12,0],
        n_expert_used_arr=[2,2,4,0,0],
        n_embd_head_k_full=8, n_embd_head_v_full=8,
        n_embd_head_k_swa=4, n_embd_head_v_swa=4,
        rope_pattern=[1,0,1,0,1], kv_source_impl=[0,0,0,3,3],
        rope_type=40, rope_sections=[8,8,8,8],
        swa_pattern=2, swa_dense_first=True,
        recr_pattern=0, recr_dense_first=False,
        wkv_head_size=16, token_shift_count=3,
        ple_bits=[0,2,3], ple_n_heads=2, ple_conv_kernel=0,
        n_embd_inp_impl=96, n_embd_out_impl=0),
]
N = len(CFG)

# ---------------- 独立按上游 cpp 语义重算 ----------------
def n_layer(c): return c['n_layer_all'] - c['n_layer_nextn']

def set_pattern(c, key, n_pattern, dense_first):
    nl = n_layer(c)
    out = [0]*MAXL
    for il in range(nl):
        if dense_first:
            out[il] = 1 if (n_pattern == 0 or il % n_pattern != 0) else 0
        else:
            out[il] = 1 if (n_pattern == 0 or il % n_pattern < n_pattern - 1) else 0
    return out

def compute(c):
    nl = n_layer(c); na = c['n_layer_all']
    swa = set_pattern(c, 'swa', c['swa_pattern'], c['swa_dense_first'])
    recr = set_pattern(c, 'recr', c['recr_pattern'], c['recr_dense_first'])
    def is_swa(il): return swa[il] != 0
    def n_head(il): return c['n_head_arr'][il]
    def n_head_kv(il): return c['n_head_kv_arr'][il]
    def n_gqa(il): return n_head(il)//n_head_kv(il) if n_head_kv(il) else 0
    def n_rot(il): return c['n_rot_swa'] if is_swa(il) else c['n_rot_full']
    def ehk(il): return c['n_embd_head_k_swa'] if is_swa(il) else c['n_embd_head_k_full']
    def ehv(il): return c['n_embd_head_v_swa'] if is_swa(il) else c['n_embd_head_v_full']
    def kgqa(il): return u32(ehk(il) * n_head_kv(il))
    def vgqa(il): return u32(ehv(il) * n_head_kv(il))
    def is_mla(): return c['n_embd_head_k_mla_impl'] != 0 and c['n_embd_head_v_mla_impl'] != 0
    def n_embd_inp():
        if c['n_embd_inp_impl'] > 0: return c['n_embd_inp_impl']
        v = c['n_embd']
        if c['n_deepstack_layers'] > 0: v += c['n_embd'] * c['n_deepstack_layers']
        return u32(v)
    def n_embd_r():
        if c['wkv_head_size']: return u32(c['token_shift_count'] * c['n_embd'])
        if c['n_sconv_channels']: return u32(c['n_sconv_channels'] * (c['n_shortconv_l_cache'] - 1))
        if c['n_shortconv_l_cache']: return u32(c['n_embd'] * (c['n_shortconv_l_cache'] - 1))
        if c['n_cca_qk']: return u32(2 * (c['ssm_d_conv'] - 1) * c['n_cca_qk'])
        if c['n_embd_head_kda']:
            d_inner = n_head(0) * c['n_embd_head_kda']
            return u32(3 * (c['ssm_d_conv'] - 1 if c['ssm_d_conv'] > 0 else 3) * d_inner)
        return u32((c['ssm_d_conv'] - 1 if c['ssm_d_conv'] > 0 else 0) *
                   (c['ssm_d_inner'] + 2*c['ssm_n_group']*c['ssm_d_state']))
    def n_embd_s():
        if c['wkv_head_size']: return u32(c['n_embd'] * c['wkv_head_size'])
        if c['n_cca_qk']: return u32(vgqa(0)//2)
        if c['n_embd_head_kda']: return u32(c['n_embd_head_kda']**2 * n_head(0))
        if c['n_embd_head_la']: return u32(c['n_embd_head_la']**2 * n_head(0))
        return u32(c['ssm_d_state'] * c['ssm_d_inner'])
    def ple_conv_state():
        if c['ple_n_heads'] == 0 or c['ple_conv_kernel'] == 0: return 0
        return u32((c['ple_conv_kernel'] - 1) * c['ple_ngram_size'] * c['dsv4_hc_mult'] * c['n_embd'])
    def n_pos_per_embd(): return 4 if c['rope_type'] in (8, 40) else 1
    def has_rope(il):
        if c['router_layer'] >= 0 and il == c['router_layer']: return 0
        return 1 if c['rope_pattern'][il] != 0 else 0
    def is_ple(il): return 1 if il in c['ple_bits'] else 0
    def kv_source(il): return c['kv_source_impl'][il]
    r = {'maxl': na, 'n_layer': nl}
    for name, fn in [('n_head', n_head), ('n_head_kv', n_head_kv),
                     ('n_ff', lambda il: c['n_ff_arr'][il]),
                     ('n_ff_exp', lambda il: c['n_ff_exp_arr'][il]),
                     ('n_expert_used', lambda il: c['n_expert_used_arr'][il]),
                     ('n_gqa', n_gqa), ('n_rot', n_rot),
                     ('n_embd_head_k', ehk), ('n_embd_head_v', ehv),
                     ('n_embd_k_gqa', kgqa), ('n_embd_v_gqa', vgqa),
                     ('is_swa', lambda il: int(is_swa(il))),
                     ('is_recr', lambda il: recr[il]),
                     ('is_ple', is_ple), ('has_rope', has_rope),
                     ('kv_source', kv_source),
                     ('has_kv', lambda il: int(kv_source(il) == il)),
                     ('is_indexer_full', lambda il: c['is_indexer_full_impl'][il])]:
        r[name] = [fn(il) for il in range(MAXL)]
    r['n_expert_used_max'] = max(r['n_expert_used'][:na])
    r['n_embd_k_gqa_max'] = max([kgqa(0)] + [kgqa(il) for il in range(na)])
    r['n_embd_v_gqa_max'] = max([vgqa(0)] + [vgqa(il) for il in range(na)])
    r['variable_k'] = int(any(kgqa(0) != kgqa(il) for il in range(na)))
    r['variable_v'] = int(any(vgqa(0) != vgqa(il) for il in range(na)))
    r['is_swa_any'] = int(any(swa[il] for il in range(na)))
    r['n_embd_inp'] = n_embd_inp()
    r['n_embd_inp_enc'] = c['n_embd_inp_enc_impl'] if c['n_embd_inp_enc_impl'] > 0 else n_embd_inp()
    r['n_embd_out'] = c['n_embd_out_impl'] if c['n_embd_out_impl'] > 0 else c['n_embd']
    r['n_pos_per_embd'] = n_pos_per_embd()
    r['use_mrope'] = int(c['rope_sections'][0] > 0 and c['rope_sections'][1] > 0)
    r['is_mla'] = int(is_mla())
    r['n_embd_head_k_mla'] = c['n_embd_head_k_mla_impl'] if is_mla() else ehk(0)
    r['n_embd_head_v_mla'] = c['n_embd_head_v_mla_impl'] if is_mla() else ehv(0)
    r['n_embd_r'] = n_embd_r()
    r['n_embd_s'] = n_embd_s()
    r['ple_conv_state'] = ple_conv_state()
    r['n_head0'] = n_head(0)
    return r

R = [compute(c) for c in CFG]

# ---------------- C 初始化宏（只含输入字段） ----------------
def emit_init(c, idx):
    L = ['    if (i == %d) {' % idx]
    scalars = [
        'n_layer_all','n_layer_nextn','n_embd','n_embd_inp_impl','n_embd_inp_enc_impl',
        'n_embd_out_impl','n_deepstack_layers','n_embd_head_k_full','n_embd_head_v_full',
        'n_embd_head_k_swa','n_embd_head_v_swa','n_rot_full','n_rot_swa',
        'n_embd_head_k_mla_impl','n_embd_head_v_mla_impl','router_layer',
        'ple_n_heads','ple_conv_kernel','ple_ngram_size','dsv4_hc_mult',
        'wkv_head_size','token_shift_count','n_sconv_channels','n_shortconv_l_cache',
        'n_cca_qk','ssm_d_conv','ssm_d_inner','ssm_n_group','ssm_d_state',
        'n_embd_head_kda','n_embd_head_la']
    for k in scalars:
        if c[k] != 0 or k in ('router_layer',):
            L.append('        h.%s = %d;' % (k, c[k]))
    L.append('        h.rope_type = (enum llama_rope_type) %d;' % c['rope_type'])
    arrays = [('n_head_arr','n_head_arr'), ('n_head_kv_arr','n_head_kv_arr'),
              ('n_ff_arr','n_ff_arr'), ('n_ff_exp_arr','n_ff_exp_arr'),
              ('n_expert_used_arr','n_expert_used_arr'),
              ('rope_pattern','rope_pattern'), ('kv_source_impl','kv_source_impl'),
              ('is_indexer_full_impl','is_indexer_full_impl')]
    for key, _ in arrays:
        for il, v in enumerate(c[key][:c['n_layer_all']]):
            L.append('        h.%s[%d] = %d;' % (key, il, v))
    for j, v in enumerate(c['rope_sections']):
        L.append('        h.rope_sections[%d] = %d;' % (j, v))
    for il in c['ple_bits']:
        L.append('        h.is_ple_impl.set(%d);' % il)
    L.append('        *swa_p = %d; *swa_df = %s; *recr_p = %d; *recr_df = %s;'
             % (c['swa_pattern'], 'true' if c['swa_dense_first'] else 'false',
                c['recr_pattern'], 'true' if c['recr_dense_first'] else 'false'))
    L.append('    }')
    return L

h = ['/* 由 tools/make_llama_hparams_ref.py 自动生成：独立 Python 语义参考。',
     '   请勿手工编辑；生成脚本不调用任何 C / ggml / llama 代码。 */',
     '#ifndef AI_LLAMA_HPARAMS_REF_H', '#define AI_LLAMA_HPARAMS_REF_H',
     '#define AI_P18_CFG_N %d' % N, '#define AI_P18_MAXL %d' % MAXL,
     '/* C 侧初始化：只写输入字段；is_swa_impl / is_recr_impl 仍由上游',
     '   llama_hparams::set_swa_pattern / set_recr_pattern 真实计算。 */',
     'static inline void ai_p18_init(int i, struct llama_hparams &h,',
     '    unsigned *swa_p, bool *swa_df, unsigned *recr_p, bool *recr_df) {']
for idx, c in enumerate(CFG): h += emit_init(c, idx)
h.append('}')
h.append('static const unsigned ai_p18_ref_maxl[%d] = { %s };' % (N, ', '.join(str(r['maxl']) for r in R)))
h.append('static const unsigned ai_p18_ref_n_layer[%d] = { %s };' % (N, ', '.join(str(r['n_layer']) for r in R)))
for name in ['n_head','n_head_kv','n_ff','n_ff_exp','n_expert_used','n_gqa','n_rot',
             'n_embd_head_k','n_embd_head_v','n_embd_k_gqa','n_embd_v_gqa',
             'is_swa','is_recr','is_ple','has_rope','kv_source','has_kv','is_indexer_full']:
    for idx, r in enumerate(R):
        h.append('static const unsigned ai_p18_ref_%s_%d[%d] = { %s };'
                 % (name, idx, MAXL, ', '.join(str(v) for v in r[name])))
SCALARS = ['n_expert_used_max','n_embd_k_gqa_max','n_embd_v_gqa_max','variable_k',
           'variable_v','is_swa_any','n_embd_inp','n_embd_inp_enc','n_embd_out',
           'n_pos_per_embd','use_mrope','is_mla','n_embd_head_k_mla',
           'n_embd_head_v_mla','n_embd_r','n_embd_s','ple_conv_state','n_head0']
for name in SCALARS:
    h.append('static const unsigned ai_p18_ref_%s[%d] = { %s };'
             % (name, N, ', '.join(str(r[name]) for r in R)))
h.append('#endif')
open(REF, 'w').write('\n'.join(h) + '\n')
print('llama hparams ref: %d configs, %d per-layer method groups, %d scalars' %
      (N, 18, len(SCALARS)))
for i, r in enumerate(R):
    print('  cfg%d: layers=%d/%d gqa_k_max=%d r=%d s=%d ple=%d' %
          (i, r['n_layer'], r['maxl'], r['n_embd_k_gqa_max'], r['n_embd_r'],
           r['n_embd_s'], r['ple_conv_state']))
