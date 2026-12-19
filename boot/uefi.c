/* ==========================================================================
 * AI OS —— UEFI 引导程序（BOOTX64.EFI, PE32+ EFI Application）
 *
 * 职责：从自身所在的 FAT 卷读取 AIKERNEL.ELF，按 PT_LOAD 装载到物理地址，
 *       收集 GOP 帧缓冲与 UEFI 内存映射，ExitBootServices，跳入内核。
 * 约定：UEFI 使用 MS x64 ABI；内核使用 SysV AMD64 ABI，切换由 jump.S 完成。
 * ========================================================================== */
#include <ai/uefi.h>
#include <ai/elf64.h>
#include <ai/boot_info.h>

static struct efi_system_table  *g_st;
static struct efi_boot_services *g_bs;

/* 锚点：产生一条 R_X86_64_RELATIVE 重定位，objcopy 据此生成 PE .reloc，
   固件把镜像加载到任意基址时也能修正数据段中的绝对地址。 */
__attribute__((used, section(".data")))
static void *const g_reloc_anchor = (void *)&g_st;

/* jump.S：SysV ABI 入口，切换栈后永远不返回 */
extern void ai_enter_kernel(uint64_t entry, uint64_t stack_top,
                            struct ai_boot_info *info) __attribute__((sysv_abi));

static void *ai_memcpy(void *dst, const void *src, UINTN n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    for (UINTN i = 0; i < n; ++i) d[i] = s[i];
    return dst;
}

static void ai_memset(void *dst, int c, UINTN n)
{
    uint8_t *d = dst;
    for (UINTN i = 0; i < n; ++i) d[i] = (uint8_t)c;
}

static inline uint8_t io_in8(uint16_t port)
{
    uint8_t v;
    __asm__ volatile("inb %w1, %b0" : "=a"(v) : "d"(port));
    return v;
}

/* 0x402 (QEMU isa-debugcon) 是无状态的独立通道，无条件先写，保证诊断
   绝不因串口状态而丢失。0x3f8 串口只做「有界尽力而为」：THRE 轮询上限
   取很小的值，超时就跳过该字符，绝不阻塞引导流程（QEMU 里每次 inb 都是
   VM exit，过大的上限会让一次 efi_print 卡到冒烟超时）。
   dbg_mark() 只发一个 ASCII，用于定位固件交接与各阶段进度。 */
static void serial_char(uint8_t c)
{
    __asm__ volatile("outb %b0, %w1" : : "a"(c), "Nd"((uint16_t)0x402) : "memory");
    uint32_t spin = 0;
    while (!(io_in8(0x3fd) & 0x20) && ++spin < 256)
        __asm__ volatile("pause");
    if (io_in8(0x3fd) & 0x20)
        __asm__ volatile("outb %b0, %w1" : : "a"(c), "d"((uint16_t)0x3f8) : "memory");
}

static void dbg_mark(uint8_t c) { serial_char(c); serial_char('\r'); serial_char('\n'); }

static void serial_puts(const CHAR16 *s)
{
    for (UINTN i = 0; s[i]; ++i)
        serial_char((uint8_t)(s[i] > 0x7f ? '?' : s[i]));
}

static void efi_print(const CHAR16 *s)
{
    /* 只走 0x402/0x3f8 两个不依赖固件协议的通道。ConOut 的 OutputString
       在无显示设备的固件上可能阻塞/异常，导致引导进度丢失；内核起来后
       自有 GOP 帧缓冲与 VGA/串口 console，引导阶段无需 ConOut。 */
    serial_puts(s);
}

/* 逐字符直接输出，不构造栈上 UCS-2 缓冲、不查静态表：die() 常在异常
   路径上调用，任何额外的数据依赖都可能让状态码本身都丢掉。 */
static void efi_print_hex(uint64_t v)
{
    serial_char('0');
    serial_char('x');
    for (int i = 15; i >= 0; --i) {
        uint8_t n = (uint8_t)((v >> (i * 4)) & 0xf);
        serial_char(n < 10 ? (uint8_t)('0' + n) : (uint8_t)('A' + n - 10));
    }
}

static void efi_halt(void)
{
    for (;;) __asm__ volatile("pause");
}

static void die(const CHAR16 *msg, EFI_STATUS status)
{
    efi_print(L"\r\nAI Boot ERROR: ");
    efi_print(msg);
    efi_print(L"  status=");
    efi_print_hex(status);
    efi_print(L"\r\n");
    efi_halt();
}

#define EFI_LOCATE_BY_PROTOCOL 2

/* ---- 引导程序自带的 FAT32 读取（BlockIo 路径） ----
   带 FilePath 节点的启动项加载时，LoadedImage->DeviceHandle 是分区句柄，
   上面只有 BlockIo / DevicePath，没有 SimpleFileSystem。此时与其依赖
   固件去枚举卷，不如直接用 BlockIo 读扇区、自己解析 FAT32 找 AIKERNEL.ELF。
   这条路径只依赖 handle_protocol（已验证）与 BlockIo 协议。 */
typedef EFI_STATUS (EFIAPI *efi_block_read_fn)(
    struct efi_block_io_protocol *, uint32_t, uint64_t, UINTN, void *);

static EFI_STATUS bio_read(struct efi_block_io_protocol *bio, uint64_t lba,
                           UINTN bytes, void *buf)
{
    efi_block_read_fn fn = (efi_block_read_fn)(uintptr_t)bio->read_blocks;
    if (!fn || !bio->media) return EFI_DEVICE_ERROR;
    return fn(bio, bio->media->media_id, lba, bytes, buf);
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int eq_bytes(const uint8_t *a, const char *b, UINTN n)
{
    for (UINTN i = 0; i < n; ++i)
        if (a[i] != (uint8_t)b[i]) return 0;
    return 1;
}

static EFI_STATUS fat_read_kernel(struct efi_block_io_protocol *bio,
                                  void **out, UINTN *out_size)
{
    uint8_t *sec = NULL, *cbuf = NULL, *kbuf = NULL;
    EFI_STATUS s = g_bs->allocate_pool(EfiLoaderData, 512, (void **)&sec);
    if (EFI_ERROR(s)) { dbg_mark('w'); return s; }
    s = bio_read(bio, 0, 512, sec);
    if (EFI_ERROR(s)) { dbg_mark('x'); goto fail; }

    uint16_t bps  = rd16(sec + 11);
    uint8_t  spc  = sec[13];
    uint16_t rsvd = rd16(sec + 14);
    uint8_t  nf   = sec[16];
    uint32_t fsz  = rd32(sec + 36);
    uint32_t root = rd32(sec + 44);
    if (bps != 512 || spc == 0 || fsz == 0 || root < 2 || nf == 0) {
        dbg_mark('y'); s = EFI_LOAD_ERROR; goto fail;
    }
    uint32_t fat0  = rsvd;
    uint32_t data0 = rsvd + (uint32_t)nf * fsz;
    uint32_t csize = (uint32_t)spc * 512;

    s = g_bs->allocate_pool(EfiLoaderData, csize, (void **)&cbuf);
    if (EFI_ERROR(s)) { dbg_mark('z'); goto fail; }

    uint32_t c = root, first = 0, fsize = 0;
    int found = 0;
    for (int guard = 0; c >= 2 && c < 0x0FFFFFF8 && guard < 4096; ++guard) {
        s = bio_read(bio, data0 + (uint64_t)(c - 2) * spc, csize, cbuf);
        if (EFI_ERROR(s)) goto fail;
        for (uint32_t o = 0; o + 32 <= csize; o += 32) {
            const uint8_t *e = cbuf + o;
            if (e[0] == 0x00) goto scan_done;
            if (e[0] == 0xE5 || (e[11] & 0x18)) continue;
            if (eq_bytes(e, "AIKERNEL", 8) && eq_bytes(e + 8, "ELF", 3)) {
                first = ((uint32_t)rd16(e + 20) << 16) | rd16(e + 26);
                fsize = rd32(e + 28);
                found = 1;
                goto scan_done;
            }
        }
        s = bio_read(bio, fat0 + (c * 4) / 512, 512, sec);
        if (EFI_ERROR(s)) goto fail;
        c = rd32(sec + (c * 4) % 512) & 0x0FFFFFFF;
    }
scan_done:
    if (!found || fsize == 0 || fsize > (64ULL << 20) || first < 2) {
        dbg_mark('v'); s = EFI_NOT_FOUND; goto fail;
    }
    dbg_mark('T');                      /* 找到 AIKERNEL.ELF 目录项 */

    s = g_bs->allocate_pool(EfiLoaderData, fsize, (void **)&kbuf);
    if (EFI_ERROR(s)) { dbg_mark('u'); goto fail; }
    UINTN done = 0;
    c = first;
    for (int guard = 0; done < fsize && c >= 2 && c < 0x0FFFFFF8 && guard < 65536; ++guard) {
        UINTN chunk = csize;
        if (chunk > fsize - done) chunk = fsize - done;
        s = bio_read(bio, data0 + (uint64_t)(c - 2) * spc, csize, cbuf);
        if (EFI_ERROR(s)) goto fail;
        ai_memcpy(kbuf + done, cbuf, chunk);
        done += chunk;
        s = bio_read(bio, fat0 + (c * 4) / 512, 512, sec);
        if (EFI_ERROR(s)) goto fail;
        c = rd32(sec + (c * 4) % 512) & 0x0FFFFFFF;
    }
    if (done < fsize) { dbg_mark('r'); s = EFI_DEVICE_ERROR; goto fail; }

    *out = kbuf;
    *out_size = fsize;
    g_bs->free_pool(sec);
    g_bs->free_pool(cbuf);
    dbg_mark('U');                      /* 内核已完整读入 */
    return EFI_SUCCESS;

fail:
    if (kbuf) g_bs->free_pool(kbuf);
    if (cbuf) g_bs->free_pool(cbuf);
    if (sec)  g_bs->free_pool(sec);
    return s;
}

/* 从 SimpleFileSystem 协议实例读入 AIKERNEL.ELF */
static EFI_STATUS load_from_fs(struct efi_simple_file_system_protocol *fs,
                               void **out, UINTN *out_size)
{
    struct efi_file_protocol *vol = NULL, *file = NULL;
    struct efi_file_info *fi = NULL;
    void *buf = NULL;
    EFI_STATUS s = fs->open_volume(fs, &vol);
    if (EFI_ERROR(s)) { dbg_mark('b'); return s; }
    s = vol->open(vol, &file, (CHAR16 *)L"AIKERNEL.ELF", EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(s)) { dbg_mark('c'); vol->close(vol); return s; }
    dbg_mark('K');                      /* 内核文件已打开 */

    UINTN info_size = sizeof(struct efi_file_info) + 64;
    s = g_bs->allocate_pool(EfiLoaderData, info_size, (void **)&fi);
    if (EFI_ERROR(s)) { dbg_mark('6'); goto out; }
    s = file->get_info(file, &g_efi_file_info_guid, &info_size, fi);
    if (EFI_ERROR(s)) { dbg_mark('7'); goto out; }

    UINTN size = (UINTN)fi->file_size;
    if (size == 0 || size > (64ULL << 20)) { s = EFI_LOAD_ERROR; goto out; }
    s = g_bs->allocate_pool(EfiLoaderData, size, &buf);
    if (EFI_ERROR(s)) { dbg_mark('8'); goto out; }
    UINTN got = size;
    s = file->read(file, &got, buf);
    if (EFI_ERROR(s) || got != size) { dbg_mark('9'); s = s ? s : EFI_DEVICE_ERROR; goto out; }
    dbg_mark('G');                      /* 内核文件已完整读入 */

    *out = buf;
    *out_size = size;
    buf = NULL;
    s = EFI_SUCCESS;

out:
    if (buf) g_bs->free_pool(buf);
    if (fi)  g_bs->free_pool(fi);
    file->close(file);
    vol->close(vol);
    return s;
}

static EFI_STATUS load_from_volume(EFI_HANDLE h, void **out, UINTN *out_size)
{
    struct efi_simple_file_system_protocol *fs = NULL;
    EFI_STATUS s = g_bs->handle_protocol(
        h, &g_efi_simple_file_system_protocol_guid, (void **)&fs);
    if (EFI_ERROR(s) || !fs) { dbg_mark('a'); return s ? s : EFI_NOT_FOUND; }
    return load_from_fs(fs, out, out_size);
}

/* 定位「本引导程序所在的」FAT 卷：多条路径逐级兜底。
   用带 FilePath 节点的启动项加载时，LoadedImage->DeviceHandle 常是
   分区(BlockIo)句柄而非 SimpleFileSystem 卷句柄，故不能只依赖它。 */
static EFI_STATUS read_kernel(EFI_HANDLE image, void **out, UINTN *out_size)
{
    struct efi_loaded_image_protocol *li = NULL;
    EFI_STATUS s = g_bs->handle_protocol(
        image, &g_efi_loaded_image_protocol_guid, (void **)&li);
    if (EFI_ERROR(s) || !li) { dbg_mark('1'); return s ? s : EFI_NOT_FOUND; }

    /* 路径 B（优先）：DeviceHandle 上的 BlockIo 自读 FAT32。
       只依赖 handle_protocol，绕开固件卷枚举与 SimpleFS 协议安装位置。 */
    struct efi_block_io_protocol *bio = NULL;
    s = g_bs->handle_protocol(li->device_handle,
                              &g_efi_block_io_protocol_guid, (void **)&bio);
    dbg_mark('V');
    if (!EFI_ERROR(s) && bio) {
        s = fat_read_kernel(bio, out, out_size);
        if (!EFI_ERROR(s)) { dbg_mark('W'); return EFI_SUCCESS; }
    }

    /* 路径 0：LocateProtocol 直接取 SimpleFileSystem 实例。
       该函数指针偏移 0x140 也用于 collect_framebuffer，最少依赖。 */
    struct efi_simple_file_system_protocol *fs0 = NULL;
    s = g_bs->locate_protocol(&g_efi_simple_file_system_protocol_guid,
                              NULL, (void **)&fs0);
    dbg_mark('P');
    if (!EFI_ERROR(s) && fs0) {
        s = load_from_fs(fs0, out, out_size);
        if (!EFI_ERROR(s)) { dbg_mark('Q'); return EFI_SUCCESS; }
    }

    /* 路径 1：LoadedImage->DeviceHandle（普通 removable media 启动） */
    s = load_from_volume(li->device_handle, out, out_size);
    if (!EFI_ERROR(s)) { dbg_mark('H'); return EFI_SUCCESS; }
    dbg_mark('2');

    /* 路径 2：按 LoadedImage->FilePath 前缀反查卷句柄 */
    void *dp = li->file_path;
    EFI_HANDLE vol_handle = NULL;
    s = g_bs->locate_device_path(&g_efi_simple_file_system_protocol_guid,
                                 &dp, &vol_handle);
    if (!EFI_ERROR(s) && vol_handle) {
        s = load_from_volume(vol_handle, out, out_size);
        if (!EFI_ERROR(s)) { dbg_mark('I'); return EFI_SUCCESS; }
    }
    dbg_mark('3');

    /* 路径 3：枚举所有 SimpleFileSystem 卷，逐个找含内核文件的那个 */
    UINTN count = 0;
    EFI_HANDLE *handles = NULL;
    s = g_bs->locate_handle_buffer(EFI_LOCATE_BY_PROTOCOL,
                                   &g_efi_simple_file_system_protocol_guid,
                                   NULL, &count, &handles);
    if (!EFI_ERROR(s) && handles) {
        EFI_STATUS last = EFI_NOT_FOUND;
        for (UINTN i = 0; i < count; ++i) {
            last = load_from_volume(handles[i], out, out_size);
            if (!EFI_ERROR(last)) {
                g_bs->free_pool(handles);
                dbg_mark('J');
                return EFI_SUCCESS;
            }
        }
        g_bs->free_pool(handles);
        return last;
    }
    dbg_mark('4');
    return s ? s : EFI_NOT_FOUND;
}

/* 解析 ELF64 并装载所有 PT_LOAD 段（恒等映射下 p_paddr 即物理地址） */
static EFI_STATUS load_elf(void *buf, UINTN size, uint64_t *entry,
                           uint64_t *lo, uint64_t *hi)
{
    if (size < sizeof(struct elf64_ehdr)) return EFI_LOAD_ERROR;
    const struct elf64_ehdr *eh = buf;

    if (eh->ident[0] != 0x7f || eh->ident[1] != 'E' ||
        eh->ident[2] != 'L'  || eh->ident[3] != 'F' ||
        eh->ident[4] != ELFCLASS64 || eh->ident[5] != ELFDATA2LSB ||
        eh->ident[6] != EV_CURRENT || eh->type != ET_EXEC ||
        eh->machine != EM_X86_64 || eh->version != EV_CURRENT ||
        eh->phentsize != sizeof(struct elf64_phdr) ||
        eh->phnum == 0 || eh->phnum > 64)
        return EFI_LOAD_ERROR;
    if (eh->phoff + (uint64_t)eh->phnum * eh->phentsize > size)
        return EFI_LOAD_ERROR;

    uint64_t min = ~0ULL, max = 0;
    for (uint16_t i = 0; i < eh->phnum; ++i) {
        const struct elf64_phdr *ph =
            (const struct elf64_phdr *)((const uint8_t *)buf + eh->phoff +
                                        (uint64_t)i * eh->phentsize);
        if (ph->type != PT_LOAD || ph->memsz == 0) continue;
        if (ph->filesz > ph->memsz ||
            ph->offset + ph->filesz > size) return EFI_LOAD_ERROR;

        uint64_t start = ph->paddr & ~(PAGE_SIZE - 1);
        uint64_t end   = (ph->paddr + ph->memsz + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
        UINTN pages = (UINTN)((end - start) / PAGE_SIZE);
        uint64_t phys = start;
        EFI_STATUS s = g_bs->allocate_pages(AllocateAddress, EfiLoaderData,
                                            pages, &phys);
        if (EFI_ERROR(s)) return s;   /* 该物理区间已被固件占用 */

        ai_memcpy((void *)(uintptr_t)ph->paddr,
                  (const uint8_t *)buf + ph->offset, ph->filesz);
        ai_memset((void *)(uintptr_t)(ph->paddr + ph->filesz), 0,
                  ph->memsz - ph->filesz);
        if (start < min) min = start;
        if (end   > max) max = end;
    }
    if (min == ~0ULL) return EFI_LOAD_ERROR;

    *entry = eh->entry;
    *lo = min;
    *hi = max;
    return EFI_SUCCESS;
}

/* ==========================================================================
 * 启动介质识别：LoadedImage->DeviceHandle 指向本引导程序所在的卷，
 * 通过 Device Path（HardDrive / CDROM 节点）与 BlockIO Media 拿到
 * 分区起始 LBA、磁盘签名、只读/可移动属性，写入 boot_info 供内核持久化层
 * 决定「运行时日志 / 设置 / 状态存放在启动设备的哪个分区」。
 * ISO(El Torito) 启动时该卷是 CD 上的 FAT 引导镜像且只读，内核会
 * 在同一设备的可写分区上落盘状态。
 * ========================================================================== */
static void collect_boot_media(EFI_HANDLE image, struct ai_boot_info *bi)
{
    struct efi_loaded_image_protocol *li = NULL;
    struct efi_device_path_protocol *dp = NULL;
    struct efi_block_io_protocol *bio = NULL;
    EFI_STATUS s;

    s = g_bs->handle_protocol(image, &g_efi_loaded_image_protocol_guid, (void **)&li);
    if (EFI_ERROR(s) || !li || !li->device_handle) return;
    EFI_HANDLE dev = li->device_handle;
    dbg_mark('0');

    s = g_bs->handle_protocol(dev, &g_efi_block_io_protocol_guid, (void **)&bio);
    const struct efi_block_io_media *m = (!EFI_ERROR(s) && bio) ? bio->media : NULL;
    dbg_mark('1');

    s = g_bs->handle_protocol(dev, &g_efi_device_path_protocol_guid, (void **)&dp);
    dbg_mark('2');
    if (!EFI_ERROR(s) && dp) {
        const uint8_t *p = (const uint8_t *)dp;
        uint32_t total = 0;
        for (int guard = 0; guard < 64; ++guard) {
            const struct efi_device_path_protocol *n =
                (const struct efi_device_path_protocol *)p;
            if (n->length < 4 || total + n->length > 4096) break;
            total += n->length;
            if (n->type == EFI_DP_TYPE_MEDIA && n->subtype == EFI_DP_MEDIA_HD &&
                n->length >= sizeof(struct efi_hard_drive_device_path)) {
                const struct efi_hard_drive_device_path *hd =
                    (const struct efi_hard_drive_device_path *)p;
                bi->boot_part_start = hd->partition_start;
                bi->boot_part_size = hd->partition_size;
                bi->boot_part_number = (uint8_t)hd->partition_number;
                bi->boot_mbr_type = hd->mbr_type;
                bi->boot_sig_type = hd->signature_type;
                ai_memcpy(bi->boot_signature, hd->signature, 16);
                bi->boot_has_dp = 1;
            } else if (n->type == EFI_DP_TYPE_MEDIA &&
                       n->subtype == EFI_DP_MEDIA_CDROM) {
                bi->boot_cdrom_dp = 1;
                bi->boot_has_dp = 1;
            }
            if (n->type == EFI_DP_TYPE_END && n->subtype == EFI_DP_END_ENTIRE) break;
            p += n->length;
        }
        if (total) {
            void *copy = NULL;
            if (!EFI_ERROR(g_bs->allocate_pool(EfiLoaderData, total, &copy)) && copy) {
                ai_memcpy(copy, dp, total);
                bi->boot_dev_path = (uint64_t)(uintptr_t)copy;
                bi->boot_dev_path_size = total;
            }
        }
    }
    dbg_mark('3');

    if (m) {
        bi->boot_media_blocks = m->last_block + 1;
        bi->boot_readonly = m->read_only ? 1 : 0;
        bi->boot_removable = m->removable_media ? 1 : 0;
        bi->boot_logical_part = m->logical_partition ? 1 : 0;
        uint32_t bs = m->block_size;
        uint8_t shift = 0;
        while ((1u << shift) < bs && shift < 15) ++shift;
        bi->boot_block_shift = shift;
    } else {
        bi->boot_block_shift = 9;
    }
    dbg_mark('8');

    if (bi->boot_cdrom_dp || (m && m->block_size == 2048) ||
        (bi->boot_readonly && bi->boot_removable))
        bi->boot_media_kind = AI_BOOT_MEDIA_ISO;
    else if (bi->boot_removable)
        bi->boot_media_kind = AI_BOOT_MEDIA_REMOVABLE;
    else if (m || bi->boot_has_dp)
        bi->boot_media_kind = AI_BOOT_MEDIA_FIXED;
    else
        bi->boot_media_kind = AI_BOOT_MEDIA_UNKNOWN;

    bi->persist_magic = AI_BOOT_PERSIST_MAGIC;
    dbg_mark('4');

    efi_print(L"AI OS | boot media=");
    dbg_mark('5');
    static const CHAR16 *const kinds[] = {
        L"unknown", L"fixed/img", L"removable", L"ISO/CD", L"RAM"
    };
    dbg_mark('6');
    efi_print((CHAR16 *)kinds[bi->boot_media_kind > 4 ? 0 : bi->boot_media_kind]);
    dbg_mark('7');
    if (bi->boot_has_dp && bi->boot_part_start) {
        efi_print(L" part_start=");
        /* 十进制打印分区起始 LBA */
        CHAR16 num[24];
        uint64_t v = bi->boot_part_start;
        int n = 0;
        if (!v) num[n++] = L'0';
        while (v) { num[n++] = (CHAR16)(L'0' + v % 10); v /= 10; }
        CHAR16 out[24];
        for (int i = 0; i < n; ++i) out[i] = num[n - 1 - i];
        out[n] = 0;
        efi_print(out);
    }
    efi_print(L"\r\n");
}

static void collect_framebuffer(struct ai_boot_info *bi)
{
    struct efi_graphics_output_protocol *gop = NULL;
    EFI_STATUS s = g_bs->locate_protocol(&g_efi_graphics_output_protocol_guid,
                                         NULL, (void **)&gop);
    if (EFI_ERROR(s) || !gop || !gop->mode || !gop->mode->info) return;
    bi->fb_base   = gop->mode->framebuffer_base;
    bi->fb_size   = gop->mode->framebuffer_size;
    bi->fb_width  = gop->mode->info->width;
    bi->fb_height = gop->mode->info->height;
    bi->fb_pitch  = gop->mode->info->pixels_per_scan_line;
    bi->fb_bpp    = 32;
}

/* 标准 UEFI 交接：取映射 -> ExitBootServices；map key 变化则重试 */
static EFI_STATUS exit_boot(EFI_HANDLE image, struct ai_boot_info *bi)
{
    UINTN map_size = 0, key = 0, desc_size = 0;
    uint32_t desc_version = 0;
    void *map = NULL;

    EFI_STATUS s = g_bs->get_memory_map(&map_size, NULL, &key, &desc_size,
                                        &desc_version);
    if (s != EFI_BUFFER_TOO_SMALL && EFI_ERROR(s)) return s;
    map_size += desc_size * 8;
    s = g_bs->allocate_pool(EfiLoaderData, map_size, &map);
    if (EFI_ERROR(s)) return s;

    for (int attempt = 0; attempt < 8; ++attempt) {
        UINTN sz = map_size;
        s = g_bs->get_memory_map(&sz, (struct efi_memory_descriptor *)map,
                                 &key, &desc_size, &desc_version);
        if (s == EFI_BUFFER_TOO_SMALL) {
            map_size = sz + desc_size * 4;
            g_bs->free_pool(map);
            s = g_bs->allocate_pool(EfiLoaderData, map_size, &map);
            if (EFI_ERROR(s)) return s;
            continue;
        }
        if (EFI_ERROR(s)) return s;

        bi->mmap = (uint64_t)(uintptr_t)map;
        bi->mmap_size = sz;
        bi->mmap_desc_size = desc_size;
        bi->mmap_desc_version = desc_version;

        s = g_bs->exit_boot_services(image, key);
        if (!EFI_ERROR(s)) return EFI_SUCCESS;
        /* 失败说明 map key 已失效，允许再取一次映射 */
    }
    return EFI_LOAD_ERROR;
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE image, struct efi_system_table *st)
{
    /* 入口第一探针：不依赖任何全局变量/重定位/固件协议。
       A 出现 => 固件确实调用了 PE 入口；A 不出现 => 卡在 StartImage 之前。 */
    dbg_mark('A');
    g_st = st;
    if (!st || !st->boot_services) { dbg_mark('X'); return EFI_LOAD_ERROR; }
    g_bs = st->boot_services;
    dbg_mark('B');                  /* SystemTable / BootServices 有效 */

    efi_print(L"AI OS | UEFI bootloader (x86_64-ai-none-msabi)\r\n");
    dbg_mark('C');                  /* efi_print 与 .data 重定位均正常 */

    void *kernel = NULL;
    UINTN kernel_size = 0;
    EFI_STATUS s = read_kernel(image, &kernel, &kernel_size);
    if (EFI_ERROR(s)) die(L"cannot read AIKERNEL.ELF", s);
    dbg_mark('D');                  /* 从 ESP 读到 AIKERNEL.ELF */

    uint64_t entry = 0, klo = 0, khi = 0;
    s = load_elf(kernel, kernel_size, &entry, &klo, &khi);
    if (EFI_ERROR(s)) die(L"cannot load ELF64 kernel", s);
    dbg_mark('E');                  /* ELF 段已装载 */
    /* 引导后半段只做同步固件调用，关掉 PIT 中断避免固件定时器处理例程
       在 ExitBootServices 之前插入执行（CI 上观测到一次 #UD 发生在固件
       定时器中断上下文中，导致引导停滞）。内核由 proc_hw_init 自行 sti。 */
    __asm__ volatile("cli");
    dbg_mark('l');

    struct ai_boot_info *bi = NULL;
    s = g_bs->allocate_pool(EfiLoaderData, sizeof(*bi), (void **)&bi);
    if (EFI_ERROR(s)) die(L"cannot allocate boot info", s);
    dbg_mark('f');                  /* boot_info 已分配 */
    ai_memset(bi, 0, sizeof(*bi));
    bi->magic = AI_BOOT_MAGIC;
    bi->version = AI_BOOT_VERSION;
    bi->kernel_phys_start = klo;
    bi->kernel_phys_end = khi;
    collect_framebuffer(bi);
    dbg_mark('g');                  /* GOP 帧缓冲信息收集完成 */
    collect_boot_media(image, bi);
    dbg_mark('h');                  /* 启动介质信息收集完成 */

    /* 内核栈：64 KiB，SysV ABI 要求栈顶 16 字节对齐 */
    uint64_t stack = 0;
    s = g_bs->allocate_pages(AllocateAnyPages, EfiLoaderData, 16, &stack);
    if (EFI_ERROR(s)) die(L"cannot allocate kernel stack", s);
    uint64_t stack_top = stack + 16 * PAGE_SIZE;
    dbg_mark('i');                  /* 内核栈已分配 */

    efi_print(L"AI OS | kernel @ ");
    dbg_mark('j');
    efi_print_hex(entry);
    dbg_mark('k');
    efi_print(L", leaving UEFI...\r\n");
    dbg_mark('F');                  /* 即将 ExitBootServices */

    s = exit_boot(image, bi);
    if (EFI_ERROR(s)) {
        efi_print(L"AI Boot ERROR: ExitBootServices failed ");
        efi_print_hex(s);
        efi_halt();
    }

    ai_enter_kernel(entry, stack_top, bi);
    return EFI_LOAD_ERROR;   /* 不可达 */
}
