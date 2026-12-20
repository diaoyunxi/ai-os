#!/usr/bin/env python3
"""P16：为「上游 gguf.cpp 加载器」生成独立 Python 解析参考。

直接按 GGUF v3 规范用 struct 解析真实 GGUF 文件，不调用任何 C/ggml 代码。
产出 user/gguf_upstream_ref.h，供宿主回归与 AI OS ring3 探针逐项比对：
版本 / KV 数 / 张量数 / 指定 KV 值 / 指定张量的 type、ne、size、offset /
data_offset。
"""
import struct, sys

SRC = "build/tiny_llama_a.gguf"
ALIGN = 32

GGUF_TYPE = {0:"UINT8",1:"INT8",2:"UINT16",3:"INT16",4:"UINT32",5:"INT32",
             6:"FLOAT32",7:"BOOL",8:"STRING",9:"ARRAY",10:"UINT64",11:"INT64",
             12:"FLOAT64"}
FMT = {0:"<B",1:"<b",2:"<H",3:"<h",4:"<I",5:"<i",6:"<f",7:"<?",
       10:"<Q",11:"<q",12:"<d"}

d = open(SRC,"rb").read()
pos = 0
def take(fmt):
    global pos
    n = struct.calcsize(fmt)
    v = struct.unpack_from(fmt, d, pos)[0]
    pos += n
    return v
def read_val(t):
    global pos
    if t == 8:
        n = take("<Q"); s = d[pos:pos+n].decode("utf-8"); pos += n; return s
    if t == 9:
        et = take("<I"); n = take("<Q")
        return [read_val(et) for _ in range(n)]
    return take(FMT[t])

magic, ver, nt, nkv = take("<I"), take("<I"), take("<Q"), take("<Q")
assert magic == 0x46554747, hex(magic)
kv = {}
kvtype = {}
arr_elem_types = {}
for _ in range(nkv):
    kn = take("<Q"); k = d[pos:pos+kn].decode("utf-8"); pos += kn
    t = take("<I")
    if t == 9:
        et = take("<I"); an = take("<Q")
        arr_elem_types[k] = et
        kv[k] = [read_val(et) for _ in range(an)]
    else:
        kv[k] = read_val(t)
    kvtype[k] = t
tensors = []
for _ in range(nt):
    nn = take("<Q"); name = d[pos:pos+nn].decode("utf-8"); pos += nn
    ndim = take("<I")
    ne = [take("<Q") for _ in range(ndim)]
    typ = take("<I"); off = take("<Q")
    tensors.append((name, ne, typ, off))
data_off = (pos + ALIGN - 1) & ~(ALIGN - 1)
# 与 gguf.cpp 一致：仅当有张量时用 alignment 补齐
if not tensors: data_off = pos

# 类型字节数（ggml_type_size / ggml_blck_size 的 Python 等价）
BLK = {0:1, 1:32, 2:32, 3:32, 6:32, 7:32, 8:32, 9:32, 10:32, 11:32,
       12:256, 13:256, 14:256, 15:256, 16:256, 17:256, 18:256, 19:256}
TSZ = {0:4, 1:18, 2:20, 3:18, 6:84, 7:84, 8:4, 9:4, 10:36, 11:36,
       12:2, 13:2}
def tensor_size(ne, typ):
    if typ not in TSZ: return None
    nel = 1
    for x in ne: nel *= x
    blk = BLK.get(typ, 1)
    return (nel // blk) * TSZ[typ]

keys = sorted(kv.keys())
want_keys = keys[:12]   # 覆盖 str / u32 / f32 / arr 多种 KV 类型
want_tensors = [t[0] for t in tensors[:8]]

def cstr(s):
    return '"' + s.replace("\\","\\\\").replace('"','\\"') + '"'

h = ["/* 由 tools/make_gguf_upstream_ref.py 自动生成：独立 Python GGUF 规范解析。",
     "   请勿手工编辑；生成脚本不调用任何 C / ggml 代码。 */",
     "#ifndef AI_GGUF_UPSTREAM_REF_H", "#define AI_GGUF_UPSTREAM_REF_H",
     "#define AI_GU_REF_VERSION %d" % ver,
     "#define AI_GU_REF_N_KV %d" % nkv,
     "#define AI_GU_REF_N_TENSORS %d" % nt,
     "#define AI_GU_REF_DATA_OFF %dULL" % data_off,
     "#define AI_GU_REF_N_WANT_KEYS %d" % len(want_keys),
     "#define AI_GU_REF_N_WANT_TENSORS %d" % len(want_tensors),
     "static const char *ai_gu_ref_keys[%d] = { %s };" % (len(want_keys), ", ".join(cstr(k) for k in want_keys)),
     ]
gtypes = [kvtype[k] for k in want_keys]
h.append("static const int ai_gu_ref_key_gtypes[%d] = { %s };" %
         (len(want_keys), ", ".join(str(x) for x in gtypes)))
for i, k in enumerate(want_keys):
    v = kv[k]; t = gtypes[i]
    # C 侧 switch 会编译全部 case，故每个 i 都生成四类占位变量
    num = float(v) if not isinstance(v, (str, list)) else 0.0
    sval = v if t == 8 else ""
    arrn = len(v) if t == 9 else 0
    arrt = arr_elem_types.get(k, -1)
    h.append("static const double ai_gu_ref_kv_num_%d = %.17g;" % (i, num))
    h.append("static const char *ai_gu_ref_kv_str_%d = %s;" % (i, cstr(sval)))
    h.append("static const int ai_gu_ref_kv_arrn_%d = %d;" % (i, arrn))
    h.append("static const int ai_gu_ref_kv_arrt_%d = %d;" % (i, arrt))
h.append("static const char *ai_gu_ref_tensors[%d] = { %s };" % (len(want_tensors), ", ".join(cstr(t) for t in want_tensors)))
for i, t in enumerate(want_tensors):
    name, ne, typ, off = next(x for x in tensors if x[0] == t)
    h.append("static const int ai_gu_ref_ttype_%d = %d;" % (i, typ))
    h.append("static const int ai_gu_ref_tndim_%d = %d;" % (i, len(ne)))
    h.append("static const unsigned long long ai_gu_ref_tne_%d[4] = { %s };" %
             (i, ", ".join(str(x) for x in (ne + [1]*4)[:4])))
    h.append("static const unsigned long long ai_gu_ref_toff_%d = %dULL;" % (i, off))
    sz = tensor_size(ne, typ)
    h.append("static const unsigned long long ai_gu_ref_tsize_%d = %dULL;" % (i, sz if sz is not None else 0))
h.append("#endif")
open("user/gguf_upstream_ref.h","w").write("\n".join(h)+"\n")
print("gguf upstream ref: ver=%d kv=%d tensors=%d data_off=%d want_keys=%d want_tensors=%d" %
      (ver, nkv, nt, data_off, len(want_keys), len(want_tensors)))
