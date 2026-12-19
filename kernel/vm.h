#ifndef AI_KERNEL_VM_H
#define AI_KERNEL_VM_H

/* ==========================================================================
 * AI OS 虚拟内存：x86_64 四级页表、每进程独立地址空间
 *
 * 布局（低半区，PML4[0] 覆盖 0..512GiB）：
 *   0x00000000 - 0x00400000  内核镜像/保留（2MiB 大页，U/S=0，NX 按段）
 *   0x00400000 - 0x40000000  用户进程私有区（4KiB 页，U/S=1，默认 NX）
 *   0x40000000 - 4GiB        内核直接映射（1GiB 大页，U/S=0，NX=1；
 *                            CPU 无 PDPE1GB 时展开为 2MiB 页，语义相同）
 *
 * 每个进程有独立的 PML4 / PDPT / PD / PT，但 PDPT[1..3] 与内核共享
 * （supervisor-only 直接映射），内核区 PD 项也复制为 supervisor-only。
 * 因此用户态访问任何内核/其它进程物理页都会触发 #PF。
 * ========================================================================== */
#include <stdint.h>
#include <ai/boot_info.h>

#define VM_PAGE       0x1000ULL
#define VM_BIG2M      0x200000ULL
#define VM_BIG1G      0x40000000ULL
#define VM_USER_MIN   0x00400000ULL   /* 与 toolchain/linker/user.ld 一致 */
#define VM_USER_MAX   0x40000000ULL   /* PDPT[0] 覆盖 0..1GiB，保守上限 */

#define VM_U   0x01u                  /* U/S = 1（用户可访问） */
#define VM_W   0x02u                  /* RW */
#define VM_X   0x04u                  /* 可执行（清 NX） */

#define PTE_P   0x001ull
#define PTE_W   0x002ull
#define PTE_U   0x004ull
#define PTE_PS  0x080ull
#define PTE_NX  (1ull << 63)
#define PTE_ADDR 0x000ffffffffff000ULL

struct vm_space {
    uint64_t *pml4;                   /* 恒等映射下可直接读写 */
    uint64_t *pdpt;
    uint64_t *pd;
    uint64_t cr3;                     /* pml4 物理地址 */
    uint32_t  maps;                   /* 已建立的 4KiB 用户映射数 */
};

/* 内核初始化：建内核页表、开 NXE/WP、切 CR3（此时仍是恒等映射） */
void vm_init(const struct ai_boot_info *bi);
uint64_t vm_kernel_cr3(void);
void     vm_activate(uint64_t cr3);   /* 写 CR3（切进程时调用） */

struct vm_space *vm_space_create(void);
void             vm_space_destroy(struct vm_space *s);
int              vm_map(struct vm_space *s, uint64_t va, uint64_t pa, uint32_t flags);
int              vm_unmap(struct vm_space *s, uint64_t va, int free_phys);
/* 查一个虚拟地址：返回 0 成功并给出物理地址与页表 flags（VM_U/VM_W/VM_X） */
int              vm_lookup(struct vm_space *s, uint64_t va,
                           uint64_t *pa, uint32_t *flags);
/* 用户指针校验：区间内每一页都必须存在且 U/S=1，防止越权读写内核/邻居 */
int              vm_check_user(struct vm_space *s, uint64_t va, uint64_t len);
int              vm_is_user_va(uint64_t va);

/* 以下硬件相关操作在 proc_hw.c 实现，host 测试可替换为桩 */
void vm_hw_write_cr3(uint64_t cr3);
void vm_hw_enable_nxe_wp(void);
int  vm_hw_has_1gb_pages(void);

#endif
