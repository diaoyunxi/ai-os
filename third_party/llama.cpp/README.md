# llama.cpp 上层源码（vendored）

本目录包含从 [ggml-org/llama.cpp](https://github.com/ggml-org/llama.cpp)
直接复制、**未做任何修改**的上层源码片段。

- 来源 commit：`d525f61eb8e29a431dcc4581c58bab40225d1fcb`
- 该 commit 由 `ggml-org/ggml` 仓库 `1b7fc2e` 的
  `scripts/sync-llama.last` 给出，与 `third_party/ggml/` 的 vendored
  commit **对齐**（llama.cpp 把 ggml 作为子模块同步）。
- 许可：MIT（见上游仓库 LICENSE）

文件清单：
- `include/llama.h` —— 公共 API 头（92 KB，含枚举/参数结构体/API 声明）
- `src/llama-hparams.h` —— 模型超参结构（含
  `static_assert(std::is_trivially_copyable<llama_hparams>)`）
- `src/llama-hparams.cpp` —— 30+ 个超参计算方法的真实实现
- `src/llama-arch.h`、`src/llama-arch.cpp`(1703 行) —— 架构名 / KV 键 /
  张量名 4 张静态表与 8 个架构分类函数
- `src/llama-ext.h`、`src/llama-impl.h` —— 上述源码的依赖头
- `src/llama-chat.h`、`src/llama-chat.cpp`(41 KB) —— 内置 chat template
  的名字表、启发式检测与 700 行 `llm_chat_apply_template` 渲染

## 编译说明

`llama-hparams.h` 的 `static_assert` 出现在 `<algorithm>`（该文件唯一间接
带入 `<type_traits>` 的头）被包含之前，目标 ABI 用 mini-std 编译时
`std::is_trivially_copyable` 尚未可见。解决办法是编译选项
`-include type_traits` 预包含，**不改上游源码**；mini-std 的
`type_traits` 用编译器内建 `__is_trivially_copyable` 实现，并补了
`std::bitset<N>`（上游用 `std::bitset<LLAMA_MAX_LAYERS>` 记录每层 PLE 标记）。

其余依赖头（`ggml.h`、`ggml-cpu.h`、`ggml-backend.h`、`ggml-opt.h`、
`gguf.h`）来自同 commit 的 `third_party/ggml/include/`。

P20 需 mini-std 的 `<sstream>` 真正字符串累加（此前 `operator<<` 是空壳）、
`std::advance` / `std::transform`；`llama-chat.cpp` 含 try/catch，是第二个
用 `-fexceptions` 编译的上游单元，目标 ABI 另加 `-DAI_MINI_STD_NO_THROW`
让 `map::at` 不抛（cxxabi 的 `__cxa_throw` 是如实中止的降级桩）。

P19 另需 mini-std 的 `<set>`、`map::at`、pair 的结构化绑定
`tuple_size/tuple_element`、`operator==(const char*, const string&)`；
`::format()` 由 `user/llama_arch_compat.cpp` 提供配套实现（上游
`llama-impl.cpp` 与 mmap/logging 周边绑定过深，未 vendored），已如实标注。

验证链路见主 README 的 P18/P19 段与 `tools/make_llama_*_ref.py`。
