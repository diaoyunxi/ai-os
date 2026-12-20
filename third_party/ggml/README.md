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

## 为什么只取这几份

`ggml-base` 的其余部分（`ggml.c`、`ggml.cpp`、`gguf.cpp` 等）依赖完整
hosted C++ 运行时（异常、RTTI、chrono/thread/mutex、libstdc++），当前
AI OS 用户态还没有这些。量化层与 CPU 后端的 `quants.c` 是纯 C、只需
libc/libm 子集，可以先用 AI OS 的交叉参数直接编译到目标 ABI；
`-DGGML_CPU_GENERIC` 选中 27 个标量 `*_generic` 点积实现，两张上游
要求的查找表由 `user/ggml_vecdot_tables.c` 提供。

上游量化层链接需要 4 个来自 `ggml.c` 的符号；`user/ggml_upstream_glue.c`
由上游客 `type_traits` 表派生出等量元数据与 `ggml_abort` 桩，不改动上游源码。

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
