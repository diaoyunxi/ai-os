# ggml 上游量化层（vendored）

本目录包含从 [ggml-org/ggml](https://github.com/ggml-org/ggml) 直接复制、
**未做任何修改**的量化层源码及其编译依赖：

- 来源 commit：`1b7fc2e968acd728a254926a97e673ce375e0942`
- 许可：MIT，见 `LICENSE`
- 文件清单：
  - `src/ggml-quants.c` —— 上游参考量化/反量化实现（Q4_0/Q8_0/Q2_K/Q4_K/Q6_K/IQ4_NL 等）
  - `src/ggml-quants.h`、`src/ggml-common.h`、`src/ggml-impl.h`
  - `src/ggml-cpu/ggml-cpu-impl.h`
  - `src/ggml-cpu/quants.c` —— 上游 CPU 后端量化点积算子（27 个 `*_generic`）
  - `src/ggml-cpu/quants.h`、`simd-mappings.h`、`vec.h`、`arch-fallback.h`
  - `include/ggml.h`、`include/ggml-alloc.h`、`include/ggml-backend.h`、
    `include/ggml-cpu.h`、`include/gguf.h`

## P14 追加：ggml-base 本体（同 commit，仍未修改）

- `src/ggml.c`（8470 行）、`src/ggml-alloc.c`、`src/ggml-backend.cpp`
  （3245 行）、`src/ggml-threading.cpp`
- `src/ggml-backend-impl.h`、`src/ggml-threading.h`
- `include/ggml-version.h`：上游 `ggml-version.h.in` + CMake 配置的等价生成物

原先"其余部分依赖完整 hosted C++ 运行时"的判断已被推翻：用 AI OS 的
mini-std（`unordered_set` 区间 insert/erase、`NULL=nullptr`）与
`-fno-exceptions -fno-rtti -nostdinc++`，这些上游源码可直接交叉到目标 ABI。
`-DGGML_CPU_GENERIC` 仍选中 27 个标量 `*_generic` 点积实现，两张查找表由
`user/ggml_vecdot_tables.c` 提供；`user/ggml_base_compat.c` 给无进程概念的
调试反追踪 / 对齐分配 / meta 后端打如实失败的桩。详见主 README 的 P14 段。

单独使用量化层（不链接 ggml.c 本体）时，`user/ggml_upstream_glue.c` 由
上游 `type_traits` 表派生 4 个元数据符号与 `ggml_abort` 桩；链接本体时用
`-DAI_GGML_BASE_PRESENT` 关掉这段，由上游 ggml.c 自己提供。

## P15 追加：ggml-cpu 后端本体（同 commit，仍未修改）

`src/ggml-cpu/` 下新增 `ggml-cpu.c`(4141 行)、`ggml-cpu.cpp`(824 行)、
`ops.cpp`(13018 行)、`traits.cpp`、`vec.cpp`、`unary-ops.cpp`、
`binary-ops.cpp`、`amx/*`、`tiled/*` 与依赖头。上游 CMake 的
`_GNU_SOURCE` 与 `GGML_CPU_GENERIC` 编译定义照用；`repack.cpp` 为可选
`GGML_USE_CPU_REPACK` 特性，其内核依赖 arch/x86 SIMD 变体，基线 ISA 下
不链接。上游 `ggml_graph_plan()` / `ggml_graph_compute()` 现在在 AI OS
ring3 真实执行 7 节点计算图，见主 README 的 P15 段。

## P16 追加：上游 gguf.cpp 加载器（同 commit，仍未修改）

`src/gguf.cpp`(1752 行) 与 `include/gguf.h`(212 行) 接入。
`gguf_init_from_buffer` / `gguf_init_from_file` 在 AI OS ring3 真实解析
90 KV / 90 张量量级的 GGUF，与独立 Python 规范解析逐项比对。
该单元是唯一以 `-fexceptions` 编译的上游文件，异常 ABI 由本系统
`cxxabi.cpp` 降级桩提供；详见主 README 的 P16 段。

## 验证链路

1. `tools/make_ggml_upstream_ref.py`：用宿主 gcc 编译同一份上游源码与
   glue，跑 10 种 `quantize_row_*_ref` → `dequantize_row_*`，生成
   `user/ggml_upstream_ref.h` 的组合校验和。
2. `make test-ggml-upstream`：让上游源码改用 **AI OS 的 libm 子集**编译，
   在宿主跑同一组量化，与参考逐项比对（10/10）。
3. `tools/ci-cross-check.sh`：把上游源码、glue、`user/ggml_upstream_test.c`
   交叉编译进 `gguf_infer.elf`，校验目标 ABI（ET_EXEC / 0x400000 /
   无未定义符号 / 基线 ISA）。
4. QEMU 实机开机在 ring3 打印 `ggml upstream quants: PASS (10/10)`，
   CI 冒烟硬断言该标记。
