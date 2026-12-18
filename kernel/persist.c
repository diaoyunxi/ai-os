/* ==========================================================================
 * AI OS 持久化层
 *   UEFI 把启动介质(HardDrive/CDROM DevicePath + BlockIO Media)写进 boot_info，
 *   内核在 fs_init 之后把该信息匹配到扫描出的分区，选定持久化卷；
 *   之后所有 console 输出汇聚成 AIOS.LOG，设置写 AIOS.CFG，
 *   启动计数/介质/卷信息写 AIOS.STA，shell 历史写 AIOS.HIS。
 * ========================================================================== */
#include <stdint.h>
#include <ai/persist.h>
#include <ai/fs.h>
#include <ai/boot_info.h>
#include "console.h"
#include "settings.h"

#define LOG_CAP      16384u      /* AIOS.LOG 上限 */
#define PENDING_CAP  8192u       /* 未落盘日志缓冲 */
#define CFG_CAP      1024u
#define STA_CAP      1024u
#define HIS_CAP      8192u
#define FLUSH_TICKS  100u

extern uint64_t irq_ticks(void);

static char     g_prefix[16];
static int      g_vol = -1;
static int      g_boot_part = -1;
static int      g_boot_disk = -1;
static int      g_matched;
static int      g_media;
static int      g_readonly;
static uint64_t g_boot_lba;
static uint32_t g_boot_count;
static uint64_t g_last_poll;
static char     g_last_cfg[CFG_CAP];
static uint8_t  g_pending[PENDING_CAP];
static uint32_t g_pending_len;

static uint32_t slen(const char *s)
{ uint32_t n = 0; while (s[n]) ++n; return n; }
static int seq(const char *a, const char *b, uint32_t n)
{ for (uint32_t i = 0; i < n; ++i) if (a[i] != b[i]) return 0; return 1; }
static void cp(void *d, const void *s, uint32_t n)
{ uint8_t *a = d; const uint8_t *b = s; for (uint32_t i = 0; i < n; ++i) a[i] = b[i]; }

static void dec(char *b, uint64_t v)
{
    char t[21];
    uint32_t n = 0;
    if (!v) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + v % 10); v /= 10; }
    uint32_t k = 0;
    while (n) b[k++] = t[--n];
    b[k] = 0;
}

/* console sink：只做内存汇聚，绝不在此写盘（避免递归） */
static void log_sink(const char *s, uint32_t n)
{
    if (!n) return;
    if (n >= PENDING_CAP) { cp(g_pending, s + n - PENDING_CAP, PENDING_CAP); g_pending_len = PENDING_CAP; return; }
    if (g_pending_len + n > PENDING_CAP) {
        uint32_t keep = PENDING_CAP - n;
        cp(g_pending, g_pending + g_pending_len - keep, keep);
        g_pending_len = keep;
    }
    cp(g_pending + g_pending_len, s, n);
    g_pending_len += n;
}

void persist_early_init(void)
{
    g_vol = -1; g_boot_part = -1; g_boot_disk = -1;
    g_pending_len = 0;
    g_prefix[0] = 0;
    console_set_sink(log_sink);
}

/* ---------- 卷路径与文件读写 ---------- */
const char *persist_prefix(void) { return g_prefix; }
int persist_ready(void) { return g_vol >= 0; }
int persist_volume(void) { return g_vol; }
int persist_media_kind(void) { return g_media; }
int persist_boot_part_matched(void) { return g_matched; }
uint32_t persist_boot_count(void) { return g_boot_count; }

static int make_path(char *buf, uint32_t cap, const char *name)
{
    uint32_t p = slen(g_prefix), n = slen(name);
    if (!g_prefix[0] || p + n + 1 > cap) return -1;
    cp(buf, g_prefix, p);
    cp(buf + p, name, n + 1);
    return 0;
}

int persist_load_text(const char *name, char *buf, uint32_t cap, uint32_t *got)
{
    char path[64];
    if (make_path(path, sizeof(path), name)) return -1;
    uint32_t n = 0;
    if (fs_read_file(path, buf, cap - 1, &n)) return -1;
    buf[n] = 0;
    if (got) *got = n;
    return 0;
}

int persist_save_text(const char *name, const char *text)
{
    char path[64];
    if (make_path(path, sizeof(path), name)) return -1;
    return fs_write_file(path, text, slen(text), 1);
}

/* ---------- 启动设备匹配 ---------- */
static const char *media_name(int k)
{
    switch (k) {
    case AI_BOOT_MEDIA_FIXED: return "fixed/img";
    case AI_BOOT_MEDIA_REMOVABLE: return "removable";
    case AI_BOOT_MEDIA_ISO: return "ISO/CD";
    case AI_BOOT_MEDIA_RAM: return "RAM";
    default: return "unknown";
    }
}

/* 介质块 -> 内核 512B 逻辑扇区 */
static uint64_t to_lba512(const struct ai_boot_info *bi, uint64_t blocks)
{
    uint8_t sh = bi->boot_block_shift;
    if (!sh) sh = 9;
    if (sh >= 9) return blocks << (sh - 9);
    return blocks >> (9 - sh);
}

static int vol_of_part(int pi)
{
    for (int v = 0; v < fs_vol_count(); ++v) {
        struct ai_vol_info vi;
        if (!fs_vol_info(v, &vi) && vi.part == pi) return v;
    }
    return -1;
}
static int vol_writable(int v)
{
    struct ai_vol_info vi;
    return !fs_vol_info(v, &vi) && vi.writable;
}

/* 返回选中的卷号；-1 表示降级为内存态 */
static int select_volume(const struct ai_boot_info *bi)
{
    g_boot_part = -1; g_boot_disk = -1; g_matched = 0;
    g_media = bi && bi->persist_magic == AI_BOOT_PERSIST_MAGIC
                  ? (int)bi->boot_media_kind : AI_BOOT_MEDIA_UNKNOWN;
    g_readonly = 0;
    g_boot_lba = 0;
    int readonly = bi && (bi->boot_readonly ||
                         bi->boot_media_kind == AI_BOOT_MEDIA_ISO ||
                         bi->boot_media_kind == AI_BOOT_MEDIA_RAM);
    uint64_t want_start = 0, want_size = 0;
    if (bi && bi->persist_magic == AI_BOOT_PERSIST_MAGIC && bi->boot_part_start) {
        want_start = to_lba512(bi, bi->boot_part_start);
        want_size = to_lba512(bi, bi->boot_part_size);
        g_boot_lba = want_start;
        g_readonly = readonly ? 1 : 0;
    }
    if (want_start) {
        for (int i = 0; i < fs_part_count(); ++i) {
            struct ai_part_info p;
            if (fs_part_info(i, &p)) continue;
            if (p.start == want_start || (want_size && p.sectors == want_size &&
                                          !g_boot_disk /* 只作为辅助匹配 */)) {
                g_boot_part = i; g_boot_disk = p.disk; g_matched = 1; break;
            }
        }
    }
    int v;
    if (g_boot_part >= 0) {
        v = vol_of_part(g_boot_part);
        if (v >= 0 && vol_writable(v) && !readonly) return v;   /* 硬盘/img：引导分区 */
    }
    if (g_boot_disk >= 0) {
        /* ISO/只读介质：同一设备的其它可写分区 */
        for (int i = 0; i < fs_part_count(); ++i) {
            struct ai_part_info p;
            if (fs_part_info(i, &p) || p.disk != g_boot_disk || i == g_boot_part) continue;
            v = vol_of_part(i);
            if (v >= 0 && vol_writable(v)) return v;
        }
    }
    /* 已识别启动设备但整盘不可写：严格留在本设备，不跨盘落盘 */
    if (g_boot_disk >= 0) return -1;
    /* 未能识别启动设备：选第一个可新建文件的卷，状态里标注 unmatched */
    for (v = 0; v < fs_vol_count(); ++v)
        if (vol_writable(v)) return v;
    return -1;
}

/* ---------- 日志文件（追加语义 = 读回 + 尾部拼接 + 覆盖写） ---------- */
static int flush_log(void)
{
    if (!g_pending_len || g_vol < 0) return 0;
    static char old[LOG_CAP];
    uint32_t old_len = 0;
    if (persist_load_text("AIOS.LOG", old, sizeof(old), &old_len) != 0) old_len = 0;
    uint32_t add = g_pending_len;
    if (add > LOG_CAP) add = LOG_CAP;
    uint32_t keep = old_len;
    if (keep + add > LOG_CAP) keep = LOG_CAP - add;
    static char out[LOG_CAP + 1];
    if (keep) cp(out, old + old_len - keep, keep);
    cp(out + keep, g_pending + g_pending_len - add, add);
    out[keep + add] = 0;
    if (persist_save_text("AIOS.LOG", out)) return -1;
    g_pending_len = 0;
    return 1;
}

/* ---------- 状态文件 ---------- */
static void write_status(void)
{
    char b[STA_CAP], num[24];
    uint32_t n = 0;
    const char *hdr = "AIOS_STATE_V1\nboot_count=";
    for (const char *p = hdr; *p; ++p) b[n++] = *p;
    dec(num, g_boot_count);
    for (const char *p = num; *p; ++p) b[n++] = *p;
    b[n++] = '\n';
    const char *keys[] = {"boot_media=", "boot_readonly=", "boot_part_start=",
                          "boot_part_matched=", "persist_vol=", "persist_disk=",
                          "persist_part=", "persist_fstype=", "ticks="};
    char vals[9][32];
    uint32_t i;
    for (i = 0; i < 9; ++i) vals[i][0] = 0;
    {
        const char *p = media_name(g_media);
        for (i = 0; p[i] && i < 31; ++i) vals[0][i] = p[i];
        vals[0][i] = 0;
    }
    dec(vals[1], (uint64_t)g_readonly);
    dec(vals[2], g_boot_lba);
    vals[3][0] = (char)('0' + g_matched); vals[3][1] = 0;
    dec(vals[4], g_vol < 0 ? 0 : (uint64_t)g_vol);
    if (g_boot_disk >= 0) {
        struct ai_disk_info d;
        if (!fs_disk_info(g_boot_disk, &d))
            for (i = 0; d.name[i] && i < 31; ++i) vals[5][i] = d.name[i];
    }
    dec(vals[6], g_boot_part < 0 ? 0 : (uint64_t)g_boot_part);
    if (g_vol >= 0) {
        struct ai_vol_info vi;
        if (!fs_vol_info(g_vol, &vi)) {
            const char *p = fs_type_name(vi.fstype);
            for (i = 0; p[i] && i < 31; ++i) vals[7][i] = p[i];
        }
    }
    dec(vals[8], irq_ticks());
    for (int k = 0; k < 9; ++k) {
        for (const char *p = keys[k]; *p && n + 1 < sizeof(b); ++p) b[n++] = *p;
        for (const char *p = vals[k]; *p && n + 1 < sizeof(b); ++p) b[n++] = *p;
        if (n + 1 < sizeof(b)) b[n++] = '\n';
    }
    b[n] = 0;
    persist_save_text("AIOS.STA", b);
}

static uint32_t parse_boot_count(const char *s)
{
    const char *p = s;
    while (*p) {
        if (p == s || p[-1] == '\n') {
            const char *key = "boot_count=";
            uint32_t i = 0;
            while (key[i] && p[i] == key[i]) ++i;
            if (!key[i]) {
                uint32_t v = 0;
                const char *q = p + i;
                while (*q >= '0' && *q <= '9') { v = v * 10 + (uint32_t)(*q - '0'); ++q; }
                return v;
            }
        }
        ++p;
    }
    return 0;
}

/* ---------- 对外主流程 ---------- */
int persist_init(const struct ai_boot_info *bi)
{
    g_vol = select_volume(bi);
    if (g_vol >= 0) {
        char num[16];
        dec(num, (uint64_t)g_vol);
        uint32_t n = slen(num);
        cp(g_prefix, num, n);
        g_prefix[n] = ':'; g_prefix[n+1] = '/'; g_prefix[n+2] = 0;
    } else {
        g_prefix[0] = 0;
    }

    console_puts("persist: boot media=");
    console_puts(media_name(g_media));
    if (bi && bi->persist_magic == AI_BOOT_PERSIST_MAGIC && bi->boot_part_start) {
        console_puts(" boot_part_lba="); console_put_u64(to_lba512(bi, bi->boot_part_start));
    }
    console_puts(g_matched ? " matched" : " unmatched");
    console_puts("\n");

    if (g_vol < 0) {
        console_puts("persist: no writable partition on boot device; "
                     "logs/settings stay in memory only\n");
        return -1;
    }
    struct ai_vol_info vi;
    fs_vol_info(g_vol, &vi);
    struct ai_part_info pi;
    fs_part_info(vi.part, &pi);
    console_puts("persist: volume="); console_puts(g_prefix);
    console_puts(fs_type_name(vi.fstype));
    struct ai_disk_info di;
    console_puts(" disk=");
    if (!fs_disk_info(pi.disk, &di)) console_puts(di.name);
    console_puts(" part_lba="); console_put_u64(pi.start);
    console_puts("\n");

    /* 设置回读 */
    static char cfg[CFG_CAP];
    if (persist_load_text("AIOS.CFG", cfg, sizeof(cfg), (uint32_t *)0) == 0) {
        int n = settings_load_text(cfg);
        console_puts("persist: AIOS.CFG loaded, "); console_put_u64((uint64_t)n);
        console_puts(" keys\n");
    } else {
        console_puts("persist: AIOS.CFG not found, using defaults\n");
        persist_save_text("AIOS.CFG", "# AIOS.CFG created by AI OS\n");
    }
    settings_serialize(g_last_cfg, sizeof(g_last_cfg));

    /* 状态：启动计数递增 */
    static char sta[STA_CAP];
    if (persist_load_text("AIOS.STA", sta, sizeof(sta), (uint32_t *)0) == 0)
        g_boot_count = parse_boot_count(sta);
    ++g_boot_count;
    write_status();
    console_puts("persist: boot_count="); console_put_u64(g_boot_count);
    console_puts("\n");

    flush_log();                 /* 启动期全部日志落盘 */
    g_last_poll = irq_ticks();
    return 0;
}

int persist_flush(void)
{
    if (g_vol < 0) return 0;
    return flush_log();
}

void persist_poll(void)
{
    uint64_t now = irq_ticks();
    if (now - g_last_poll < FLUSH_TICKS) return;
    g_last_poll = now;
    if (g_vol < 0) return;
    flush_log();
    static char cfg[CFG_CAP];
    settings_serialize(cfg, sizeof(cfg));
    uint32_t cl = slen(cfg);
    if (cl != slen(g_last_cfg) || !seq(cfg, g_last_cfg, cl)) {
        if (!persist_save_text("AIOS.CFG", cfg))
            cp(g_last_cfg, cfg, slen(cfg) + 1);
    }
    /* 每 10 个刷新周期更新一次 uptime */
    static uint32_t sta_tick;
    if (++sta_tick >= 10) { sta_tick = 0; write_status(); }
}

void persist_save_settings_now(void)
{
    static char cfg[CFG_CAP];
    settings_serialize(cfg, sizeof(cfg));
    if (!persist_save_text("AIOS.CFG", cfg))
        cp(g_last_cfg, cfg, slen(cfg) + 1);
}

int persist_save_history(const char *text)
{ return persist_save_text("AIOS.HIS", text); }

int persist_load_history(char *buf, uint32_t cap, uint32_t *got)
{ return persist_load_text("AIOS.HIS", buf, cap, got); }

void persist_status(void)
{
    console_puts("persist: media="); console_puts(media_name(g_media));
    console_puts("  boot_part_matched="); console_put_u64((uint64_t)g_matched);
    console_puts("  boot_count="); console_put_u64(g_boot_count);
    if (g_vol >= 0) {
        console_puts("  volume="); console_puts(g_prefix);
        console_puts("  files=AIOS.CFG,AIOS.LOG,AIOS.STA,AIOS.HIS");
    } else {
        console_puts("  MEMORY-ONLY (no writable partition)");
    }
    console_puts("\n");
}
