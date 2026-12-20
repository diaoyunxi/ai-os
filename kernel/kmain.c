/* ==========================================================================
 * AI OS 内核 v0.1 (x86_64-ai-none-elf)
 * 当前范围：GDT/系统调用入口、UEFI 内存映射与启动介质信息、
 * 图形+串口控制台、网络协议栈、磁盘/分区/文件系统、持久化、aish shell。
 * 页表沿用 UEFI 的恒等映射（ExitBootServices 后固件不再改动页表）；
 * 协作式主循环由 PIT/键盘/串口/网卡中断驱动，磁盘控制器用轮询。
 * ========================================================================== */
#include <ai/boot_info.h>
#include <ai/net.h>
#include <ai/fs.h>
#include <ai/persist.h>
#include "proc.h"
#include "console.h"
#include "fb.h"
#include "cli.h"
#include "settings.h"

struct gdtr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

/* GDT 布局约束（由 SYSCALL/SYSRET 与 iretq 的段语义共同决定）：
   - SYSRET 到 64 位用户态：CS=STAR[63:48]+16=0x1b，SS=STAR[63:48]+8=0x13。
     QEMU/硬件给 SS=0x13 合成 DPL3 缓存，不查 GDT；但之后 ring3 被中断、
     iretq 返回时会重新从 GDT[0x13>>3=2] 即 0x10 项加载，因此它必须是
     DPL3 数据段，否则 #GP(0x10)：gguf_infer 打印完标量自测、一进 syscall
     密集的量化自测就内核态 vector 13 停机。
   - 但 SS 段加载要求 DPL==CPL（DS/ES/FS/GS 才是 DPL>=CPL），CPL0 不能把
     DPL3 的 0x10 装进 SS，否则开机 load_gdt 就 #GP(0x10)->#DF->Triple fault。
     故内核数据段另放 0x28（DPL0），load_gdt 用 0x28 装 DS/SS/ES/FS/GS。
   - SYSCALL 进入内核时 CS=STAR[47:32]=0x08，SS=0x10 由硬件合成 DPL0
     平坦段（64 位模式不查 GDT），与 GDT[2] 内容无关。 */
static uint64_t g_gdt[] __attribute__((aligned(16))) = {
    0x0000000000000000ULL,          /* 0x00 null */
    0x00af9a000000ffffULL,          /* 0x08 ring0 64-bit code */
    0x00cff2000000ffffULL,          /* 0x10 DPL3 data（sysret SS=0x13 / iretq） */
    0x00affa000000ffffULL,          /* 0x18 ring3 64-bit code (0x1b) */
    0x00cff2000000ffffULL,          /* 0x20 ring3 64-bit data (0x23) */
    0x00cf92000000ffffULL,          /* 0x28 ring0 DPL0 data（内核 DS/SS/...） */
    0x0000000000000000ULL,          /* 0x30 TSS 描述符低 8 字节（proc_hw 填） */
    0x0000000000000000ULL           /* 0x38 TSS 描述符高 8 字节 */
};
void syscall_init(void);

static void load_gdt(void)
{
    struct gdtr gd = { sizeof(g_gdt) - 1, (uint64_t)(uintptr_t)&g_gdt };
    __asm__ volatile(
        "lgdt %0\n\t"
        "pushq $0x08\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n\t"
        "1:\n\t"
        "movl $0x28, %%eax\n\t"
        "movl %%eax, %%ds\n\t"
        "movl %%eax, %%es\n\t"
        "movl %%eax, %%ss\n\t"
        "movl %%eax, %%fs\n\t"
        "movl %%eax, %%gs\n\t"
        : : "m"(gd) : "rax", "memory");
}

/* 装载 64 位 TSS 描述符（16 字节占 GDT 两项）并重装 GDTR */
void gdt_set_tss(uint64_t lo, uint64_t hi)
{
    g_gdt[6] = lo;
    g_gdt[7] = hi;
    load_gdt();
}

static void banner(void)
{
    console_puts(
        "  +----------------------------------+\n"
        "  |   A I   O S    v0.1   x86_64     |\n"
        "  +----------------------------------+\n");
}

static void dump_boot_info(const struct ai_boot_info *bi)
{
    console_puts("boot magic   : "); console_put_hex(bi->magic);
    console_puts("  (version "); console_put_u64(bi->version); console_puts(")\n");
    console_puts("kernel       : "); console_put_hex(bi->kernel_phys_start);
    console_puts(" - "); console_put_hex(bi->kernel_phys_end); console_puts("\n");

    if (bi->fb_base) {
        console_puts("framebuffer  : "); console_put_hex(bi->fb_base);
        console_puts("  ");
        console_put_u64(bi->fb_width); console_puts("x");
        console_put_u64(bi->fb_height); console_puts(" @");
        console_put_u64(bi->fb_bpp); console_puts("bpp, ");
        console_put_u64(bi->fb_size >> 10); console_puts(" KiB\n");
    } else {
        console_puts("framebuffer  : none (GOP unavailable)\n");
    }

    if (!bi->mmap || !bi->mmap_desc_size) {
        console_puts("memory map   : missing\n");
        return;
    }
    uint64_t count = bi->mmap_size / bi->mmap_desc_size;
    uint64_t free_pages = 0;
    const struct ai_mem_desc *d = (const struct ai_mem_desc *)(uintptr_t)bi->mmap;
    for (uint64_t i = 0; i < count; ++i) {
        if (d->type == 7 /* EfiConventionalMemory */) free_pages += d->pages;
        /* UEFI 描述符大小可能大于 struct ai_mem_desc，必须按运行时 desc_size 步进 */
        d = (const struct ai_mem_desc *)((const uint8_t *)d + bi->mmap_desc_size);
    }
    console_puts("memory map   : "); console_put_u64(count);
    console_puts(" entries, desc_size "); console_put_u64(bi->mmap_desc_size);
    console_puts(", ver "); console_put_u64(bi->mmap_desc_version); console_puts("\n");
    console_puts("usable RAM   : "); console_put_u64(free_pages >> 8);
    console_puts(" MiB (EfiConventionalMemory)\n");

    if (bi->version >= 2 && bi->persist_magic == AI_BOOT_PERSIST_MAGIC) {
        console_puts("boot media   : kind="); console_put_u64(bi->boot_media_kind);
        console_puts(" readonly="); console_put_u64(bi->boot_readonly);
        console_puts(" removable="); console_put_u64(bi->boot_removable);
        console_puts(" part_lba="); console_put_u64(bi->boot_part_start);
        console_puts("\n");
    }

    console_puts("first regions:\n");
    const struct ai_mem_desc *p = (const struct ai_mem_desc *)(uintptr_t)bi->mmap;
    uint64_t shown = count < 6 ? count : 6;
    for (uint64_t i = 0; i < shown; ++i) {
        console_puts("  type="); console_put_u64(p->type);
        console_puts(" phys="); console_put_hex(p->phys_start);
        console_puts(" pages="); console_put_u64(p->pages);
        console_puts("\n");
        p = (const struct ai_mem_desc *)((const uint8_t *)p + bi->mmap_desc_size);
    }
}

static void fb_num(uint64_t v)
{
    char buf[21];
    int n = 0;
    if (!v) buf[n++] = '0';
    while (v) { buf[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) {
        char s[2] = { buf[--n], 0 };
        fb_puts(s);
    }
}

/* 中英双语图形界面：字库见 assets/font_charset.txt + kernel/font_data.c */
/* 开机自动推理探针：第二块盘的 FAT32 卷上若存在 GGUF_INF.ELF，
   自动 spawn 一个 ring3 进程，由用户态 libc 经 OPEN/READ/MMAP/SBRK
   syscall 读 TINY.GGUF 并打印第一个 token。用于 CI 端到端验收；
   没有该卷/文件时完全跳过，不改变正常启动行为。 */
static void autorun_gguf_probe(void)
{
    static uint8_t elf[262144];
    uint32_t size = 0; int isdir = 0, got = 0;
    console_puts("autorun: enter\n");
    if (fs_stat("1:/GGUF_INF.ELF", &size, &isdir) || isdir || !size) {
        console_puts("autorun: stat GGUF_INF.ELF failed\n"); return;
    }
    console_puts("autorun: stat GGUF_INF.ELF ok size=");
    console_put_u64(size); console_puts("\n");
    if (size > sizeof(elf)) { console_puts("autorun: elf too large\n"); return; }
    if (fs_stat("1:/TINY.GGUF", &size, &isdir) || isdir || !size) {
        console_puts("autorun: stat TINY.GGUF failed\n"); return;
    }
    console_puts("autorun: stat TINY.GGUF ok\n");
    console_puts("autorun: reading GGUF_INF.ELF bytes=");
    console_put_u64(size); console_puts("\n");
    if (fs_read_file("1:/GGUF_INF.ELF", elf, sizeof(elf), (uint32_t *)&got) || !got) {
        console_puts("autorun: read GGUF_INF.ELF failed\n"); return;
    }
    console_puts("autorun: elf bytes="); console_put_u64(got); console_puts("\n");
    console_puts("autorun: spawning GGUF inference ring3 probe\n");
    /* spawn 186 KiB ELF 要分配约 50 个物理页，窗口内 PIT 会多次抢占内核
       idle 并切到已 READY 的进程，g_idle_frame 被反复改写，autorun 迟迟
       无法返回（表现为开机探针一行提示都没有、但内核无任何异常）。
       这一段关中断使其原子完成，随后 sti 让调度器正常运行探针。 */
    __asm__ volatile("cli" ::: "memory");
    int pid = proc_spawn_elf("gguf_infer", elf, got);
    __asm__ volatile("sti" ::: "memory");
    if (pid < 0) console_puts("autorun: spawn failed\n");
}

static void fb_banner(const struct ai_boot_info *bi)
{
    if (fb_init(bi) != 0) return;

    fb_set_fg(0x00a0e8ffu);
    fb_puts("  AI OS v0.1  |  人工智能系统  \n");
    fb_set_fg(0x00505070u);
    fb_puts("----------------------------------------------\n");
    fb_set_fg(0x00f0f0f0u);
    fb_puts("引导程序 : UEFI bootloader (x86_64-ai-none-msabi)\n");
    fb_puts("内核镜像 : ELF64 ET_EXEC (x86_64-ai-none-elf)\n");
    fb_puts("处理器架构 : x86_64  ");
    fb_puts("版本 ");
    fb_num(bi->version);
    fb_puts("\n");

    fb_puts("图形输出 : ");
    if (bi->fb_base) {
        fb_num(bi->fb_width); fb_puts("x"); fb_num(bi->fb_height);
        fb_puts(" "); fb_num(bi->fb_bpp); fb_puts("bpp  帧缓冲 ");
        fb_num(bi->fb_size >> 10); fb_puts(" KiB\n");
    } else {
        fb_puts("无\n");
    }

    fb_puts("内存映射 : "); fb_num(bi->mmap_size / bi->mmap_desc_size);
    fb_puts(" 项  可用内存 ");
    {
        uint64_t free_pages = 0;
        const struct ai_mem_desc *d =
            (const struct ai_mem_desc *)(uintptr_t)bi->mmap;
        for (uint64_t i = 0; i < bi->mmap_size / bi->mmap_desc_size; ++i) {
            if (d->type == 7) free_pages += d->pages;
            d = (const struct ai_mem_desc *)((const uint8_t *)d + bi->mmap_desc_size);
        }
        fb_num(free_pages >> 8);
    }
    fb_puts(" MiB\n");

    fb_set_fg(0x0080ff80u);
    fb_puts("中文 英文 字体 已加载，交叉编译工具链 就绪\n");
    fb_puts("AI OS 启动完成，系统已运行。\n");
}

void kmain(struct ai_boot_info *bi)
{
    console_init();
    persist_early_init();      /* 尽早缓存启动日志，之后落到启动设备分区 */
    settings_init();
    load_gdt();
    syscall_init();
    banner();

    if (!bi || bi->magic != AI_BOOT_MAGIC) {
        console_puts("FATAL: bad boot info magic, halted.\n");
        for (;;) __asm__ volatile("hlt");
    }
    dump_boot_info(bi);
    proc_init(bi);                 /* 自建页表/NXE/WP/TSS，此后用户态与内核隔离 */
    fb_banner(bi);
    net_init(bi, (const struct ai_net_config *)0);
    fs_init();
    fs_selftest();
    persist_init(bi);          /* 定位启动分区、回读设置、日志/状态落盘 */
    console_puts("kmain: entering cli_init\n");
    cli_init(bi);              /* 内含 aish (zsh 风格) shell 初始化 */
    console_puts("kmain: cli_init returned\n");
    console_puts("AI OS is up. network loop running.\n");
    autorun_gguf_probe();
    console_puts("kmain: autorun returned, entering main loop\n");
    if (fb_ready()) {
        fb_set_fg(0x0080ff80u);
        fb_puts("网络协议栈 已就绪，系统 已运行。\n");
    }

    /* 协作式主循环：中断只置标志，收包与协议分派在 net_poll() 内完成 */
    for (;;) {
        cli_poll();
        net_poll();
        persist_poll();
        __asm__ volatile("hlt");
    }
}
