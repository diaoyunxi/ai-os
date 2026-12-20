/* AI OS 中断子系统：IDT(48 门) + 8259A PIC(0x20/0x28) + 8254 PIT(100Hz) */
#include "irq.h"
#include "console.h"
#include "proc.h"

struct idt_entry {
    uint16_t off_lo;
    uint16_t sel;
    uint8_t  ist, flags;
    uint16_t off_mid;
    uint32_t off_hi;
    uint32_t zero;
} __attribute__((packed));

struct idt_ptr { uint16_t limit; uint64_t base; } __attribute__((packed));

static struct idt_entry idt[48];
static irq_handler_t handlers[16];
static void (*tick_hook)(void);
static uint64_t ticks;

extern void *irq_stub_table[];

static inline void outb(uint16_t p, uint8_t v)
{ __asm__ volatile("outb %b0, %w1" : : "a"(v), "d"(p)); }
static inline uint8_t inb(uint16_t p)
{ uint8_t v; __asm__ volatile("inb %w1, %b0" : "=a"(v) : "d"(p)); return v; }
static inline void io_wait(void) { outb(0x80, 0); }

/* 返回下一个进程的中断帧 rsp；0 表示继续当前执行流 */
uint64_t irq_dispatch(uint64_t vector, uint64_t frame_rsp)
{
    if (vector >= 32 && vector <= 47) {
        uint8_t irq = (uint8_t)(vector - 32);
        /* 先 ack：主片 IRQ2 级联的从片也要处理 */
        if (irq >= 8) outb(0xa0, 0x20);
        outb(0x20, 0x20);
        if (irq == IRQ_TIMER) {
            ++ticks;
            if (tick_hook) tick_hook();
            return sched_frame(frame_rsp);       /* 抢占式轮转调度 */
        }
        if (handlers[irq]) handlers[irq]();
        return 0;
    }
    /* #PF 先尝试按需分页补页：成功则重跑故障指令，不做调度也不杀进程 */
    if (vector == 14 && proc_try_demand_page(frame_rsp)) return 0;
    /* 用户态异常（#PF/#GP/#UD/#DF）：杀掉该进程并调度，内核继续运行 */
    if (proc_on_exception(vector, frame_rsp)) return sched_frame(frame_rsp);
    /* 内核态异常：打印向量号后停机，便于定位底层问题 */
    console_puts("[AI OS] CPU exception vector ");
    console_put_u64(vector);
    console_puts(", halted\n");
    { extern uint64_t proc_hw_cr2(void);
      console_puts("kernel fault cr2="); console_put_hex(proc_hw_cr2());
      console_puts("\n"); }
    for (;;) __asm__ volatile("hlt");
    return 0;
}

static void idt_set(int n, uint64_t handler)
{
    idt[n].off_lo  = (uint16_t)(handler & 0xffff);
    idt[n].off_mid = (uint16_t)((handler >> 16) & 0xffff);
    idt[n].off_hi  = (uint32_t)(handler >> 32);
    idt[n].sel     = 0x08;
    idt[n].ist     = 0;
    idt[n].flags   = 0x8e;      /* present, DPL0, 64-bit interrupt gate */
    idt[n].zero    = 0;
}

void irq_init(void)
{
    for (int i = 0; i < 48; ++i) idt_set(i, (uint64_t)(uintptr_t)irq_stub_table[i]);
    struct idt_ptr p = { sizeof(idt) - 1, (uint64_t)(uintptr_t)idt };
    __asm__ volatile("lidt %0" : : "m"(p));

    /* ICW1..4：主片 0x20-0x27，从片 0x28-0x2f，级联 IRQ2 */
    outb(0x20, 0x11); io_wait(); outb(0xa0, 0x11); io_wait();
    outb(0x21, 0x20); io_wait(); outb(0xa1, 0x28); io_wait();
    outb(0x21, 0x04); io_wait(); outb(0xa1, 0x02); io_wait();
    outb(0x21, 0x01); io_wait(); outb(0xa1, 0x01); io_wait();
    outb(0x21, 0x00); io_wait();  /* 先全屏蔽，按需 unmask */
    outb(0xa1, 0x00); io_wait();
}

void irq_register(uint8_t irq, irq_handler_t h)
{
    if (irq >= 16) return;
    handlers[irq] = h;
    uint16_t port = irq >= 8 ? 0xa1 : 0x21;
    uint8_t bit = (uint8_t)(irq & 7);
    outb(port, (uint8_t)(inb(port) & ~(1u << bit)));
}

void irq_enable(void) { __asm__ volatile("sti"); }

void pit_init(uint32_t hz)
{
    uint32_t div = 1193182u / (hz ? hz : 100);
    if (div > 0xffff) div = 0xffff;
    outb(0x43, 0x36);            /* ch0, lobyte/hibyte, mode 3 */
    outb(0x40, (uint8_t)(div & 0xff));
    outb(0x40, (uint8_t)(div >> 8));
    irq_register(IRQ_TIMER, (irq_handler_t)0);
    /* 确保 IRQ0 未被屏蔽 */
    outb(0x21, (uint8_t)(inb(0x21) & ~1u));
}

uint64_t irq_ticks(void) { return ticks; }
void irq_tick_hook(void (*fn)(void)) { tick_hook = fn; }
