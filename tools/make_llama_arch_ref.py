#!/usr/bin/env python3
"""P19：为「上游 llama-arch.cpp」生成独立语义参考。

不编译、不调用任何 C / ggml / llama 代码；直接按 GGUF/llama.cpp 规范从
**未修改的上游源码文本**解析：
  - llama-arch.h 的 4 个枚举（llm_arch / llm_kv / llm_tensor /
    llm_tensor_layer）与 ggml.h 的 enum ggml_op（含显式赋值）
  - llama-arch.cpp 的 4 张静态表（LLM_ARCH_NAMES / LLM_KV_NAMES /
    LLM_TENSOR_NAMES / LLM_TENSOR_INFOS）
  - 7 个分类函数的 switch case 集合与 default 返回值
再用纯 Python 实现 ::format 的 %s/%d 替换，算出期望字符串。

产物 user/llama_arch_ref.h 供宿主回归与 AI OS ring3 实机共用。
"""
import os, re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ARCH_H = os.path.join(ROOT, 'third_party/llama.cpp/src/llama-arch.h')
ARCH_C = os.path.join(ROOT, 'third_party/llama.cpp/src/llama-arch.cpp')
GGML_H = os.path.join(ROOT, 'third_party/ggml/include/ggml.h')
REF = os.path.join(ROOT, 'user', 'llama_arch_ref.h')

h = open(ARCH_H, encoding='utf-8').read()
c = open(ARCH_C, encoding='utf-8').read()
g = open(GGML_H, encoding='utf-8').read()

def enum_items(src, name):
    m = re.search(r'enum\s+' + name + r'\s*\{(.*?)\};', src, re.S)
    body = re.sub(r'/\*.*?\*/|//[^\n]*', '', m.group(1), flags=re.S)
    out, val = {}, 0
    for part in body.split(','):
        part = re.sub(r'//[^\n]*', '', part).strip()
        if not part: continue
        if '=' in part:
            k, v = part.split('=', 1)
            k = k.strip()
            v = v.strip()
            try: val = int(v, 0)
            except ValueError:
                mm = re.match(r'(\w+)\s*\+\s*(\d+)', v)
                if mm and mm.group(1) in out: val = out[mm.group(1)] + int(mm.group(2))
                else: raise ValueError('enum expr ' + v)
        else:
            k = part
        out[k] = val; val += 1
    return out

ARCH = enum_items(h, 'llm_arch')
KV = enum_items(h, 'llm_kv')
TENSOR = enum_items(h, 'llm_tensor')
LAYER = enum_items(h, 'llm_tensor_layer')
OP = enum_items(g, 'ggml_op')

def table(name, pat):
    m = re.search(r'static const std::map<[^>]+> ' + name + r' = \{(.*?)\n\};', c, re.S)
    assert m, name
    return re.findall(pat, m.group(1))

ARCH_NAMES = table('LLM_ARCH_NAMES', r'\{ (LLM_ARCH_\w+),\s*"([^"]*)"')
KV_NAMES = table('LLM_KV_NAMES', r'\{ (LLM_KV_\w+),\s*"([^"]*)"')
TENSOR_NAMES = table('LLM_TENSOR_NAMES', r'\{ (LLM_TENSOR_\w+),\s*"([^"]*)"')
TENSOR_INFOS = table('LLM_TENSOR_INFOS',
    r'\{(LLM_TENSOR_\w+),\s*\{(LLM_TENSOR_LAYER_\w+),\s*(GGML_OP_\w+)\}\}')

def func_true_set(fn):
    m = re.search(r'^bool\s+' + re.escape(fn) + r'\([^)]*\)\s*\{(.*?)^\}',
                  c, re.S | re.M)
    assert m, fn
    body = re.sub(r'//[^\n]*|/\*.*?\*/', '', m.group(1), flags=re.S)
    sw = re.search(r'switch.*?\{(.*)\n\s*\}', body, re.S)
    body = sw.group(1) if sw else body
    cases = re.findall(r'case\s+(LLM_ARCH_\w+)\s*:', body)
    # 找出 default 分支的返回值
    dm = re.search(r'default\s*:\s*return\s+(true|false)', body)
    default_true = dm and dm.group(1) == 'true'
    # case 组的返回值（第一个 return）
    rm = re.search(r'return\s+(true|false)\s*;', body)
    case_true = rm and rm.group(1) == 'true'
    if default_true:
        return set(ARCH) - set(cases) if not case_true else set(ARCH)
    return set(cases) if case_true else set()

FUNCS = ['llm_arch_is_recurrent', 'llm_arch_is_hybrid', 'llm_arch_is_diffusion',
         'llm_arch_supports_rs_rollback', 'llm_arch_supports_mixed_batch',
         'llm_arch_supports_sm_tensor', 'llm_arch_mmid_down_bf16',
         'llama_arch_supports_save']
TRUESET = {f: func_true_set(f) for f in FUNCS}

N = len(ARCH)
name_by_val = ['unknown'] * N
for k, v in ARCH_NAMES:
    if k in ARCH and ARCH[k] < N: name_by_val[ARCH[k]] = v

def fmt_apply(s, *args):
    """纯 Python 重实现上游 ::format 对本阶段格式串的 %s/%d 语义。"""
    it = iter(args)
    def sub(m):
        t = m.group(0)
        if t == '%s': return str(next(it))
        if t == '%d': return str(next(it))
        raise ValueError('unexpected format ' + t)
    return re.sub(r'%[sd]', sub, s)

def cstr(s):
    return '"' + s.replace('\\', '\\\\').replace('"', '\\"') + '"'

def emit_arr(name, vals, typ='unsigned', fmt=str):
    return 'static const %s %s[%d] = { %s };\n' % (
        typ, name, len(vals), ', '.join(fmt(v) for v in vals))

# ---- 选择有代表性的 KV / 张量做期望字符串，覆盖有无占位符两类 ----
KV_SEL = [k for k, f in KV_NAMES if k in KV and '%s' in f][:24] + \
         [k for k, f in KV_NAMES if k in KV and '%s' not in f][:8]
KV_FMT = dict(KV_NAMES)
kv_keys = [KV[k] for k in KV_SEL]
kv_want = [fmt_apply(KV_FMT[k], name_by_val[ARCH['LLM_ARCH_LLAMA']]) for k in KV_SEL]
kv_want_q = [fmt_apply(KV_FMT[k], name_by_val[ARCH['LLM_ARCH_QWEN3']]) for k in KV_SEL]

TN_SEL = [k for k, f in TENSOR_NAMES if k in TENSOR and f.count('%d') == 1][:20] + \
         [k for k, f in TENSOR_NAMES if k in TENSOR and f.count('%d') == 0][:10] + \
         [k for k, f in TENSOR_NAMES if k in TENSOR and f.count('%d') == 2][:3]
TN_FMT = dict(TENSOR_NAMES)
tn_keys = [TENSOR[k] for k in TN_SEL]
tn_want = [fmt_apply(TN_FMT[k], 3, 1) for k in TN_SEL]
tn_want_suf = [fmt_apply(TN_FMT[k], 2, 1) + '.weight' for k in TN_SEL]

TI_SEL = [k for k, _, _ in TENSOR_INFOS if k in TENSOR][:24]
TI = {k: (LAYER[l], OP[o]) for k, l, o in TENSOR_INFOS if k in TENSOR and l in LAYER and o in OP}
ti_keys = [TENSOR[k] for k in TI_SEL]
ti_layer = [TI[k][0] for k in TI_SEL]
ti_op = [TI[k][1] for k in TI_SEL]

out = ['/* 由 tools/make_llama_arch_ref.py 自动生成：独立解析上游源码文本的语义参考。',
       '   请勿手工编辑；生成脚本不编译、不调用任何 C / ggml / llama 代码。 */',
       '#ifndef AI_LLAMA_ARCH_REF_H', '#define AI_LLAMA_ARCH_REF_H',
       '#define AI_P19_N_ARCH %d' % N,
       '#define AI_P19_N_KV %d' % len(KV),
       '#define AI_P19_N_TENSOR %d' % len(TENSOR),
       '#define AI_P19_N_ARCH_NAMES %d' % len(ARCH_NAMES),
       '#define AI_P19_N_KV_NAMES %d' % len(KV_NAMES),
       '#define AI_P19_N_TENSOR_NAMES %d' % len(TENSOR_NAMES),
       '#define AI_P19_N_TENSOR_INFOS %d' % len(TENSOR_INFOS),
       '#define AI_P19_ARCH_LLAMA %d' % ARCH['LLM_ARCH_LLAMA'],
       '#define AI_P19_ARCH_QWEN3 %d' % ARCH['LLM_ARCH_QWEN3'],
       '#define AI_P19_ARCH_UNKNOWN %d' % ARCH['LLM_ARCH_UNKNOWN'],
       '#define AI_P19_KVSEL %d' % len(KV_SEL),
       '#define AI_P19_TNSEL %d' % len(TN_SEL),
       '#define AI_P19_TISEL %d' % len(TI_SEL)]
out.append('static const char * const ai_p19_arch_names[%d] = { %s };\n' %
           (N, ', '.join(cstr(x) for x in name_by_val)))
out.append(emit_arr('ai_p19_kv_keys', kv_keys))
out.append('static const char * const ai_p19_kv_want_llama[%d] = { %s };\n' %
           (len(kv_want), ', '.join(cstr(x) for x in kv_want)))
out.append('static const char * const ai_p19_kv_want_qwen3[%d] = { %s };\n' %
           (len(kv_want_q), ', '.join(cstr(x) for x in kv_want_q)))
out.append(emit_arr('ai_p19_tn_keys', tn_keys))
out.append('static const char * const ai_p19_tn_want[%d] = { %s };\n' %
           (len(tn_want), ', '.join(cstr(x) for x in tn_want)))
out.append('static const char * const ai_p19_tn_want_suf[%d] = { %s };\n' %
           (len(tn_want_suf), ', '.join(cstr(x) for x in tn_want_suf)))
out.append(emit_arr('ai_p19_ti_keys', ti_keys))
out.append(emit_arr('ai_p19_ti_layer', ti_layer))
out.append(emit_arr('ai_p19_ti_op', ti_op))
for f in FUNCS:
    arr = [1 if k in TRUESET[f] else 0 for k, _ in sorted(ARCH.items(), key=lambda x: x[1])]
    out.append(emit_arr('ai_p19_true_' + f, arr))
out.append('#endif')
open(REF, 'w', encoding='utf-8').write('\n'.join(out) + '\n')
print('llama arch ref: %d arch, %d kv, %d tensor, %d tensor_infos' %
      (N, len(KV), len(TENSOR), len(TENSOR_INFOS)))
print('  selected: %d KV names, %d tensor names, %d tensor infos, %d classifiers' %
      (len(KV_SEL), len(TN_SEL), len(TI_SEL), len(FUNCS)))
for f in FUNCS: print('  %s: %d true' % (f, len(TRUESET[f])))
