# AI OS

从零构建的 x86_64 操作系统，代号 **AI**。

已完成：UEFI 引导、交叉编译体系、内核、中英文字体与图形控制台、
内核 CLI（可调字号 / 中英文输入 / 系统设置）、PCI 网卡驱动、完整底层网络协议栈、
802.11 WiFi 扫描与 WPA2 连接、**全设备磁盘扫描 + MBR/GPT 分区自动识别 +
FAT12/16/32 · ext2/3/4 · NTFS 读写驱动**、**仿 zsh 的 AI Shell (aish)**、
**启动设备分区上的完整持久化（日志/设置/状态/历史）**、
**进程隔离（四级页表/ring3/TSS/抢占调度/ELF 加载器）**、
**用户态 hosted 能力（文件 IO / 真 mmap / sbrk 分配器 / 单调时钟 / pthread 桩 /
mini-std C++17 标准库）+ 真实 GGUF 解析与最小推理核心**、CI 与交叉移植流水线。
尚略：llama.cpp 本体移植、主流量化与 tokenizer、fork/exec 系统调用、信号、SMP、按需分页与写时复制。

## 快速开始

```bash
make                  # 生成 build/ai-os.img（GPT + 64 MiB FAT32 ESP）
make inspect          # 检查 PE32+ / ELF64 头
make test-net         # 校验和向量 + 各层头部布局
make test-wifi        # SHA1/PBKDF2/AES/PRF/CCMP 标准向量
make test-wifi-flow   # 编译真实内核 WiFi 代码跑完整握手集成测试
make test-fs          # 标准工具生成镜像 -> 真实内核 FS 驱动读写 -> 外部交叉验证
make test-shell       # aish 核心语义：历史/补全/变量/别名/管道/重定向/glob
make test-persist     # 真实 persist.c：固定盘 / ISO / 只读降级三种启动场景
make test-proc        # 真实 vm.c/proc.c：页表权限/ELF 加载/调度/异常隔离（61 项）
make test-usercall    # 真实 usercall.c + FS 驱动：文件/mmap/时钟/fd 隔离（26 项）
make test-gguf        # 真实 GGUF v3 解析 + Q8_0/RMSNorm/GEMV + malloc 回收
make clean
```

依赖：`gcc`、`binutils`、`python3` + Pillow；`make test-fs` 与 `make test-persist`
另需 `dosfstools`、`e2fsprogs`、`ntfs-3g`、`gdisk`。可选入口：
`make cmake-kernel`、`make font`、`make cross-user`（含 `build/user/shell.elf`）。

## 内核 CLI

内核启动后直接进入 CLI（图形控制台 + COM1 串口双通道），
输入来自 PS/2 8042 键盘（IRQ1）与串口（IRQ4，支持 UTF-8 字节流）。

| 能力 | 实现 |
|---|---|
| 文字大小 | `fontsize <1-4>`，点阵最近邻缩放，自动重排行列 |
| 中英文输入 | 串口直接收 UTF-8；键盘走内置拼音输入法，`Ctrl+Space` 或 `ime` 切换 |
| 拼音输入 | 字母组拼音 → 空格出候选 → 数字选字；约 200 个拼音 / 1200+ 汉字，字库自动收字 |
| 系统设置 | `settings` / `set <键> <值>`，改网络项自动下发到协议栈 |
| 联网 | `net` `arp` `dns` `ping` `ifconfig` `dhcp on\|off` `wifi ...` |
| 磁盘文件 | `disks` `parts` `vols` `ls` `cat` `write` `rm` `fsstat` |
| Shell | aish（仿 zsh）：历史 ↑↓ / `!!` / `!n` / `^旧^新`、Tab 补全、变量、别名、管道、重定向、glob、`cd`/`pwd`、`source` |
| 持久化 | `persist` / `persist flush`；启动设备分区上的 AIOS.CFG / .LOG / .STA / .HIS |
| 进程 | `ps` `mem` `exec <卷>:/程序.elf` `kill <pid>` `isolation` |

可设置的键：`ip` `netmask` `gateway` `dns` `dhcp` `fontsize` `ime`
`wifi_ssid` `wifi_psk` `wifi_autoconnect`。

命令一览：

```
help / clear / echo <文字>    帮助 / 清屏 / 回显（支持中文）
fontsize <1-4>               调节文字大小
ime                          切换中英文输入
info                         系统信息与运行统计
settings / set <键> <值>     查看/修改系统设置
net / arp / dns [名字]       网络栈状态 / ARP 缓存 / 域名解析
ping <IP>                    ICMP Echo
ifconfig <IP> <掩码> <网关>  快速设置静态地址
dhcp on|off                  开关 DHCP
wifi scan|connect|status|disconnect|selftest
disks / parts / vols         磁盘 / 分区 / 已挂载卷
ls <卷>:/目录                列目录（如 ls 0:/）
cat <卷>:/文件               读文件内容
write <卷>:/文件 <文字>      写入/新建文件
rm <卷>:/文件  /  fsstat     删除 / 查看文件信息
fstest                       文件系统自检
```

路径统一为 `<卷号>:/路径`，卷号对应 `vols` 输出的序号（例如 ESP 通常是 `0`）。

## 字体与界面

`tools/collect_charset.py`（扫描源码中文字面量）→ `assets/font_charset.txt` →
`tools/mkfont.py`（Pillow 栅格化）→ `kernel/font_data.c` →
`tools/preview_ui.py`（渲染预览 + 缺字断言）。
当前字库：95 个 ASCII(8x16) + 1225 个 CJK(16x16)，随内核装载，不依赖文件系统。
界面预览见 `assets/fb_preview.png`；缩放、换行、滚动与单行重绘在 `kernel/fb.c`。

## 进程隔离与用户态

**已实现硬件级隔离**：自建 x86_64 四级页表、每进程独立地址空间、ring3、
TSS.RSP0、EFER.NXE / CR0.WP、抢占式轮转调度，用户态 ELF 加载器与 syscall
边界检查。内核不再「沿用 UEFI 页表」，而是 `vm_init()` 后切换到自己的 PML4。

| 文件 | 作用 |
|---|---|
| `kernel/vm.c` | 4KiB/2MiB/1GiB 混合页表、进程 `vm_space`、`vm_map`/`vm_lookup`/`vm_check_user` |
| `kernel/proc.c` | PCB、ELF64 加载、iret 帧构造、轮转调度器、异常隔离、内置自检探针 |
| `kernel/proc_hw.c` | GDT TSS 描述符、`ltr`、CR3 切换、NXE/WP、CR2、syscall 内核栈同步 |
| `kernel/idt.S` / `irq.c` | 中断帧保存后把 rsp 交给 `sched_frame()`，按返回值换栈 `iretq` |
| `kernel/syscall.c` | 用户指针校验、`EXIT`/`SBRK`/`YIELD`/`GETPID` |
| `tools/test_proc.c` | 61 项 host 集成测试（`make test-proc`） |

**地址空间布局**（`PML4[0]` 覆盖低 512GiB）

| 区间 | 内容 | 权限 |
|---|---|---|
| 0 - 2MiB | 内核镜像、VGA、UEFI 交接数据 | 2MiB 大页，U/S=0，代码页可执行 |
| 0x400000 - 1GiB | 进程私有段/堆/栈（4KiB 页） | U/S=1，按 `PF_W`/`PF_X` 定 RW/NX |
| 1 - 4GiB | 内核直接映射（1GiB 大页） | U/S=0，NX=1 |

中间级页表项放开 U/W/NX（x86_64 各级权限位累积生效），真正限制放在叶子项：
内核区 `U/S=0`，用户区 `U/S=1`；数据页与堆/栈默认 NX=1，只有 `PF_X` 段可执行。
用户态访问内核地址或其它进程物理页 → `#PF`；`irq_dispatch` 识别 ring3 异常后
**只杀该进程并调度下一个**，内核继续运行。`AI_SYS_WRITE` 等 syscall 先用
`vm_check_user` 逐页校验指针，拒绝用用户态传内核地址读数据。

**调度与上下文**：PIT 100Hz，每进程 5 tick（50ms）时间片。`irq_common` 保存
21 项的完整中断帧（与 `struct trap_frame` 严格对齐），`sched_frame()` 返回下一个
进程保存好的帧 rsp，汇编 `mov %rax,%rsp` 后走同一段恢复代码 `iretq`，同时
`proc_hw_activate()` 切 CR3、TSS.RSP0 与 `syscall` 内核栈。首次切入保存 idle
帧，所有进程退出后恢复 idle CR3。僵尸进程的页表/内核栈延迟到其中断帧不再被
CPU 使用时才回收。

**用户态程序**：`exec <卷>:/程序.elf` 读 ELF64 并按 `PT_LOAD` 逐页装进私有
地址空间，分配 4 页用户栈（argc=0，16 字节对齐），构造 `CS=0x1b / SS=0x23 /
RFLAGS.IF=1` 的 iret 帧从 ring3 启动。`make cross-user` 产出的
`build/user/hello.elf`、`hello_cpp.elf`、`shell.elf` 均可被加载。
syscall 号：`WRITE(0)` `EXIT(1)` `SBRK(2)` `YIELD(3)` `GETPID(4)`。

**开机自检**：每次启动自动构造两个最小 ring3 ELF 程序——`probe_ok` 用
`AI_SYS_WRITE` 打印 `USER A OK` 后 `exit(0x11)`；`probe_bad` 故意读内核地址
`0x100000` 触发 `#PF`。串口应看到 `USER A OK`、`killed by exception vector 14
fault_addr=0x100000`，且随后系统继续运行。`isolation` 命令可重跑。

**边界**：无 fork/exec 系统调用、无信号处理、无多核 SMP、无用户态动态链接；
用户态程序是静态 ELF，`exec` 仍是 CLI 命令而非 syscall。无 W^X 强制（按 ELF
段权限决定），内核自身低 2MiB 大页整体可执行。swap 到磁盘、写时复制、按需分页
均未实现。

## 用户态运行时（llama.cpp 迁移准备）

评估结论：llama.cpp 的"CPU-only 无第三方依赖"只表示不链接外部库，仍需一整套
hosted libc/POSIX。下面这层把主要缺口补齐，使"目标 ABI 上跑真实计算"成为可能。

| 能力 | 实现 |
|---|---|
| syscall | 15 个：WRITE/EXIT/SBRK/YIELD/GETPID/OPEN/CLOSE/READ/LSEEK/FSTAT/CLOCK/MMAP/MUNMAP/THREAD/XCR0，最多 4 个 ABI 参数（r10） |
| 文件 IO | `kernel/usercall.c` fd 表（按 pid 归属），`fs_pread` 按偏移读（FAT/ext 原生，NTFS 回退）；libc 的 `fopen/fread/fseek/ftell/open/read/lseek/stat` 转发到 syscall |
| mmap | 真映射：分配物理页、读入文件、挂进进程私有页表，`munmap` 逐页回收；上限 256 MiB |
| 分配器 | libc 由 1 MiB bump 换成接 `SBRK` 的合并式分配器：显式空闲链表 + 相邻块合并，支持百 MiB 级分配与反复 alloc/free |
| 时钟 | PIT 100Hz 派生单调纳秒，`clock_gettime`/`gettimeofday`/`time`/`clock` |
| 线程 | 单核协作式降级：`AI_SYS_THREAD` 同步执行，pthread 桩（无 SMP/futex），`n_threads=1` 语义 |
| C++ | `toolchain/sysroot/include/cxx/` 37 个纯头 mini-std（vector/string/unordered_map/algorithm/memory/thread/mutex/atomic/chrono/fstream/…）+ `libai_cxx.a`；`-fno-exceptions -fno-rtti` |
| SIMD | 内核置 CR4.OSXSAVE 与 XCR0[2:1]，`AI_SYS_XCR0` 可查；用户态可用 AVX/AVX2 |
| 命令行 | 极简 `getopt` 与 `hardware_concurrency=1` |

**真实 GGUF + 推理核心**（路线 A+B 的验证载体，非 llama.cpp 本体）：
`tools/make_tiny_gguf.py` 生成 GGUF v3（F32 + Q8_0 权重、32 字节对齐、张量偏移按规范对齐）；
`user/infer_core.c` 用 libc 读文件、解析 KV/张量表、跑
`tok_embeddings → RMSNorm → Q8_0 反量化 GEMV → argmax`，输出第一个 token。
同一份源码在宿主编译做交叉验证（`make test-gguf`，期望 token 11，logits 与 Python
逐步比对一致），在 AI OS 编译成 `gguf_infer.elf`（`exec` 可拉起），模型放第二块
FAT32 盘的 `TINY.GGUF`。CI 生成 `model.img` 并把 QEMU 内存提到 1024 MiB。

**开机自检**：第二块 FAT32 盘上同时存在 `GGUF_INF.ELF` 与 `TINY.GGUF` 时，
内核在 "AI OS is up" 后自动 spawn 一个 ring3 进程跑完整链路（用户态 syscall
读文件 → 解析 GGUF → 反量化 → 出 token → 串口打印），CI 的 QEMU 冒烟据此做
端到端验收；没有该卷时完全跳过。

**libm 子集 + ggml 风格标量算子（P3 阶段）**：`toolchain/sysroot/src/libm.c`
补齐 ggml 标量后端所需 22 个单精度数学函数与 IEEE binary16 转换（无 AVX/FMA，
只用 x86-64 基线 + SSE2），`make test-libm` 逐函数与宿主 libm 比对 17 项全过；
`user/ggml_core.c` 实现 Q8_0/Q4_0 反量化、fp16 转换、RMSNorm、softmax、SiLU、
GEMV、add、mul 共 9 个算子，`tools/make_ggml_ref.py` 用纯 Python 双精度生成
独立参考值，`make test-ggml-scalar` 再用宿主 double 重算验证参考值本身。
同一份算子源码交叉进 `gguf_infer.elf`，开机在 ring3 打印
`GGML scalar ops: PASS (9/9)`，CI 冒烟把它列为硬标记。

**ggml 本体量化层接入（P4 阶段）**：`third_party/ggml/` vendored 上游
ggml-org/ggml @ 1b7fc2e（MIT）的**未修改** `src/ggml-quants.c` 及依赖头；
`user/ggml_upstream_glue.c` 由上游客 `type_traits` 表派生 4 个链接符号。
`tools/ci-cross-check.sh` 把这份上游源码与其他用户态代码一起交叉编译到
AI OS 目标 ABI，`make test-ggml-upstream` 用 **AI OS 的 libm 子集**在宿主
跑 10 种真实量化（含 Q2_K/Q3_K/Q4_K/Q5_K/Q6_K/IQ4_NL），与宿主 libm
生成的参考校验和逐位一致（10/10）。开机 ring3 实跑并打印
`ggml upstream quants: PASS (10/10)`，CI 冒烟列为硬标记。
这证明系统目前的 libc/libm/syscall/ISA 已能承载真实 ggml 代码。

**ggml-cpu 量化点积接入（P5 阶段）**：`third_party/ggml/src/ggml-cpu/quants.c`
是同 commit 的**未修改**上游 CPU 后端源码；以 `-DGGML_CPU_GENERIC` 令
`arch-fallback.h` 把 27 个 `*_generic` 实现选中为公开 `ggml_vec_dot_*` 符号，
走纯基线 x86-64/SSE2 路径（无 AVX/FMA/线程/异常依赖）。两张上游要求的
`ggml_table_f32_f16` / `ggml_table_f32_f8_e4m3` 查找表由
`user/ggml_vecdot_tables.c` 按 `ggml_cpu_init()` 等价逻辑用上游内联转换函数
填充。`make test-ggml-vecdot` 做宿主数值回归：输入块由上游 `quantize_row_*`
生成（无量化器的 IQ 块用确定性字节模式），期望值由 **另一份**上游代码
`ggml-quants.c` 的 `dequantize_row_*` 反量化后 double 独立累加，覆盖
Q4_0/Q8_0/K-quants/IQ/三元/MXFP4/NVFP4/FP8 等 27 个点积算子，相对误差
~1e-6。同一份源码交叉进 `gguf_infer.elf`，实机打印
`ggml upstream vec_dot: PASS (27/27)`，CI 冒烟列为硬标记。
至此 llama.cpp 推理最核心的"量化权重 × 量化激活"整数点积路径已在 ring3 跑通。

**上游点积驱动的真实 GGUF 量化推理（P6 阶段）**：P5 只是算子自测，本阶段
让上游算子真正跑完一次推理图。`tools/make_quant_blobs.c` 调未修改的
`quantize_row_q6_K_ref` 生成 Q6_K 权重，`tools/make_tiny_gguf_q6k.py` 组装
GGUF v3 容器（3 张量 / 5 KV / 32 字节数据对齐），并**独立用 Python double**
反量化 Q6_K 块、算 RMSNorm 与 16 行 logits，写入 `user/quant_ref.h`。
`user/quant_infer.c` 读该 GGUF，用上游 `quantize_row_q8_K` 量化激活、
`ggml_vec_dot_q6_K_q8_K` 逐行整数点积、argmax 出 token；同一份源码在宿主
（`make test-quant-infer`）与 ring3 实机都跑，打印
`quant logits vs independent Python ref: PASS (16/16)` 与
`AI OS quant token: 3`。Q8_K 量化激活带来的误差 <1%，token 与参考一致，
CI 冒烟列为硬标记。这是首次"真实模型文件 → 上游 ggml 量化算子 → token"
端到端闭环，但仍限于单步贪心解码。

**P6 实机暴露的底层修复**：让 21 KiB 的 Q6_K 模型文件在 ring3 被读入，
暴露出用户态堆与内核 break 脱节的问题。CI 反汇编把 #PF 精确定位到
`malloc+0xd7` 的 `mov %rdx,(%rcx)`（写切块 tail 头），`tail=0x48D2A0`
而内核只映射到 `brk=0x489000`——free 块的 size 被放大，malloc 选中它后
从未 grow，直接在未映射页写元数据。最终收敛为四处修复：① `heap_grow`
每次只登记 `[old, old+inc)` 这一段并丢弃旧 free 链重建，free 块 size
严格等于某次 SBRK 实际映射的字节数；② `malloc` 只认可
`[g_heap_lo, g_heap_hi)` 内且 size 不越界的块，坏链整体作废重新要页；
③ 真正切块写 tail 前，用 `SBRK(0)` 纯查询内核真实 break 做一次核实，
超出就作废该链 —— 只在切块时发一次，不在每轮 malloc 开头发（实测后者
会让 P4 量化自测 0/10 且文件读取异常）；④ `proc_sys_sbrk` 改写当前
cr3 的页表后 `invlpg` 每页并重载 cr3 全量刷 TLB，`inc==0` 则立即返回。
`make test-heap` 含污染 free 链 / 放大 size 两种自愈回归（15 checks）。
内核侧诊断工具 `tools/ci_fault_symbol.py` 可把串口里的 `#PF rip` 解析成
符号与反汇编。实机最终 `pid=3 exit(0)`、25/25 串口标记全命中，异常只剩
预期内的隔离自检 #PF。

**P7：多步自回归逐 token 解码**。P6 只出第一个 token；P7 新增
`user/step_infer.c`，把上一步 greedy 出来的 token 再喂回
`tok_embeddings -> RMSNorm -> quantize_row_q8_K -> ggml_vec_dot_q6_K_q8_K
-> logits -> argmax`，跑完整 decode 循环直到 EOS 或 `ai.max_steps`。
模型由 `tools/make_steps_gguf.py` 构造成近似正交 embedding 的置换映射
（`W[f(t)] = A·u_t`），所以 greedy 会沿预设链
`3 → 9 → 4 → 12 → 6 → 14 → 1(EOS)` 走 6 步，而不是一步进不动点；
权重仍由**未修改的上游** `quantize_row_q6_K_ref` 量化，
参考 logits 与 token 序列由独立 Python double 反量化累加生成
（`user/step_ref.h`），不调用任何 ggml/vec_dot 代码。
`make test-step-infer` 做宿主回归，CI 同时把 96 个逐步 logits 容差比对、
精确 token 序列、EOS 停止、greedy 采样器四项升为实机硬断言。
容差按整行 logits 尺度给低比特量化噪声余量（Q6_K 权重 + Q8_K 激活）。
模型是无 attention 的单向量结构，故没有 KV cache；验证的是解码循环、
采样器与停止条件这一层。

**P8：attention + KV cache 的单层 Transformer 解码**。P7 是无 attention
的单向量模型；P8 新增 `user/transformer_infer.c` 与
`tools/make_tf_gguf.py` 生成的 8 张量真实 GGUF 模型（dim=64、4 heads）：
`RMSNorm → Wq/Wk/Wv → 逐步增长的 KV cache → 多头 softmax attention
→ Wo → 残差 → RMSNorm → 输出投影`，跑到 EOS 共 6 步。GGUF 解析同时扩展
到 `ARRAY` 类型，读出 `tokenizer.ggml.tokens` 的 STRING 数组，实现
最长匹配 encode / decode roundtrip；另实现 `temperature + top-p` 确定性
采样器（LCG），与独立 Python 采样结果逐项比对。
参考逐步 logits / token 序列 / 采样结果 / 编码期望全部由独立 Python
double 重算给出（`user/tf_ref.h`），`make test-transformer` 宿主回归
96/96，CI 把 tokenizer、采样器、96 个 logits、KV cache 长度、
精确 6 步序列升为实机硬断言。

**P8 实机暴露的 freestanding 数学函数修复**：softmax 首次调用
`double exp()` 时，ring3 出现 `fault_addr=0x0FFFBAF8` 的 #PF。根因是
sysroot `libc.c` 里 `double exp/log/pow/fmod` 写成
`return __builtin_exp(x)`，而交叉编译带 `-fno-builtin`，GCC 把 builtin
降级成对同名函数的调用 —— 编译产物是 `jmp exp` 的**无限递归**，一调用
就栈溢出。宿主回归链接 glibc libm 覆盖了这些符号，所以此前一直没暴露。
现在四个函数显式转调 `libm.c` 的 float 变体实现；新增
`make test-freestanding-math`，用与交叉编译相同的 `-fno-builtin` 编译真实
sysroot 源码做 16 项数值回归，自递归会立刻栈溢出失败。

**P8 实机暴露的用户栈溢出修复**：CI 用 `#PF rip` 符号化定位到
`vsnprintf+0x15` 的栈探测指令，`fault_addr=0x0FFFBAF8` 正好落在
栈顶 `0x10000000` 减去 16 KiB 栈底 `0x0FFFC000` 之下 —— P8 的
`tinfo[32]`（5.6 KiB）叠加多个 4 KiB 的 `printf`/`vsnprintf` 缓冲把
用户栈压爆。`PROC_USTACK` 改为 64 KiB，`transformer_infer.c` 的大局部
数组改静态；`tools/ci_fault_symbol.py` 保留为通用诊断工具（把串口里的
`#PF rip` 解析成符号 + 反汇编），排查期临时注解已全部移除。

**P9：2 层 Llama 风格 Transformer**。P8 只有单层无位置编码；P9 新增
`user/llama_infer.c` 与 `tools/make_llama_gguf.py` 生成的 21 张量真实 GGUF
模型（dim=64、4 heads、2 层、ff=96、289 KiB）。每层完整实现
`RMSNorm → Wq/Wk/Wv → RoPE(q,k,pos) → 多头 causal attention（每层独立
KV cache）→ Wo → 残差 → RMSNorm → SiLU(Wgate·x)·(Wup·x) → Wdown → 残差`，
末层后 RMSNorm + 输出投影，greedy 解码到 EOS 共 5 步。GGUF 解析扩展到
`FLOAT32` 与 `ARRAY/STRING` KV 类型，并按张量 dims 做逐项越界校验。
参考 logits 与 token 序列由独立 Python double 逐层重算（`llama_ref.h`），
`make test-llama` 宿主回归 80/80；CI 把 80 个逐步 logits、精确序列、
RoPE 位置/KV 长度、5 步 EOS 停止升为实机硬断言。

**P10：mmap 按需分页**。此前 `usercall_mmap` 一次性分配全部物理页并读满
文件；现在只登记 VMA（自带路径副本、文件偏移、权限、页对齐长度），首次
访问触发 ring3 #PF 后由 `irq_dispatch → proc_try_demand_page →
usercall_page_fault` 分配一页、`fs_pread` 按偏移回填、`vm_map` 挂页、
`invlpg` + `vm_activate` 刷 TLB，再原帧 `iretq` 重跑故障指令。
只有「当前进程 VMA 内且尚未驻留用户页」的缺页会被修复，越界、越权、
已驻留页上的错误仍走杀进程路径；`munmap`/进程退出只释放真正驻留过的
用户页（VMA 内未访问的项可能指向内核直接映射 supervisor 页，绝不误回收）。
`make test-usercall` 35 项覆盖 VMA 登记不分配、缺页回填内容、重复缺页拒绝、
跨 pid 与越界拒绝、fd 关闭后 VMA 仍可用；`make test-demand-probe` 宿主
用原生 mmap 验证跨 3 页 + 文件偏移 4096 的比对逻辑；实机探针交叉进
`gguf_infer.elf`，CI 断言 `AI OS demand paging: PASS` 且至少 3 次
`usercall: demand page`。物理占用从此只随实际访问过的页增长。

**P11：通用 GGUF 加载器 + 元数据驱动推理**。新增 `user/gguf_loader.c`：
支持 GGUF v2/v3、全部 13 种 KV value type（含 ARRAY of STRING / U32、
BOOL/I8/U8/I16/U16/I32/U64/I64/F64）、任意张量维度与类型记录、
`general.alignment`（默认 32）、按类型精确计算张量字节数并逐项越界校验，
未知类型如实返回 0 而不猜块布局。整个文件用只读 MAP_PRIVATE mmap，
正好接上 P10 的按需分页——解析 header 只碰前几页，权重页读到才补页。

`user/llama_generic.c` 把推理从硬编码常量里彻底解放：dim/n_head/n_layer/
n_ff/vocab/rope_theta/prompt/eos/max_steps 全部从 KV 读出，中间缓冲与
KV cache 按维度 malloc，权重按张量名查表。同一份代码跑两份不同规格模型
（A: 64/4头/2层/ff96/vocab16/θ10000；B: 48/3头/3层/ff64/vocab20/θ500），
各有独立 Python double 逐层参考，实机分别 80/80 与 100/100 逐步 logits
比对通过。`make test-gguf-loader` 用一个**完全独立的 Python 解析器**重新
解析全部 7 个现有 GGUF 文件（89 张量、79 KV），与加载器逐项交叉验证
506 项全过。

顺带修了 P9 模型生成器的一处规范偏差：`ai.rope_theta` 误写成
GGUF KV 类型 10（UINT64，8 字节），正确是 6（FLOAT32，4 字节）；
双方自洽时没暴露，独立解析器一读就错位。已同步改 `make_llama_gguf.py`
与 `llama_infer.c`，P9 回归仍 80/80 不变。

**P11 实机暴露的两处内核问题**：
1. 通用加载器 mmap 整个 290 KiB 文件后逐页 #PF，异常进出 + 全量刷 TLB +
   FAT 链重定位重复上百次，冒烟窗口内跑不完。改为 **fault-around 预取**：
   一次 #PF 顺带回填后续 16 页，次数降约 1/16（实机 20 次预取覆盖 130+ 页）。
2. 第二次补页时出现 `cr2=0x400000` 的**内核态 #PF 停机**。CR0.WP=1 下，
   进程 cr3 的 VA `0x400000` 是用户 R-X 代码页，而 `pmm_alloc` 分配到物理页
   `0x400000` 后按恒等映射清零（写）→ supervisor 写只读用户页被拒。
   补页与 `sbrk` 全程改在内核 cr3 下做（`0..1GiB` 全 RW supervisor），
   结束恢复进程 cr3 并全量刷 TLB。

最新 CI 四 job 全绿、**48/48 串口标记命中**，两个规格的通用推理、
P10 按需分页探针、P9 及之前所有探针全部在 QEMU/OVMF 的 ring3 跑通。

**P12：通用 GGUF BPE tokenizer**。此前只有最长前缀贪心匹配；现在
`user/bpe_tokenizer.c` 实现完整 byte-level BPE：GPT-2 `bytes_to_unicode`
映射、`L+/N+/[^LNW]+/W+` 预分词、按 `merges` 的 rank 反复合并相邻 pair、
词表查 id，decode 逆映射回 UTF-8 字节流并按 `token_type` 跳过 CONTROL。
全部来自 GGUF 元数据（`tokenizer.ggml.{model,tokens,scores,merges,
token_type,bos/eos/unk_token_id,add_bos_token}`），无任何词表硬编码。
加载器补上 ARRAY 定长标量元素 API（`gguf_array_f32/i32/elem_off`）。

`tools/make_bpe_gguf.py` 做**真实 BPE 训练**（语料预分词 → 频次统计 →
90 次贪心合并），产出 164 词的词表与完整 GGUF；同时用独立 Python
encode/decode 为 6 段文本（含中文、标点、数字、空格）生成期望 id 序列。
`make test-bpe` 宿主比对 66 个 id 与 6 次精确往返还原；实机交叉进
`gguf_infer.elf`，CI 把 `AI OS BPE tokenizer: PASS` 升为硬断言。
`test-gguf-loader` 顺带纳入该文件，交叉验证扩到 8 文件 / 90 张量 /
90 KV / **531 项**。

预分词用的是 GPT-2 regex 的等价简化（省略缩写词特例与 `\s+(?!\S)`），
C 与 Python 两侧同规则独立实现，验证有效；完整 regex 引擎尚未实现。

**P13：真实张量命名 + Q4_0 量化权重的元数据驱动推理**。此前"加载器能解析
张量 info 但推理仍只吃 F32"的缺口已补上。`user/quant_llama.c` 的
`matvec()` 按 GGUF 张量 type 分派：F32 走普通 GEMV，Q4_0 先用上游
`quantize_row_q8_0` 量化激活、再用上游 `ggml_vec_dot_q4_0_q8_0` 逐行做
整数点积；不支持的类型如实拒绝而不猜块布局。张量命名与主流 Llama GGUF
一致（`blk.N.attn_{norm,q,k,v,o}.weight` / `blk.N.ffn_{norm,gate,up,down}.weight`
/ `tok_embeddings` / `out_norm` / `output`），维度/层数/θ 仍全从 KV 读。

`tools/make_q13_blobs.c` 调**未修改上游** `quantize_row_q4_0_ref` 与
`dequantize_row_q4_0` 生成 15 张 Q4_0 权重块；`make_quant_llama.py` 用
反量化后的「实际生效权重」独立 Python double 逐层重算参考。模型仅
46 KiB（dim=64、2 层、ff=96），2 层 Transformer 全部线性层都走量化
整数点积，`make test-quant-llama` 宿主 80/80 逐步 logits 比对通过，
实机 CI 升为硬断言。`test-gguf-loader` 纳入该文件后扩到 9 文件 /
**638 项**交叉验证。

途中定位到一处必要初始化：上游 `vec_dot` 的 `fp16→f32` 查找表原本由
`ggml_cpu_init()` 填充，本系统没有 `ggml-cpu.c`，故推理入口必须显式调
`ai_ggml_vecdot_tables_init()`，否则所有 d 转换读成 0、logits 全零。

**P14：上游 ggml-base 本体直接交叉编译进 AI OS**。此前"为什么不用
llama.cpp"的核心答案是"ggml-base 的 ggml.c / ggml.cpp / gguf.cpp 依赖完整
hosted C++ 运行时"；这轮实测把这道墙推倒了。同 commit `1b7fc2e` 的
**未修改**上游源码新增 vendored：
`src/ggml.c`（8470 行）、`src/ggml-alloc.c`、`src/ggml-backend.cpp`
（3245 行）、`src/ggml-threading.cpp` 及依赖头，`include/ggml-version.h`
按上游 `ggml-version.h.in` + CMake 配置给出等价物。

编译用现有 freestanding 参数（`-march=x86-64` 基线）：
- C++ 侧不需要 libstdc++：mini-std 补 `unordered_set` 的区间 `insert` 与
  `erase`，`stddef.h` 的 `NULL` 在 C++ 下改成 `nullptr`，即可让上游
  3245 行 backend 通过 `-fno-exceptions -fno-rtti -nostdinc++`
- sysroot 堆改为 **64 字节粒度/对齐**（`malloc` 天然满足上游
  `posix_memalign(64)`），`heap_grow` 多留一块头避免新段恰好等于 need 时
  被 `real_brk` 硬防线误判，补无缓冲 stdio 的 `fflush`
- `user/ggml_base_compat.c` 给上游**不在 AI OS 概念内**的 POSIX 面打桩：
  `backtrace`/`pipe`/`fork`/`execlp`/`getline`/`prctl`/`waitpid`（调试反追踪
  会 fork gdb，裸机无进程）如实失败；`posix_memalign` 复用 64 对齐 malloc。
  `user/ggml_base_meta_stub.c` 对尚未接入的 2767 行 meta 后端查询返回 false。
  所有桩只走非 meta 的正常分支，**不伪造成功**
- `ggml_upstream_glue.c` 的 4 个元数据符号加 `AI_GGML_BASE_PRESENT` 开关，
  链接上游本体时由 ggml.c 自己提供，旧回归仍可单独使用量化层

`user/ggml_base_test.c` 调**真实上游 API**：`ggml_init` →
`ggml_new_tensor_2d` → `ggml_mul_mat` → `ggml_new_graph` →
`ggml_build_forward_expand`（检查拓扑、形状、`ggml_type_size/blck_size/
row_size/type_name`），再用上游 `ggml_quantize_chunk(Q4_0)` 产出 36 字节、
`ggml_vec_dot_q4_0_q8_0` 算点积。期望的 Q4_0 字节与点积由
`make_ggml_base_ref.py` 按上游算法规范**独立 Python float32 重实现**
（不调用任何 C/ggml 代码）。`make test-ggml-base` 宿主 21/21 通过，
实机 CI 升为硬断言。自研 `ggml_core.c` 的 4 个标量算子改名 `ai_scalar_*`
避免与上游同名符号冲突；autorun 的 ELF 缓冲扩到 1 MiB。

**注意口径**：这版上游已把计算图**执行**移到 `ggml-cpu.c`/`ops.cpp` 后端，
`ggml.c` 本身只负责图构建/元数据/量化入口。所以 P14 覆盖的是"上游本体
可在目标 ABI 编译链接并真实调用"，不是"上游后端在 AI OS 跑完一张图"。

**P14 实机修复：用户栈区按进程归属判定**。上游本体接入后，ELF 变大改变
了物理页分配序列，触发一处潜伏问题：用户栈所在 PT 页在进程运行中被回收
复用清零（`pde=0x49E027` 有效、`pte=0`），但 TLB 仍缓存着有效映射，进程
照常跑完所有计算；`vm_check_user` 却把「本进程自己的栈」判成非法地址，
导致 ring3 全部 `printf/write` 被 WRITE syscall 拒绝，串口只剩
`pid=3 exit(0)` 而无任何探针输出。`proc_check_user_range` 现在先按
`[ustack_top - PROC_USTACK, ustack_top]` 判定：栈区与内核地址无交集，
直接放行，不放松任何越权检查；其余地址仍走逐页 `vm_check_user`。

**P14 真正根因：`vsnprintf` 不支持 `z`/`j`/`t`/`h` 长度修饰符**。
56/57 告警与串口无关：sysroot `vsnprintf` 遇到 `%zu` 时把 `z` 当作
转换符落进 else 分支输出字面量 `%zu`、且**不消费 va_arg**，后面的 `%d`
因此读到了 `size_t qn` 而不是 `qdiff`，实机打印成
`byte-diff=36`（甚至 `%zu` 字面量），与 CI 断言的 `byte-diff=0` 不匹配。
现在 `z/j/t` 按 64 位 `long` 取参、`h/hh` 忽略（实参仍按 int 传递），
并新增 `make test-vsnprintf`（6 项：多 `%zu` 交错 `%d`、`ll`/`l`、
`j/z/t`、`h/hh`、`s/x/p/%%`）。两次"串口等待上限"的误判方向已回退为
统一的 4096 次有界等待。

**P15：上游 ggml-cpu 后端本体真正执行计算图**。P14 只覆盖"上游本体
能在目标 ABI 编译链接并真实调用"，这轮把上一版所列的最大缺口推倒了：
同 commit 再 vendored 31k 行**未修改**上游源码——
`ggml-cpu/ggml-cpu.c`(4141 行，cplan / graph_plan / graph_compute /
threadpool)、`ggml-cpu/ops.cpp`(13018 行，全部 `ggml_compute_forward_*`
算子)、`ggml-cpu.cpp`(824 行，CPU 后端注册)、`traits.cpp`、`vec.cpp`、
`unary-ops.cpp`、`binary-ops.cpp`、`amx/*`、`tiled/*` 及依赖头，
`-DGGML_CPU_GENERIC` 走纯标量后端，`-D_GNU_SOURCE` 与上游 CMake 一致。
`repack.cpp` 属可选 `GGML_USE_CPU_REPACK` 特性，其 gemm/gemv 内核依赖
arch/x86 的 SIMD 变体，基线 ISA 下不链接。

sysroot 为此补齐：`sched.h`（自有头取代宿主，避免 glibc 的
`struct timespec` 与 sysroot 重定义，含 CPU_SET/CPU_ALLOC 等）、
`syscall.h`、`alloca.h`、`sys/resource.h`、`ctype` 的 `ispunct/iscntrl`、
`cctype` 的 `std::` 包装、`<mutex>` 的 `once_flag/call_once`、
`<algorithm>` 的 `partial_sort`、`<type_traits>` 的 `is_same_v`、
`math.h/libm.c` 的双精度 `log2`（atanh 级数）、`stdio` 的 `fgets`、
`unistd` 的 `sysconf`、`sys/types.h` 的 `uint`；`user/ggml_base_compat.c`
追加单核如实降级桩（sysconf/syscall/getcpu/亲和/调度策略）。
`user/ggml_vecdot_tables.c` 在 `AI_GGML_BASE_PRESENT` 下改为转发
`ggml_cpu_init()`，不再与上游 ggml-cpu.c 的表重复定义。

`user/ggml_cpu_test.c` 用上游 API 建 7 节点图
（`mul_mat → add → silu → soft_max → scale → rms_norm → add`），
调 `ggml_graph_plan(gf, 1)` 与 `ggml_graph_compute(gf, &plan)`，由上游
`ggml-cpu.c` 遍历节点分派到 `ops.cpp` 的实现；24 个输出与
`tools/make_ggml_cpu_ref.py` 的**独立 Python double** 重实现比对
（宿主 8/8 检查、max_err=1e-7、work_size=88），实机升为 CI 硬断言。
`make test-ggml-cpu` 宿主回归、`ci-cross-check.sh` 目标 ABI 编译、
`gguf_infer.elf` 开机探针与 4 条串口标记全部接入。

**P15 实机修复：堆区按进程归属判定 + FILE 槽位回收**。接入上游后端后
堆规模从百 KiB 涨到 1 MiB 量级，`proc_check_user_range` 只放行了用户栈；
页表回收复用把堆页 PT 项清零（TLB 仍缓存有效映射）时，`vm_check_user`
把 `malloc(21120)` 的缓冲区判成非法地址，READ syscall 拒绝，实机打印
`quant: short read 0/21120`、进而 P6 参考比对标记缺失。现在
`[brk_start, brk)` 与栈区一样按进程归属放行（与内核地址无交集，不放松
越权检查），并给 `fclose` 补上 FILE 槽位归还。同时给 `quant_infer` 原本
静默的 -2..-7/-20 失败分支补了错误行，CI 加 `quant lines` 诊断通道。

**P16：上游 gguf.cpp 加载器本体**。同 commit 再 vendored **未修改**的
`src/gguf.cpp`(1752 行) 与 `include/gguf.h`(212 行)。`gguf_init_from_buffer()`
与 `gguf_init_from_file()` 两条路径都在 AI OS ring3 跑通：前者由探针读入
整份 GGUF 交给上游解析，后者经上游自己的 `ggml_fopen` + `fseeko`/`ftello`
走 sysroot 的 FILE 实现。`gguf.cpp` 是唯一用 `-fexceptions` 编译的上游单元
（写盘路径有 throw）；`cxxabi.cpp` 提供如实降级的异常 ABI 与 typeinfo
vtable 桩，正常读取路径不抛异常。mini-std 为此补齐 `<map>` 的
initializer_list 构造、`<vector>` 的 `erase`/`insert`、`<unordered_set>`
的 `insert` 返回值、`<new>` 的 `bad_alloc`、`<stdexcept>` 的
`length_error`、`PRIu32`、`ftello/fseeko`、`<cinttypes>`、`to_string(long)`
等；`stdio`/`ctype` 与 libc 同步补 `fgets`/`ftello`/`fseeko`。

`tools/make_gguf_upstream_ref.py` 用**独立 Python GGUF 规范解析**生成期望值，
`user/gguf_upstream_test.c` 逐项比对版本/KV 数/张量数/12 个 KV 的
类型与值/8 个张量的 type、ne、size、offset/data_offset/alignment。
宿主回归 `make test-gguf-upstream` **254 检查 0 失败**（buffer 127 +
file 127），实机升为 5 条 CI 硬断言；`ci-cross-check.sh` 目标 ABI 编译与
`gguf_infer.elf` 开机探针同步接入，autorun 的 ELF 缓冲扩到 2 MiB。
途中修掉一处 GGUF 规范偏差：`make_llama_specs.py` 把
`general.alignment` 写成 `V_U64`，上游加载器明确要求 `u32`，已改。

**P16 实机修复：freestanding crt0 执行 `.init_array`**。上游 `gguf.cpp` 的
`GGUF_TYPE_SIZE` / `GGUF_TYPE_NAME` 是全局 `std::map`，由 gcc 生成的
`_GLOBAL__sub_I_*` 构造函数填表；宿主回归有 glibc csu 自动调用，AI OS
的 `crt0.S` 原来直接 `call main`，两个 map 全零 → 上游加载器把 KV size
算成 0、按错位偏移解析出巨型字符串，实机表现为连续 #PF 后 #DF / Triple
fault、开机探针一行未出。现在链接脚本把 `.init_array` 显式放进 `.data`
并导出 `__init_array_start/end`，`crt0.S` 在进 `main` 前逐个调用构造
函数（`rbx`/`r12` 为 callee-saved，跨调用安全）。另修宿主回归：不链接
mini-std 版 `cxxabi.o`，其 weak typeinfo vtable 空数组会在 ubuntu-latest
链接器下覆盖 libstdc++ 强定义导致段错误，宿主直接用 libstdc++ 完整异常
ABI，目标 ABI 才用降级桩。

**P16 实机收尾：FAT 按偏移读性能**。`gguf_init_from_file` 会让上游按字段
回调几百次小偏移读；`fat_pread` 原来每次都从首簇沿链走到目标簇，逐簇
`cluster_read` + `fat_get`（每个 FAT 表项一次 PIO 读扇区），290 KiB GGUF 的
一次读就是上千次 PIO，冒烟窗口被耗光（QEMU 跑到 timeout、探针一行未出）。
现在 `fat_pread` 先核实所需簇链连续、再一次多扇区读（与 `chain_read` 快路径
同理），并给 `fat_get` 加 FAT 扇区缓存（每扇区 128 个 FAT32 表项，写 FAT 后
失效）。`make test-fat-pread` 用 200 KiB 文件在 13 个偏移 × 4 种长度上做
**54 项**逐字节比对（含簇内/跨簇/跨 FAT 扇区/接近 EOF）与整文件读回归。

**P16 实机修复：内核 .bss 不得越过用户加载基址**。上游 gguf.cpp 让探针
ELF 涨到 1.01 MiB，把 autorun 的静态 ELF 缓冲扩到 2 MiB 后，内核 `.bss`
尾部被推到 `0x440d00`，越过 `VM_USER_MIN=0x400000`；`vm_init` 还会把该
2 MiB 大页标成可执行，内核 .bss 与用户 ELF text 段在同一恒等映射地址
重叠，实机 spawn 后连环 #PF → #DF → Triple fault。现按实际文件大小从
PMM 动态取页、用完归还，`.bss` 退回 `0x240d00`（与 P15 一致）。同时给
`load_segments`/`alloc_user_stack` 补上内核 cr3 下的分配保护（与 P14 的
sbrk/按需补页同模式），避免上一进程 cr3 里已登记的用户 R-X 页被
`pmm_alloc` 清零时因 CR0.WP=1 触发 #PF。另修宿主回归：mini-std 版
`cxxabi.o` 的 weak typeinfo vtable 在 ubuntu-latest 链接器下会覆盖
libstdc++ 强定义导致段错误，宿主测试改由 libstdc++ 提供异常 ABI，
目标 ABI 编译仍用降级桩。

**P17：上游加载器 → 上游计算图端到端**。把 P15/P16 两块原件真正串成
llama.cpp 上层「模型加载 → 计算图 → 执行」的最小等价链路，全程未修改上游
源码：`gguf_init_from_file(..., {.ctx=&model})` 由上游 `gguf.cpp` 自建
`ggml_context`、分配 i8 blob 张量、读入整个张量数据区、为每个 GGUF tensor
info 创建 `ggml_tensor` 并指向 blob 偏移；`ggml_get_tensor()` 取回上游张量
指针后，另开图 ctx 用上游 `ggml.c` 建 7 节点 cgraph，再由上游
`ggml-cpu.c` + `ops.cpp` 的 `ggml_graph_plan`/`ggml_graph_compute` 执行。

`tools/make_upstream_graph.py` 生成 3 张量 / 7 KV 的真实 GGUF，并**按规范
重新解析自己写出的文件**用纯 double 重实现 7 个算子；C 侧逐项比对元数据
（版本/KV/张量 type、ne、size、offset、alignment）与 24 个输出。
`make test-upstream-graph` 宿主回归 **45 检查 0 失败、24/24（max_err
1e-7）**，实机升为 4 条 CI 硬断言。途中修了生成器的数据区布局：上游
`gguf_init_from_reader` 用 `GGML_PAD(ggml_nbytes, alignment)` 累加
`ctx->size` 并要求 `info.offset` 严格等于累加值，之前只在张量**开头**对齐
会让 144 字节的张量后少 16 字节 padding，blob 读取失败。

**P17 收尾：sysroot `vsnprintf` 补精度与 `%f`**。实机串口一度出现
`blob x[0]=%.5f`、`max_err=%.7f` 字面量——`vsnprintf` 只认长度修饰符，
`%.5f` 的 `.` 落进 else 分支输出格式串且不消费 `va_arg`，诊断数值失真并
让后续参数错位（与 P14 的 `%zu` 同源）。现按 `%[flags][width][.precision]
[length]conv` 解析，`f/F/e/E/g/G` 消费 double 并以定点渲染（默认 6 位、
最多 18 位），`make test-vsnprintf` 从 6 项扩到 **9 项**；CI 加断言
`blob x[0]=0.32211 w[0]=0.24455`、`max_err=0.0000001`，并显式拒绝串口里
再出现任何 `%.5f` / `%.7f` 字面量。

**P18：llama.cpp 上层本体第一块真实源码**。vendored 与 ggml
`1b7fc2e` 对齐的 llama.cpp commit `d525f61e`（由 ggml 仓库
`scripts/sync-llama.last` 反查）：**未修改**的 `include/llama.h`(92 KB)、
`src/llama-hparams.h`、`src/llama-hparams.cpp`。后者是 `llama_model`
加载 GGUF 后描述每层超参的结构与 30+ 个计算方法。AI OS ring3 直接调用
上游 `set_swa_pattern`/`set_recr_pattern`/`n_head`/`n_gqa`/`n_rot`/
`n_embd_k_gqa(_max)`/`is_swa`/`is_recr`/`has_rope`/`has_kv`/`is_mla`/
`n_embd_head_k_mla`/`n_embd_r`/`n_embd_s`/`ple_conv_state`/`use_mrope`
等方法，3 份不同规格模型配置逐层比对。

`tools/make_llama_hparams_ref.py` 按上游 cpp 语义用**纯 Python 独立重算**
期望值并生成 C 侧初始化宏（只含输入字段，`is_swa_impl`/`is_recr_impl`
仍由上游 setter 真实计算），`user/llama_hparams_test.cpp` 宿主回归
**327 检查 0 失败**，实机升为 3 条 CI 硬断言。编译侧补 mini-std 的
`std::bitset<N>` 与 `is_trivially_copyable`（编译器内建），并用
`-include type_traits` 解决上游头里 static_assert 早于 `<algorithm>`
间接带入 `<type_traits>` 的顺序问题——**编译配置，非源码补丁**。

**P19：llama.cpp 架构元数据层本体**。再 vendored 同 commit **未修改**的
`src/llama-arch.cpp`(1703 行 / 122 KB)、`llama-arch.h`、`llama-ext.h`、
`llama-impl.h`：4 张静态 `std::map`（189 架构名、321 KV 名、427 张量名、
422 张量 info）、8 个架构分类函数，以及 `LLM_KV`/`LLM_TN` 张量名构造器。
这是 `llama_model_loader` 把 GGUF 键映射到内部枚举时实际用的那张表。

`tools/make_llama_arch_ref.py` **不编译任何 C 代码**，直接解析上游源码文本
里的 4 个枚举、`ggml.h` 的 `enum ggml_op`（含显式赋值）、4 张表与 8 个
分类函数的 switch case / default 分支，再用纯 Python 重实现 `::format` 的
`%s/%d` 语义算出期望字符串。C 侧逐项比对 `llama_arch_all/name/
from_string/kv_name`、`LLM_KV`、`LLM_TN`、`llm_tensor_info_for` 与全部
189×8 个分类结果，宿主回归 **2988 检查 0 失败**，实机升为 3 条 CI 硬断言。

配套补 mini-std 的 `<set>`、`map::at`、pair 结构化绑定所需的
`tuple_size/tuple_element` 与 `const char* == string`；`::format` 由
`user/llama_arch_compat.cpp` 提供（sysroot vsnprintf，**配套实现不是上游
源码**，上游 `llama-impl.cpp` 与 mmap/logging 绑定过深未引入）。4 张静态表
在 crt0 的 `.init_array` 里构造，复用 P16 打通的上游全局 map 初始化路径。

**P19 实机修复：mini-std `map::find` 必须返回 `end()` 哨兵**。上游
`llm_arch_name` 用 `auto it = M.find(arch); if (it == M.end()) return
"unknown";` 判定未命中；mini-std 之前返回 `nullptr`，被当成命中后解引用
`it->second`，实机 #PF `rip=llama_arch_name+0x35 fault_addr=0x8`。现未命中
返回 `d_.end()`，并加 `make test-mini-map` 8 项回归（宿主与迭代语义）进 CI。
定位靠 `tools/ci_fault_symbol.py` 把串口 rip 映射到 CI 自己的 ELF 符号，
配套给 P19 探针加分步进度标记。

**P20：llama.cpp 内置 chat template 层**。再 vendored 同 commit **未修改**
的 `src/llama-chat.cpp`(41 KB) 与 `llama-chat.h`：`LLM_CHAT_TEMPLATES` 名字表、
`llm_chat_template_from_str`、`llm_chat_detect_template` 的启发式检测、
`llama_chat_builtin_templates`，以及 700 行 `llm_chat_apply_template` 里
55 个模板分支的 `stringstream` 多轮对话渲染。这层把对话拼成模型输入串，
与 P12 的 BPE tokenizer 正好衔接。

验证用**双标准库交叉**：宿主用完整 libstdc++ 编译**同一份未修改上游源码**
产出 golden（`tools/make_llama_chat_ref.py` 转成 C 头，CI 校验无漂移），
AI OS 侧用 mini-std 编译同一份源码，逐项比对 112 个条目（55 模板名、
55 个 from_str 映射、55×2 个 add_ass 开关的渲染结果），**226 检查 0 失败**，
实机升为 2 条 CI 硬断言。

配套把 mini-std 的 `<sstream>` 从空壳改成真正的字符串累加器（上游 700 行
模板渲染全靠它），补 `std::advance`/`std::transform`；`map::at` 在异常可用
时按标准抛 `std::out_of_range`。`llama-chat.cpp` 是第二个 `-fexceptions`
编译的上游单元，目标 ABI 加 `-DAI_MINI_STD_NO_THROW` 避开 cxxabi 降级桩
（`__cxa_throw` 如实中止）；**启发式模板检测里"名字未命中"那条分支依赖
真实 unwinder，本阶段不验证**，其余精确名与全部渲染分支不受影响。

**P20 实机 11 项失败的修复链**（首次实机 `226 checks, 11 failures`）：
1. **mini-std `map` 不是有序容器**：此前按插入顺序遍历，而 libstdc++
   `std::map` 按 key 升序，导致 `llama_chat_builtin_templates` 与
   `template_from_str` 两个顺序相关条目错位；另有 8 个渲染串因 `map::at`
   取值顺序受影响。改成插入时保序（等价 key 覆盖不重复），
   `make test-mini-map` 扩到 16 项含有序性回归。首版 `insert_sorted` 的
   等价判断写反会丢元素，本地 `/tmp` 复现后修正为「首个 `>= key`」。
2. **golden 十六进制转义被吞并**：生成的 C 字符串里 `\xef\xbd\x9c...`
   后接 ASCII hex 字母时，C 编译器把 `\x9cend` 当成一个超范围转义，
   非 ASCII 模板串（中文/全角符号）比对失败。生成器改用 `\NNN` 八进制，
   不会被后续字符吞并。

本地用 mini-std 编译同一份上游源码复现出完全相同的 11 项差异再逐一修掉，
不是靠改断言放水。

**P21：上游 chat template → 通用 BPE tokenizer 端到端**。把 P20 搬进来的
**未修改上游** `llama-chat.cpp` 与 P12 的 GGUF 元数据驱动 BPE 真正串起来：
`llm_chat_apply_template(CHATML)` 渲染 4 轮对话（add_ass 两开关）→
`ai_bpe_encode`（词表/合并规则来自 BPE_TOK.GGUF）→ `ai_bpe_decode` 还原。
这是首次「上游上层代码 + 上游加载器 + 通用 tokenizer + 真实 GGUF 文件」
在 ring3 同一进程内闭环，而不是各跑各的。

`tools/make_chat_bpe_ref.py` 用纯 Python 独立重实现 chatml 渲染，并复用
P12 的 Python BPE 规则（含 C 侧 `token_id()` 未登录回落到 unk 的语义）
生成 2 组期望渲染串 / token 序列 / 解码串；C 侧逐项比对，实机升为 4 条
CI 硬断言（**309 检查**）。宿主回归只跑渲染段，编码/解码留给实机在
`ai_bpe_run` 加载词表后跑全链路——不伪造桩结果。

**P22：真线程 + futex（单核抢占式并发）**。此前 `pthread_create` 是「在当前栈同步执行」的降级桩、互斥/条件变量是空壳、未完成清单里一直挂着「多核/真线程/futex」。本阶段把调度实体从「进程」扩到「线程组」：

| 层 | 实现 |
|---|---|
| syscall | `AI_SYS_THREAD` 改为真线程创建；新增 `AI_SYS_FUTEX`（WAIT/WAKE，4 个 ABI 参数）与 `AI_SYS_TEXIT`（只结束当前线程） |
| 内核 | `struct proc` 加 `tgid` / `tstack_lo`，新增 `PROC_BLOCKED` 与 futex 等待队列（按 `uaddr + cr3` 匹配）；线程共享 vm/堆/fd/VMA，私有 32 KiB 用户栈、内核栈与 trap_frame |
| 恢复帧 | `ai_syscall_entry` 在切内核栈前把 16 个用户寄存器按 `trap_frame` 布局存入 `g_syscall_frame`；`futex_wait` 阻塞时据此构造 iret 帧，唤醒后**精确回到 syscall 下一条指令**，无执行回滚 |
| 调度/回收 | `sched_frame` 允许 BLOCKED/ZOMBIE 从 syscall 内核栈上的 IRQ0 帧切走；`reap_zombies` 两遍（先线程后主线程），避免提前销毁共享页表；主线程退出终止同组线程 |
| libc | pthread 三态互斥（0/1/2）、cond 的 seq+waiters、join / once 全部走 futex 等待队列；同步用 GCC `__atomic_*` 内建（x86-64 基线 `lock cmpxchg`，无需 libatomic） |
| mini-std | `std::atomic` / `condition_variable` / `call_once` / `std::thread` 换成真语义；`hardware_concurrency()` 仍为 1（**单核**，不是 SMP） |

`make test-thread` 用真实 `proc.c`/`vm.c` + host 桩跑 **28 项**内核回归：线程创建与共享页表、私有栈映射、futex 值变化快路径、等待恢复帧的全部寄存器、BLOCKED 切走、唤醒计数与跨字隔离、线程/线程组退出回收。实机探针 `user/thread_probe.c` 由 `ci-cross-check.sh` 编进 `gguf_infer.elf`：3 个真线程各做 1000 次原子累加（合计 3000）、主线程裸 `futex_wait` 睡在标志上由工作线程写回并唤醒、再用 `pthread_cond_wait` + `pthread_join` 收尾，开机打印
`AI OS threads+futex: PASS (3 threads, 3000 increments, cond wait + join)`，CI 升为硬断言。既有 `test-proc` / `test-usercall` / `test-efi` / `test-isa-baseline` / `test-gs` / `test-mini-map` 全部保持通过。

**口径**：这是单核上的抢占式真线程与真 futex（内核等待队列 + 阻塞/唤醒），不是多核 SMP；上游 `ggml-cpu` 的 threadpool 因此具备了真正并发执行的基础，但当前计算图仍以 `n_threads=1` 跑。

**P23：共享页缓存与写回**。P10 的 mmap 是「私有只读按需分页」——每个进程缺页都自己 `pmm_alloc` + 重读文件，物理页不共享也没有写回。本阶段补上 MAP_SHARED 全链路：

| 层 | 实现 |
|---|---|
| syscall | `AI_PROT_SHARED`（=8，随 prot 传入 `AI_SYS_MMAP`）、`AI_SYS_MSYNC(addr,len)` 与 `AI_SYS_FLUSH()`；libc 的 `mmap` 把 `MAP_SHARED` 映射成该位，新增标准 `msync()` |
| 页缓存 | `kernel/usercall.c` 内 96 项全局缓存，键是 `(path, 文件内页偏移)`，值是一张物理页；缺页先查缓存，命中就把**同一张物理页**挂进另一个进程页表，未命中才分配 + `fs_pread` + 登记（附命中/未命中/写回计数） |
| 脏页 | 共享写映射首次以只读页挂入，第一次写触发 #PF：内核把缓存页标脏、给该进程补 `VM_W` 并原帧重跑指令；无需用户显式声明写 |
| 写回 | `msync` 按 VMA 遍历脏页，`flush` 扫全缓存，两者都经新增的 `fs_pwrite`（读回整文件→改区间→覆盖写，不扩容）落盘并清脏；缓存页在 `munmap`/进程退出时只解映射不释放 |
| 兼容 | 不带 `AI_PROT_SHARED` 的 MAP_PRIVATE 仍是原来的私有按需分页；缓存容量满时如实降级为私有页，**不伪造命中**。本阶段不做 LRU 淘汰/回收（缓存页常驻），如实说明边界 |

`make test-pagecache` 编译真实 `usercall.c` + 全部 FS 驱动 + 回环镜像，跑 **35 项**：缓存登记/命中、跨 pid 共享同一物理页、首次写 #PF 标脏、`msync`/`flush` 写回后镜像字节确实改变、`munmap` 后缓存页存活、私有路径不受影响。实机探针 `user/pagecache_probe.c` 由 `ci-cross-check.sh` 编进 `gguf_infer.elf`：对模型卷的 `P23.BIN`（4 KiB）做 `mmap(MAP_SHARED)` → 写 `p[64]=0xa5` → `msync` → 独立 fd 读回校验 → 第二次映射命中同一缓存页，开机打印
`AI OS page cache: PASS (shared mmap + write #PF + msync writeback + cache hit)`，CI 升为硬断言（含 `usercall: page cache hit` / `shared write fault` / `writeback` 三行内核标记）。

**P24：上游 ggml-cpu 真 threadpool**。P15 只敢让 `ggml_graph_plan(gf, 1, NULL)` 走单线程同步分支；P22 的 sysroot `pthread_create/mutex/cond/join` 变成真语义后，上游 `ggml-cpu.c` 的 `ggml_mutex_*`/`ggml_cond_*`/`ggml_thread_create/join` 宏正好全部落到我们的实现上。本阶段显式
`ggml_threadpool_new(3)` → `ggml_graph_plan(gf, 3, tp)` → `ggml_graph_compute` → `ggml_threadpool_free`，
完整跑通上游的 kickoff、原子 barrier、cond 唤醒与 join 收尾；`poll=0` 关掉混合轮询，单核抢占调度下 worker 直接睡在条件变量上。同一张 7 节点计算图的 24 个输出仍与独立 Python double 参考逐值一致（`max_err=1e-7`，`work_size` 由 88 增至 264）。

**实机根因修复**：P22 的真线程此前一直没真正跑起来——`proc_thread_create` 用 `build_frame` 给的 `rsp=ustack_top-16` 是 16 对齐，但 iretq 直接落到 C 函数入口、没有 `call` 压返回地址，SysV ABI 要求函数入口 `rsp%16==8`。错位 8 字节让 `printf`→`vsnprintf` 里的 `movdqa` 栈拷贝触发 ring3 `#GP(13)`（进程 `exit(141)=128+#GP`），三个 worker 一进打印就被杀；主线程此前因用户指针校验误判而快速返回，掩盖了这一点，校验修好后主线程真的阻塞在裸 futex 上却永远等不到唤醒者，开机挂死。现在线程入口用 `ustack_top-8`（该槽已填 0 作返回地址），并补了内核回归断言。顺带修掉 CI 从 P21 起遗留的 `309 → 311 checks` 断言漂移，冒烟才会跑到 P22/P23 的新硬断言。

**口径**：仍是**单核抢占式并发**，`n_threads=3` 指同一物理核上的 3 个调度实体，不是多核 SMP；`std::thread::hardware_concurrency()` 仍为 1。

`make test-ggml-cpu` 增加 threadpool 路径（8 项检查 + 24 值比对），`make test-thread` 扩到 31 项（含入口栈对齐断言）。实机由 `ci-cross-check.sh` 编进 `gguf_infer.elf`，开机打印
`AI OS ggml-cpu threadpool: PASS (3 threads, 7 nodes, 24 values)`，CI 升为硬断言。

**P25：SIMD 变体 + 运行期分发**。目标 ABI 一直锁 `-march=x86-64` 基线（QEMU qemu64 不支持 BMI2/VEX），上游 ggml-cpu 的 SIMD 路径却是编译期宏选择。本阶段把「多版本函数 + 运行期分发」补进来：

| 层 | 实现 |
|---|---|
| SIMD 变体 | `user/simd_variants.c`（**配套实现，不是上游源码**）：标量 / SSE2 / `__attribute__((target("avx2")))` 三个 f32 点积变体，语义与上游 Q8_0 vec_dot 一致（`sum(qs1*qs2)*d1*d2`） |
| 运行期分发 | `ai_simd_available()` 用 CPUID leaf1/leaf7 + XCR0 检测 OSXSAVE/AVX/AVX2，`ai_simd_selected()` 选中 AVX2 或回退 SSE2；默认路径永远基线安全，只有显式强制才执行 VEX 变体 |
| ISA 检查 | `tools/test_isa_baseline.py` 新增 `--allow-variants`：按 objdump 函数符号标签只放行 `ai_dot_avx2_impl` 函数体，其余代码仍严格拒绝 VEX/BMI；并要求至少一个产物确实含变体符号，避免静默放过 |
| CPU_REPACK（暂缓） | 未修改上游 `ggml-cpu/repack.cpp`（5277 行）与 `user/repack_probe.cpp` 均已写好、目标 ABI 单单元编译验证通过；**实机首跑在开机阶段触发 #PF 挂死，已从 `gguf_infer.elf` 链接中摘除**，不编进开机镜像，探针调用由 `AI_P25_REPACK` 宏收起 |
| 数值验证 | `tools/make_simd_variants_ref.py` 独立 Python double 参考（不编译 C 代码），3 个变体逐值比对；`make test-simd-variants` host 回归 8 项，强制跑 AVX2 变体 |

**口径与边界**：实机 qemu64 无 AVX2，分发如实选中 SSE2；AVX2 变体是自建的配套实现，不是把上游 `vec.cpp` 原样编成 `-mavx2` 变体单元。开机打印
`AI OS SIMD variants: PASS (2 variants, selected=sse2, 64 values)`，CI 升为硬断言。
P25 首版把 `repack.cpp` 编进 `gguf_infer.elf` 后，实机 `proc: spawn pid=3` 之后无任何
用户态输出、两次 #PF、QEMU 超时（rc=124）；摘除该链接后同一套 CI 恢复全绿，
故确认挂死与 `repack.cpp` 编入开机镜像相关，真实根因（映像尺寸/加载期布局）仍待查。
`ci_fault_symbol.py` 当时给出的 `ggml_hash_find_or_insert` 是**误映射**：全绿日志显示
`rip=0x40010A / fault_addr=0x100000` 来自 pid=2 故意触发的用户态越界隔离测试
（`exit(142)`），并非 repack 路径。为不阻塞主线，先做二分摘除：保留 SIMD 变体
全部成果，repack 源码与探针留待下一阶段定位后再接。

**P26：llama-cli 全链路（llama-model / llama-context / llama-graph / llama-sampler）**。
`user/llama_cli.c`（**配套实现，不是上游源码**）按 llama.cpp 的四层职责划分把主线串起来，
复用同一份 `TINY_TF.GGUF`（由 `tools/make_tf_gguf.py` 生成，期望值来自独立 Python double 参考）：

| 层 | 实现 |
|---|---|
| llama_model | 从 GGUF 加载元信息、tokenizer 数组与 8 个 F32 权重张量（含 KV/张量名解析） |
| llama_context | 持有 KV cache（6×64）与 n_past，单步 decode 做 attention + KV append |
| llama_graph | 每步用**上游 ggml 真实算子**建 cgraph 执行输出头：`rms_norm → mul(out_norm) → mul_mat(output.weight)`，走 `ggml_graph_plan / ggml_graph_compute`，3 节点 |
| llama_sampler | 链 `temp → softmax → top_p → dist`，语义逐项对齐未修改上游 `llama-sampler.cpp` 的 `temp_impl / softmax_impl / top_k_impl / llama_sample_dist` |
| llama-cli | prompt 编码 → decode 循环（EOS stop）→ detokenize 输出串 |

实机开机打印 `AI OS llama-cli: PASS (model->context->graph->sampler, 6 tokens, EOS stop)`，
token 序列 `9 -> 4 -> 12 -> 6 -> 14 -> 1`、96/96 logits 对独立 Python 参考、采样链 3/3，
CI 升为 9 条硬断言；`make test-llama-cli` 是 host 全链路回归（复用真实上游 ggml-cpu 计算图，
11 checks 0 failures）。

**边界**：四层是**按 llama.cpp 职责划分的配套实现**，不是把上游 `llama-model.cpp` /
`llama-context.cpp` / `llama-graph.cpp` / `llama-sampler.cpp` 原文编进目标 ABI——这些上游单元
仍依赖完整 hosted libc、异常、`<random>`/`<string_view>` 与 mmap/logging 绑定，本阶段未 vendored。
`llama_graph` 只把输出头交给上游 ggml cgraph 执行，attention/KV cache 仍在配套实现里；
采样器用确定性 LCG 固定 seed 对齐参考，未接上游 `std::mt19937`。上游 CLI 本体（`tools/cli`）
的交互式参数解析亦未引入。

**P27：向"上游四层源码本体"推进的第一块地基（mini-std 补齐）**。
上一阶段说明过，上游 `llama-model.cpp` / `llama-context.cpp` / `llama-graph.cpp` /
`llama-sampler.cpp` 编不进目标 ABI 卡在标准库与依赖网上。本阶段先补三块 mini-std 缺口，
并用**双标准库交叉**（完整 libstdc++ 出 golden）验证位级一致：

| 补齐项 | 内容 |
|---|---|
| `<string_view>` | 把 `string` 头里原有的极简 `string_view` 扩成完整非拥有视图：`npos`、`length`、`front/back`、`remove_prefix/suffix`、`substr(pos,len)`、`find(char/string/string_view, pos)`、`compare`、六个比较运算符、`hash<string_view>` 特化；新增 `<string_view>` 头转发到 `<string>` 避免重复定义 |
| `<random>` | 标准 MT19937（n=624,m=397,a=0x9908B0DF）、`generate_canonical` 等价的 `uniform_real_distribution<T>`、迭代器区间构造的 `discrete_distribution<int>`（对齐上游 `llama_sample_dist` 的 `probs_iterator`）、`random_device` 降级桩 |
| `<iterator>` | 补 `input_iterator_tag` 等 5 个 tag；补 `<functional>` 到 `string` 头以承载 hash 特化 |

`make test-mini-random` 为 **14 项 host 回归，0 失败**：5 个 seed × 64 个 `mt19937` 裸输出、
32 个 `uniform_real_distribution<double>`（max_err=0）、24 个 `discrete_distribution<int>`
逐位/逐项对齐完整 libstdc++ golden；`random_device::entropy()` 如实返回 0（触发上游
`get_rng_seed` 的 chrono 分支），`operator()` 返回递增计数，**不伪装真随机源**。
`user/mini_std_p27.cpp` 同时编成独立 `mini_std_p27.elf`（目标 ABI ELF 检查）并以去掉 `main`
的同份源码链进 `gguf_infer.elf` 开机自检：`mini std P27 target ABI: PASS (7 checks, 0 failures)`，
CI 升为硬断言。

**缺口收敛实测**（`-fsyntax-only` + mini-std，上游 commit `d525f61e` 原文）：
`llama-sampler.cpp` 从 `string_view: No such file or directory` 收敛到 `<regex>`
（`llama-grammar.h` 依赖）；`llama-graph.cpp` / `llama-model.cpp` 卡 `llama-batch.h`、
`llama-context.cpp` 卡 `llama-cparams.h`——都已不再是标准库缺口，而是尚未 vendored 的
本地头与 `<regex>` 正则引擎。**上游四层源码仍未编进开机镜像**，未改变 P26 的边界。

**P28：`<regex>` 子集 + 上游 sampler 链语法编译打通**。
P27 实测把 `llama-sampler.cpp` 的缺口收敛到 `<regex>`，本阶段补上并继续 vendored：

| 项 | 内容 |
|---|---|
| mini-std `<regex>` | ECMAScript **子集真实现**（非桩）：字面量/`.`/`^$` 锚/`[...]` 与范围/`\d\w\s` 等转义/捕获组/非捕获组/`\|`/`* + ? {m,n}` 贪心回溯，`smatch::size/position/length` |
| 交叉验证 | `make test-mini-regex` 用完整 libstdc++ `std::regex` 出 golden，25 组 pattern×input 的匹配与否、group0 位置长度、各捕获组逐项对齐，**0 失败** |
| vendored 上游原文 | `llama-sampler.h` / `llama-vocab.h` / `llama-grammar.h` / `ggml-cpp.h`，以及 **未修改一行的** `llama-sampler.cpp`（151447 字节） |
| mini-std 配套补齐 | `unique_ptr<T,Deleter>`（ggml-cpp.h 智能指针）、`<ctime>` 转发、`std::strlen/abs`、`iota` 修正、`std::distance`、`reverse_iterator`、`vector(first,last)` / `rbegin/rend` / `operator==`、真正的 `unordered_multimap`（同键聚集 + `equal_range`，原先错误地继承 `unordered_map`） |

**关键收敛实测**：`make test-upstream-sampler-syntax` 让上游 `llama-sampler.cpp` 在
`-nostdinc++ -fno-rtti -fexceptions`（与 P20 的 `llama-chat.cpp` 同口径）下
`-fsyntax-only` **零错误**，源码未改一行。P27 的「`<regex>` 缺口」已清掉，
`llama-graph/context/model` 仍卡在 30+ 个未 vendored 本地头（见下）。

`user/mini_std_p28.cpp` 把 8 组 golden 期望值写死、链进 `gguf_infer.elf` 开机自检：
`mini std P28 regex target ABI: PASS (8 checks, 0 failures)`，CI 升为硬断言。

**如实边界**：`<regex>` 只实现已验证子集，**不支持**后向引用、环视、命名组、Unicode 属性、
icase/multiline flag；上游 `llama-sampler.cpp` 本阶段**只做语法编译验证，未链接进开机镜像、
未接运行时**——它的 vocab/grammar/mmap/logging 依赖与异常路径（cxxabi 的 `__cxa_throw`
仍是如实中止降级桩）尚未打通，P26 的全链路边界不变。

**P29：上游 `llama-sampler.cpp` 原文编成目标 ABI + 真实 API 运行时回归**。
P28 只做到 `-fsyntax-only` 零错误，本阶段把「运行时」推进一步：

| 项 | 实现 |
|---|---|
| 上游源码 | `third_party/llama.cpp/src/llama-sampler.cpp`（151447 字节，**未改一行**）用 `-fexceptions -fno-rtti -fpermissive -nostdinc++` 编成目标 ABI `.o` |
| 独立 ELF | `build/user/upstream_sampler.elf`：`-ffunction-sections/-fdata-sections` + 链接 `-Wl,--gc-sections`，把上游原文、真实 API 探针与所需 ggml 单元链成独立目标 ABI 可执行；`ci-cross-check.sh` 的 ELF 检查与 9 个上游 API 符号 `nm` 静态断言覆盖它 |
| 运行时适配层 | `user/llama_sampler_glue.cpp`（**配套实现，不是上游源码**）：`time_meas` 用 `ggml_time_us()` 计时、`llama_log_internal` / `llama_log_callback_default` 如实转发到 libc；`format()` 复用 P19 的 `llama_arch_compat.cpp` |
| 真实 API 探针 | `user/upstream_sampler_probe.c` 调用 `llama_sampler_chain_init / chain_add / init_temp / init_top_k / init_dist / init_greedy / apply / name / free`，覆盖上游 `temp_impl`、`top_k_impl`、`softmax_impl`、`llama_sample_dist`、`greedy_apply` |

输入 logits 来自 `tf_ref.h`（独立 Python double 生成）。期望值由**同一份上游源码在 host 上运行**产出
（`make test-upstream-sampler` 复用真实 ggml-cpu 计算图单元 + `--gc-sections` 链接，
双 ABI 交叉），写死在探针里：4 组链得到 token `3 / 11 / 2 / 11`，
`temp=1.0` 时上游如实返回 `?temp` 空采样器名也在断言内，
`upstream llama.cpp sampler: PASS (12 checks, 0 failures)`。

**实机尝试与二分回退（如实记录）**：先把同一份 `.o` 链进开机镜像 `gguf_infer.elf`
（映像 +40 KiB），实机确实打印了 `AI OS upstream sampler API: PASS (...4 cases)`，
P22 真线程、P23 页缓存、P14 ggml-base、P20 chat 也都 PASS；但随后出现
`proc: thread create failed` 与 `proc: pid=3 exit(134)`（abort），QEMU 90s 超时
（串口仅 11053B，正常 18782B），`ggml scalar backend selftest did not run on target`
硬断言失败。对照 P28 全绿日志（entry `0x4F7B9D`、brk `0x651000`、cr3 `0x3E1000`），
失败版 entry `0x4F9422`、brk `0x652000`、cr3 `0x3E4000`，多出约十页映像与三页页表——
与 P25 `repack.cpp` 挂死同属**映像尺寸 / 加载期布局导致 pmm 余量耗尽**，
真实根因（线程栈分配为何踩到边界）仍待定位。按 P25 的二分法把链入从开机镜像摘除，
改为独立 ELF，线上恢复全绿；源码、探针、host 回归与符号断言全部保留。

**如实边界**：打通的是**纯 CPU 采样链**，且运行在独立 ELF 与 host 回归里，
**未进开机镜像实机运行**；`llama-sampler.cpp` 的 backend 采样（ggml cgraph）、
`llama_vocab` / `llama_grammar` 依赖仍由 `--gc-sections` 丢弃，未接入运行时；
cxxabi 的 `__cxa_throw` 仍是如实中止降级桩，异常路径未验证。
`llama-model.cpp` / `llama-context.cpp` / `llama-graph.cpp` 三个上游单元仍未 vendored，
P26 的全链路配套实现边界不变。

**仍未完成**：`llama.cpp` 上游四层源码本体的**目标 ABI 运行时接入**
（P28 vendored `llama-sampler.cpp` 原文并语法编译零错误，P29 已把它编成目标 ABI
独立 ELF 并在 host 跑通纯 CPU 采样链，但链进开机镜像的实机尝试因映像增量挂死、
已二分回退；`llama-model.cpp` / `llama-context.cpp` / `llama-graph.cpp` 的本地头
与 mmap/logging/unwinder 绑定尚未 vendored，上游 sampler 的 backend/vocab/grammar
路径亦未接入）与 `tools/cli` 交互式 CLI 目标 ABI 接入
（P26 已实现职责对齐的 `llama-cli` 全链路配套实现）；剩余 30+ 个未 vendored 本地头与 mmap/logging/unwinder 绑定；mini-std `<regex>` 的完整 ECMAScript 语义；上游 SIMD 变体单元的完整编译期接入
（P25 已实现运行期分发）、可选 CPU_REPACK 后端的实机接入（源码与探针已就绪，实机 #PF 待定位）；主流架构（Llama/Qwen 等）的
完整算子族与更多量化类型（当前 Q4_0 与 Q6_K/Q8_K 点积路径）、页缓存的
LRU 淘汰/回收与 writable 文件扩容（P23 已实现共享页缓存与写回）、
完整正则预分词器（当前为 GPT-2 类别简化版）、meta 后端、
多核 SMP（P22 已实现单核真线程/futex，P24 已让上游 ggml-cpu 真 threadpool 跑通）、完整 libstdc++ 与异常。

## AI Shell（仿 zsh 的 aish）

zsh 本体依赖完整 hosted libc（fork/exec、job control、pty、动态模块）与进程调度器，
本系统的 sysroot 是 stub libc，**无法直接交叉编译 zsh**；因此仿写一套 zsh 交互语义的
shell，且这套核心能被交叉编译器直接编译成 AI OS 用户态 ELF。

| 文件 | 作用 |
|---|---|
| `user/aish_core.c` | 可移植核心：纯 C、只依赖 `<stdint.h>`，同一份源码编入内核并交叉编译进用户态 ELF |
| `kernel/shell.c` | 内核 hooks：输出/重绘/命令分派/补全/glob/文件读写/历史持久化 |
| `user/shell.c` | 用户态入口，`make cross-user` 产出 `build/user/shell.elf` |
| `tools/test_shell.c` | 43 项核心语义 host 测试（`make test-shell`） |

实现能力：

- **行编辑**：左右/Home/End/退格/Delete/ANSI 转义、Ctrl+A/E/U/L/C/D、UTF-8 安全，
  串口逐字回显 + 图形控制台整行重绘（中文拼音 IME 生成的字符直接插入行编辑器）
- **历史**：↑↓、`!!`、`!n`、`!-n`、`!前缀`、`^旧^新`，`history` / `history -c`，
  持久化到启动分区的 `AIOS.HIS`，启动时回读
- **补全**：Tab 命令名 / 卷内路径补全，唯一候选自动补全、多候选列出
- **变量与别名**：`FOO=bar`、`$FOO` / `${FOO}` / `$?`，`export` `env` `unset`，
  `alias ll='...'` `unalias`，zsh 风格 `PROMPT`（`%n` `%m` `%~` `%#`）
- **语法**：引号 `'...'` `"..."`、转义、注释 `#`、管道 `|`、`>` / `>>` 重定向、
  `&&` `||` `;`、glob `*`/`?`（由 `fs_list` 展开）
- **内建**：`echo` `cd` `pwd` `history` `alias` `unalias` `export` `env` `unset`
  `source` `which` `true` `false` `exit` 等；其余命令经 hooks 交给内核 CLI 分派

**边界**：无进程调度器/加载器，故没有 fork/exec、作业控制与后台任务（`jobs`/`fg`/`bg`
会如实打印"no process scheduler"）；`user/shell.c` 是可交叉编译的 ELF 产物，
内核里实际运行的是同一核心的 hooks 版本。

## 磁盘扫描、分区与文件系统

**块设备层**（`kernel/fs/blkdev*.c`）
- `blkdev.c`：`struct blkdev`（`read`/`write` 按扇区）、注册、内存回环盘
- `blkdev_hw.c`：**ATA/IDE PIO**（PIIX3/4，QEMU 默认，LBA48 命令 0x24/0x34）与
  **AHCI**（ICH9/Q35，BAR5 MMIO、端口 command list/FIS/PRDT、DMA FIS 0x25/0x35）
- 通过 PCI 配置机制 #1 扫描总线 0 的 class 0x01/0x01(IDE) 与 0x01/0x06(AHCI)，
  逐个主/从设备 IDENTIFY，注册为 `hdN` / `sdN`；无中断，PIO/DMA 完成靠状态轮询。

**分区扫描**（`kernel/fs/vfs.c`）
- MBR 4 项 + EBR 扩展分区链（逻辑分区）、类型名映射
- GPT 头 "EFI PART"、分区条目数组、类型 GUID（ESP / Linux filesystem /
  Microsoft basic data / swap）与 UTF-16LE 分区名
- 无分区表的整盘（超级软盘/U 盘）自动按整卷识别
- 每个分区探测 boot 签名：NTFS "NTFS    "、ext 魔数 0xEF53、FAT BPB 簇数判定 12/16/32

**文件系统驱动**

| 驱动 | 读 | 写 |
|---|---|---|
| `fat.c` FAT12/16/32 | BPB、多份 FAT 同步、LFN 长名(UTF-16→UTF-8)、8.3 短名、目录遍历、簇链 | 簇链分配/释放、覆盖写、新建(8.3)、删除、stat |
| `ext.c` ext2/3/4 | 超级块、组描述符(32/64 位)、inode 位图、**ext4 extent 树**、直接/一~三级间接块、线性目录项 | 块/组描述符/inode 位图更新、覆盖写可扩容、新建文件、删除、stat |
| `ntfs.c` NTFS | `$BOOT`、`$MFT` runlist、MFT 记录 USA fixup、属性遍历、常驻/非常驻 `$DATA` mapping pairs、`$INDEX_ROOT`/`$INDEX_ALLOCATION`(INDX) 目录枚举 | 常驻数据改 MFT 记录写回、非常驻覆盖已分配簇并更新 real/init size、stat |
| `vfs.c` | 卷注册、`<卷号>:/路径` 解析、list/read/write/delete/stat 统一 ops、相对分区偏移的扇区/字节读写 | 同左 |

**验证方式**（`make test-fs`）：`tools/make_test_fs.py` 用 `mkfs.vfat`、
`mkfs.ext2/3/4`、`mkfs.ntfs`、`debugfs`、`ntfscp`、`sgdisk` 生成 7 个单卷镜像与
GPT / MBR+EBR 两张分区磁盘；`tools/test_fs.c` 把镜像 `mmap` 成回环块设备，
直接编译**真实内核驱动代码**跑 71 项检查（分区方案、7 种 FS 识别、目录枚举、
读、覆盖写、新建、删除、stat、分区偏移换算）；写入落回镜像后
`tools/check_test_fs.py` 再用 `debugfs`/`ntfscat` 及 FAT 解析做 14 项外部交叉验证。

**当前边界（如实说明）**
- NTFS：不写 `$LogFile` 事务、不做索引 B+ 树插入，因此**不支持新建/删除/扩容写**；
  压缩/加密/稀疏文件、EFS 未实现。
- ext：不回放日志、不重算 metadata_csum；目录块满时不分配新目录块；
  extent 树深度 > 0 时不新建分支（读不受限）。
- FAT：新建仅生成 8.3 短名（读支持完整 LFN）；FAT12 根目录固定大小不可扩展。
- 块设备暂按 512 B 逻辑扇区换算；4Kn 设备的扇区转换返回错误而非猜测。
- AHCI 驱动需真实 SATA 控制器才能实测，内核里有完整实现路径；
  当前自动测试覆盖回环设备与标准镜像，CI 的 QEMU 冒烟覆盖 ATA PIO 路径。

## 持久化：状态写在启动设备的对应分区

**启动介质识别**（`boot/uefi.c` + `include/ai/boot_info.h` v2）
UEFI 引导程序用 `LoadedImage->DeviceHandle` 取 Device Path（HardDrive 节点的
`PartitionStart` / `PartitionSize` / 签名、CDROM 节点）与 BlockIO Media
（`ReadOnly` / `RemovableMedia` / `BlockSize` / `LastBlock`），写入 `boot_info` 的
追加字段（`persist_magic` 校验），ExitBootServices 后仍有效。内核据此区分
固定盘/img、可移动盘、ISO/CD（El Torito）与内存盘。

**内核持久化层**（`kernel/persist.c` + `kernel/console.c` 的 sink）

| 文件 | 内容 |
|---|---|
| `AIOS.CFG` | `settings.c` 的 key=value：IP/掩码/网关/DNS/DHCP/字号/IME/WiFi SSID 与 PSK |
| `AIOS.LOG` | 所有 console 输出（启动信息、命令输出、错误、运行日志），16 KiB 滚动 |
| `AIOS.STA` | `boot_count`、启动介质、分区 LBA/匹配情况、持久化卷/磁盘/文件系统、ticks |
| `AIOS.HIS` | shell 命令历史 |

- `persist_early_init()` 在 `console_init()` 后立刻注册 sink，连启动期日志都缓存；
  `fs_init()` 后 `persist_init(bi)` 用 `boot_part_start` 匹配扫描出的分区，选定卷，
  回读设置/历史，`boot_count++`，再把缓存日志一次性落盘；主循环 `persist_poll()`
  节流刷新日志（100 ticks）、检测设置变更写回 CFG、定期更新 STA 的 uptime。
- **硬盘/img 启动**：直接写引导程序所在分区（GPT/MBR 对应分区）。
- **ISO 启动**：El Torito 的 FAT 引导镜像只读，自动选**同一设备**上的可写分区落盘；
  整盘不可写则严格不跨设备，降级内存态并打印 `MEMORY-ONLY`。
- 文件名全部 8.3（FAT12/16/32、ext2/3/4 通用）；追加语义由"读回 + 尾部拼接 +
  覆盖写"实现；NTFS 卷因不支持新建文件，仅作只读/覆盖候选，不会被选为状态卷。
- `persist` 命令查看介质/卷/启动计数，`persist flush` 立即落盘。

**验证**（`make test-persist`）：直接编译真实内核 `persist.c` + 文件系统驱动 +
`settings.c`，把标准工具生成的 GPT 分区盘与 NTFS 镜像复制后 `mmap` 成回环设备，
`fork()` 隔离三种场景（固定盘/img、ISO/CD 只读、只读 NTFS 降级），共 44 项检查；
父进程再直接搜索镜像文件字节，确认 `AIOS_STATE_V1`、启动日志、运行日志、
修改后的设置与 shell 历史**确实写进了启动设备分区**，而只读介质未被改动。

## 网卡驱动与底层协议栈

`kernel/net/pci.c` 通过配置机制 #1 扫描总线 0，
`kernel/net/rtl8139.c` 实现 Realtek RTL8139（QEMU `-device rtl8139`）：
软复位、MAC 读取、RBSTART 环形缓冲（含回绕/溢出恢复）、4 个 TSD/TSAD
描述符、PCI IRQ 注册。`struct netdev` 抽象 `send/recv/poll`。

协议栈（100 Hz PIT 驱动定时器，中断只置标志）：

| 层 | 文件 | 实现 |
|---|---|---|
| Ethernet II | `ethernet.c` | 0x0800/0x0806 分派；WiFi UP 时 IPv4 帧导向 CCMP |
| ARP | `arp.c` | 请求/应答、缓存、老化、免费 ARP、待发队列 |
| IPv4 | `ipv4.c` | 校验和、TTL、选路、受限广播；无线链路跳过 ARP |
| ICMP / UDP / TCP | `icmp.c` `udp.c` `tcp.c` | Echo、端口分用、10 态 TCP 状态机与重传 |
| DNS / DHCP | `dns.c` `dhcp.c` | A 查询/压缩指针/缓存；DISCOVER→ACK 解析 option |
| 装配 | `net_core.c` | 初始化顺序、主循环、定时器、启动自检、`net_reconfigure` |

## WiFi：扫描与连接

`kernel/net/wifi_core.c` 是完整的 802.11 supplicant 状态机：
`DOWN → SCANNING → AUTH → ASSOC → HANDSHAKE → UP`。

| 模块 | 内容 |
|---|---|
| `ieee80211.c` | Probe Request/Auth/Assoc Request 构造、Beacon/Probe Response 的 SSID/RSN/信道 IE 解析、EAPOL-Key 帧与 MIC、PTK 派生、CCMP Nonce/AAD |
| `crypto.c` | SHA-1、HMAC-SHA1、PBKDF2(4096)、WPA PRF-512、AES-128 加解密、RFC 3394 Key Wrap/Unwrap、AES-CCMP(CTR + CBC-MAC) |
| `wifi_core.c` | 扫描缓存(16 BSS)、Open System 认证、关联、WPA2-PSK **四次握手**(msg1→msg2→msg3→msg4，GTK KDE 解密)、超时重试、CCMP 数据帧收发 |
| `wifi_sim.c` | 协议级虚拟 AP + PCI 802.11 控制器探测 |
| `wifi_dev.h` | `struct wifi_dev` 设备抽象（`tx` / `rx` / `set_channel`） |

连接成功后 IP 流量由 `eth_send` 导向 `wifi_send_ip()`：
加 CCMP 头(PN + KeyID)、LLC/SNAP、用 TK 做 CBC-MIC + CTR 加密，
AP 侧解密后注入 `ip_receive()`，整条链路与有线协议栈共用。

**硬件边界**：QEMU/OVMF 没有可模拟的 802.11 射频设备，
`wifi_hw_probe()` 会扫描 PCI class 0x02/subclass 0x80 并如实打印探测结果；
随后启用回环模拟 AP（3 个 BSS：开放 / 两个 WPA2-CCMP）把扫描、认证、
关联、四次握手、CCMP 数据面在真实内核里完整跑通。
真实网卡只需实现 `wifi_dev.h` 的一组 ops 即可替换模拟器；
WPA3-SAE、802.11r/k/v、多 BSS 漫游尚未实现。

## 交叉编译到 AI OS

`toolchain/` 下：目标定义、用户态 sysroot（头/crt0/stub libc）、
用户态链接脚本、`include/ai/syscall.h`（`syscall`，WRITE/EXIT/SBRK/YIELD）。
`tools/build-cross.sh` 从源码构建 binutils + gcc/g++(c,c++) + libgcc + sysroot；
`tools/build-cpython.sh` + `toolchain/config.site` 交叉编译 CPython。
`make cross-user` 用造好的交叉编译器把 `user/hello.c` / `hello.cpp` 编成
AI OS 用户态静态 ELF。CPython 完整链接仍需更完整的 hosted libc。

## CI

`.github/workflows/build.yml`：`build`（编译 + 字库重建/缺字断言 +
`test-net`/`test-wifi`/`test-wifi-flow`/`test-fs`/`test-shell`/`test-persist`/
`test-proc`/`test-usercall`/`test-gguf` + PE/ELF/GPT/FAT32 校验）、
`smoke`（引导产物 GPT/FAT32/PE/ELF 静态校验必须通过；QEMU+OVMF 实机引导为
best-effort，逐项报告串口标记 `AI OS is up` / `wifi: selftest PASS` /
`EAPOL msg3 verified` / `USER A OK` / `killed by exception vector 14` 等，
缺失只告警不误判为构建失败）、
`cross-toolchain`（`tools/ci-cross-check.sh`：真实编译 C/C++ 与 aish 到
AI OS 用户态 ELF 并校验目标 ABI）、
`cross-python`（`tools/ci-cpython-check.sh`：config.site 校验 +
CPython 核心风格 C 代码交叉到 AI OS 目标 ABI + 诊断产物）。

完整源码级构建单独放在 `.github/workflows/cross-full.yml`（`workflow_dispatch`
手动触发）：`tools/build-cross.sh` 造 binutils + gcc(c,c++) + libgcc + sysroot，
`tools/build-cpython.sh` 做 CPython configure/make（best effort，保留全部日志）。
主 CI 因此不依赖上百 MB 的外部源码镜像与数十分钟的编译器自举，四个 job 稳定判定。

QEMU 实机引导暂为 best-effort：Ubuntu OVMF 自动生成的 `Boot0002` 是短设备路径
（HD/USB 节点结尾、无 `MEDIA_FILEPATH_DP`），`LoadImage(BootPolicy=TRUE)` 直接返回
`EFI_UNSUPPORTED`，串口日志为 `BdsDxe: failed to load Boot0002 ... Unsupported`
（IDE 与 USB 可移动介质两种挂法实测一致），尚未走到加载 `BOOTX64.EFI`。需要向
OVMF 变量注入带 `\EFI\BOOT\BOOTX64.EFI` 文件路径的启动项才能实机引导；诊断日志
在 `ai-smoke-diagnostics-*` artifact 中。

本地冒烟：

```bash
qemu-system-x86_64 -m 256M -display none -no-reboot \
  -drive if=pflash,format=raw,unit=0,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive if=pflash,format=raw,unit=1,file=OVMF_VARS.fd \
  -drive format=raw,file=build/ai-os.img \
  -netdev user,id=n0 -device rtl8139,netdev=n0 -serial stdio
```

## 关键约定

- 两个目标均为 freestanding：`x86_64-ai-none-elf`（内核，SysV ABI）与
  `x86_64-ai-none-msabi`（引导，MS ABI / PE32+）；不链接 libc 与 crt。
- 用户态 ABI 最多 4 个参数（`rdi/rsi/rdx/r10`），第 4 参数不能放 `rcx`；
  内核入口把 r10 转到 C 调用约定的第 5 参数。
- 引导程序把 ConOut 进度同步镜像到 0x3f8 串口（CI 无显示设备时靠它验收）
- 内核启动后由 `vm_init()` 接管页表（恒等映射 0-4GiB 但仅内核态可访问）；
  中断由 PIT、键盘、串口、网卡 IRQ 驱动，编译禁用 red zone 与 SIMD；
  磁盘控制器用轮询不占中断。
- 设置、日志、启动状态与 shell 历史持久化在启动设备对应分区的 AIOS.* 文件里；
  内核 CLI 内嵌 aish（仿 zsh）；用户态 ELF 加载器已就绪，可 `exec` 运行
  交叉编译出的用户程序（含 shell.elf）。
- `tools/mkimage.py` 纯标准库生成 GPT + FAT32 镜像；
  `tools/pe_reloc.py` 把 ELF `R_X86_64_RELATIVE` 转成 PE `.reloc`。


## 实机引导验证的当前结论

`make test-efi` 用 `tools/test_efi_loader.py` 按 EDK2 `BasePeCoffLib` 与
`Dxe/Image` 的规则完整模拟固件装载 `BOOTX64.EFI`：62 项头部/节边界/权限校验、
节拷贝、6 个 DIR64 基址重定位应用（加载到任意基址 0x40000000）、入口
`endbr64` 与校验和检查全部通过，证明 PE32+ 映像本身完全符合固件加载器规则。

CI 的 QEMU/OVMF 冒烟则停在固件侧：BdsDxe 打印
`loading Boot0099 "AI OS" from PciRoot(...)/HD(1,GPT,...)/\EFI\BOOT\BOOTX64.EFI`
后不再前进；`-d in_asm` 轨迹显示 CPU 始终在 0x3e8xxxxx–0x3fexxxxx 的固件代码里
响应 PIT 中断（INT=0x20），**从未跳入镜像**（入口探针 A–F 一个都没出现），
且无 #PF/#GP/#UD 异常。即卡在 `EfiBootManagerConnectDevicePath`/`StartImage`
之前的固件等待循环，与 PE 映像无关。为绕开启动项策略，ESP 根目录已内置
`startup.nsh`，`BootOrder` 优先 OVMF EFI Shell（Boot0004），Boot0099 保留为后备。
该项在 CI 中是 best-effort 诊断，不阻塞交付。


## 后续修复记录（实机引导收尾）

- `tools/test_efi_guids.py`：修正 `EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID`，
  并对 4 个协议 GUID 做逐字段规范值回归。
- 引导程序新增 `BlockIo + 自解析 FAT32` 读取路径：带 FilePath 节点的启动项下
  `LoadedImage->DeviceHandle` 是分区句柄（只有 BlockIo/DevicePath，无
  SimpleFileSystem），直接读 BPB、走 FAT 簇链扫描根目录即可拿到
  `AIKERNEL.ELF`，只依赖已验证可靠的 `HandleProtocol`。
- **`-march=x86-64` 锁定基线 ISA**：CI 的 GCC 在 `-O2` 下把变量移位优化成
  BMI2 的 `shlx`（VEX 编码 `c4 e2 51 f7 c1`），而 QEMU 默认 `qemu64` CPU
  不支持 BMI2，引导程序执行到该指令即触发 `#UD` 停摆。`tools/test_isa_baseline.py`
  反汇编 PE 与内核 ELF，拒绝任何 VEX/EVEX、BMI1/2、AVX/SSE 寄存器指令。

### 实机引导最后一轮修复

- **IDT 错误码帧**：x86-64 的 10 个异常（#DF/#TS/#NP/#SS/#GP/#PF/#AC/#CP/#VC/#SX）
  由 CPU 自动压入错误码。原先 48 个 stub 统一只压向量号，导致 #PF 的错误码
  被 `struct trap_frame` 当作 `cs`，`proc_on_exception` 判不出 ring3，用户态
  越权访问被误当作内核异常而整机停机。现在无错误码的向量补压占位 0，
  `trap_frame` 增加 `errcode`，`iretq` 前弹出 16 字节；
  `tools/test_idt_frame.py` 反汇编内核校验 48 个 stub 的布局。
- **PCI 多功能设备**：`pci_scan` 原先只扫 func 0，而 QEMU 的 PIIX3/4 IDE
  控制器位于 `00:01.1`，所以磁盘驱动完全没被调用（`fs: devices=0`）。
  现在按 header type 的多功能位扫描 func 0..7，ATA PIO 路径在 QEMU 上真正可用。

### 自动推理探针与长文件名

- `tools/mkimage.py` 现在会为不符合 8.3 的名字生成 FAT LFN 目录项
  （含标准短名校验和），此前 `TINY.GGUF` 被截断成 `TINY.GGU`，
  内核 `fs_stat("1:/TINY.GGUF")` 找不到文件，开机自动推理探针静默跳过。
  `make test-lfn` 用真实内核 FS 驱动验证长名的 stat/list/read。
- 清理内核日志里重复的 `0x` 前缀，`fault_addr` 等诊断信息不再出现 `0x0x...`。

### syscall 退出路径的 GS 平衡

`ai_syscall_entry` 用 `swapgs` 取内核 per-CPU 栈指针，正常返回由
`sysretq` 前的 `swapgs` 复原。但 `EXIT`/`YIELD` 会直接停机，由 IRQ0 的
调度器 `iretq` 到另一个用户进程，入口收尾永远不执行，GS 会滞留在内核态；
下一个进程再执行 syscall 时 `swapgs` 反而把 GS.base 换成用户值，
`movq %gs:8, %rsp` 得到 0，随后的 push 触发 #PF → #DF → Triple fault。
`proc_hw_idle_wait_from_syscall()` 在不返回的路径上先自行 `swapgs` 复原；
`make test-gs` 做源码级回归，`proc_kill` 等内核上下文仍用原停机函数。

### syscall 入口寄存器 ABI

`ai_syscall_entry` 为凑 C 分派器第 5 参数把 `r10` 搬到 `r8`，但 syscall
ABI 只破坏 `rax/rcx/r11`，其余寄存器必须原样交还用户态。编译器会把值
（如 `FILE*`）保存在 r8 跨 syscall，覆盖后 `fseek` 把内核地址
`0x292978` 当文件结构写 `eof`，触发 #PF，开机推理探针被杀。入口现在
压栈保存 `r8/r9/r10` 并在 `sysretq` 前逆序恢复；调用号改从栈上读取，
不再靠 `pop %rdi`。`tools/test_syscall_abi.py` 反汇编内核校验保存/恢复
顺序，接入 `make test-efi`。

### 用户态 ISA 与 SSE2 使能

- `tools/ci-cross-check.sh` 也加 `-march=x86-64`，用户态 ELF 与内核/UEFI
  同样锁定基线 ISA；`test_isa_baseline.py --allow-sse` 把 5 个交叉用户态
  ELF 纳入回归（允许 x86-64 基线 SSE2，拒绝 VEX/EVEX、BMI1/2、AVX）。
- 无 XSAVE 的 CPU（`qemu64`）上 `proc_hw_enable_simd` 现在设置
  CR4.OSFXSR/OSXMMEXCPT，让 gcc 常用的 `movaps/pxor` 清零序列不会 #UD。

### 最终实机验收

QEMU/OVMF 端到端引导已打通：20/20 冒烟标记全部命中，包括
`AI OS first token: 11 (from 1:/TINY.GGUF)`。开机自检的 `probe_ok` 正常
退出、`probe_bad` 被 #PF 单独杀掉，GGUF 推理探针以 `exit(0)` 结束，
无 #UD、无 Triple fault。四个 CI job 全部 success。
