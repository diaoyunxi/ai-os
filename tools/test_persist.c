/* AI OS 持久化集成测试（make test-persist）
 * 直接编译真实内核 persist.c / fs 驱动 / settings.c，把标准工具生成的镜像
 * mmap 成回环块设备，用 fork 隔离三种启动场景：
 *   A 固定盘/img 启动：状态写引导程序所在分区（GPT 分区1 FAT32）
 *   B ISO/CD 只读启动：跳过只读引导分区，写同一设备的其它可写分区
 *   C 只读 NTFS 单卷：无可用分区，降级内存态
 * 父进程再直接读镜像文件字节，确认内容确实落盘而非只在缓存里。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <ai/boot_info.h>
#include <ai/fs.h>
#include <ai/persist.h>
#include <ai/net.h>
#include "console.h"
#include "settings.h"

void *pmm_alloc(uint64_t pages) { return calloc(pages, 4096); }
void pmm_free(void *p, uint64_t pages) { (void)pages; free(p); }
static int *g_stats;   /* [0]=checks [1]=failures，mmap 共享给 fork 子进程 */
#define CHECK(c, msg) do { ++g_stats[0]; if (!(c)) { printf("FAIL: %s\n", msg); ++g_stats[1]; } \
                           else printf("ok  : %s\n", msg); } while (0)

/* ---------------- 内核桩 ---------------- */
static console_sink_t g_sink;
static char stdout_log[65536];
static uint32_t stdout_len;
static uint64_t g_ticks;

static void slog(const char *s)
{
    uint32_t n = (uint32_t)strlen(s);
    if (stdout_len + n + 1 < sizeof(stdout_log)) {
        memcpy(stdout_log + stdout_len, s, n);
        stdout_len += n;
        stdout_log[stdout_len] = 0;
    }
}
void console_set_sink(console_sink_t fn) { g_sink = fn; }
void console_puts(const char *s)
{ if (g_sink) g_sink(s, (uint32_t)strlen(s)); slog(s); fputs(s, stdout); }
void console_putc(char c) { char s[2] = {c, 0}; console_puts(s); }
void console_put_hex(uint64_t v) { char b[24]; snprintf(b, sizeof(b), "0x%llx", (unsigned long long)v); console_puts(b); }
void console_put_u64(uint64_t v) { char b[24]; snprintf(b, sizeof(b), "%llu", (unsigned long long)v); console_puts(b); }
void console_serial_write(const char *s, uint64_t n) { (void)s; (void)n; }
uint64_t irq_ticks(void) { g_ticks += 60; return g_ticks; }
int blkdev_hw_init(void) { return 0; }

const char *ip_ntoa(ipaddr_t ip, char b[16])
{
    snprintf(b, 16, "%u.%u.%u.%u", (unsigned)(ip & 255), (unsigned)((ip >> 8) & 255),
             (unsigned)((ip >> 16) & 255), (unsigned)((ip >> 24) & 255));
    return b;
}
int net_reconfigure(const struct ai_net_config *cfg) { (void)cfg; return 0; }
uint32_t fb_scale(void) { return 1; }
int fb_set_scale(uint32_t s) { (void)s; return 0; }
void cli_set_ime(int on) { (void)on; }
void fb_puts(const char *s) { (void)s; }
int fb_ready(void) { return 0; }

extern int blkdev_add_ramdisk(const char *, void *, uint64_t, uint32_t);

/* ---------------- 工具 ---------------- */
static int copy_file(const char *src, const char *dst)
{
    FILE *a = fopen(src, "rb"), *b = fopen(dst, "wb");
    if (!a || !b) { printf("FAIL: copy %s -> %s\n", src, dst); exit(1); }
    static char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), a)) > 0) fwrite(buf, 1, n, b);
    fclose(a); fclose(b);
    return 0;
}

static void *map_image(const char *path, uint64_t *size)
{
    int fd = open(path, O_RDWR);
    if (fd < 0) { printf("FAIL: open %s\n", path); exit(1); }
    struct stat st;
    if (fstat(fd, &st)) exit(1);
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { printf("FAIL: mmap %s\n", path); exit(1); }
    *size = (uint64_t)st.st_size;
    return p;
}

/* 在文件字节流中查找字符串（二进制安全） */
static int file_contains(const char *path, const char *needle)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint32_t nl = (uint32_t)strlen(needle);
    static char buf[65536 + 512];
    size_t n, carry = 0;
    int found = 0;
    while ((n = fread(buf + carry, 1, 65536, f)) > 0) {
        size_t total = n + carry;
        buf[total] = 0;
        for (size_t i = 0; i + nl <= total; ++i) {
            if (!memcmp(buf + i, needle, nl)) { found = 1; break; }
        }
        if (found) break;
        carry = nl - 1;
        if (carry > total) carry = total;
        memmove(buf, buf + total - carry, carry);
    }
    fclose(f);
    return found;
}

static struct ai_boot_info make_bi(int kind, int readonly, uint64_t part_start)
{
    struct ai_boot_info bi;
    memset(&bi, 0, sizeof(bi));
    bi.magic = AI_BOOT_MAGIC;
    bi.version = 2;
    bi.persist_magic = AI_BOOT_PERSIST_MAGIC;
    bi.boot_media_kind = (uint8_t)kind;
    bi.boot_readonly = (uint8_t)readonly;
    bi.boot_removable = kind == AI_BOOT_MEDIA_ISO ? 1 : 0;
    bi.boot_block_shift = 9;
    bi.boot_part_start = part_start;
    bi.boot_part_size = 98304;
    bi.boot_has_dp = 1;
    bi.boot_sig_type = AI_BOOT_SIG_GPT;
    return bi;
}

static int fs_file_exists(int vol, const char *name, char *buf, uint32_t cap)
{
    char path[64];
    snprintf(path, sizeof(path), "%d:/%s", vol, name);
    uint32_t sz = 0; int isdir = 0;
    if (fs_stat(path, &sz, &isdir)) return 0;
    if (buf) {
        uint32_t got = 0;
        if (fs_read_file(path, buf, cap - 1, &got)) return 0;
        buf[got] = 0;
    }
    return 1;
}

/* ---------------- 场景 A：固定盘 / img 启动 ---------------- */
static int scenario_a(const char *img)
{
    uint64_t sz;
    void *p = map_image(img, &sz);
    blkdev_add_ramdisk("boot_disk", p, sz, 512);
    fs_init();
    settings_init();

    /* 引导分区预置设置文件（GPT 分区1 -> vol 0 FAT32） */
    const char *cfg = "# AIOS.CFG created by test\nip=192.168.1.77\nfontsize=2\n";
    if (fs_write_file("0:/AIOS.CFG", cfg, (uint32_t)strlen(cfg), 1)) {
        printf("FAIL: preset AIOS.CFG\n"); return 1;
    }
    struct ai_boot_info bi = make_bi(AI_BOOT_MEDIA_FIXED, 0, 2048);
    persist_early_init();
    console_puts("BOOT LOG MARKER for fixed disk\n");
    persist_init(&bi);

    CHECK(persist_ready() == 1, "A: persistence volume found");
    CHECK(persist_volume() == 0, "A: boot partition (vol 0) selected");
    CHECK(persist_boot_part_matched() == 1, "A: boot partition LBA matched");
    CHECK(persist_media_kind() == AI_BOOT_MEDIA_FIXED, "A: media reported as fixed/img");
    CHECK(persist_boot_count() == 1, "A: boot_count starts at 1");
    CHECK(settings_get()->ip == AI_IP(192,168,1,77), "A: AIOS.CFG settings loaded");
    CHECK(settings_get()->fontsize == 2, "A: fontsize restored from CFG");

    char buf[16384];
    CHECK(fs_file_exists(0, "AIOS.LOG", buf, sizeof(buf)) &&
          strstr(buf, "BOOT LOG MARKER") != NULL, "A: boot logs flushed to AIOS.LOG");
    CHECK(fs_file_exists(0, "AIOS.STA", buf, sizeof(buf)) &&
          strstr(buf, "boot_count=1") != NULL &&
          strstr(buf, "boot_media=fixed/img") != NULL, "A: AIOS.STA records media and count");
    CHECK(fs_file_exists(0, "AIOS.CFG", buf, sizeof(buf)) &&
          strstr(buf, "ip=192.168.1.77") != NULL, "A: AIOS.CFG kept");
    CHECK(!persist_save_history("echo one\necho two\n") &&
          fs_file_exists(0, "AIOS.HIS", buf, sizeof(buf)) &&
          strstr(buf, "echo two") != NULL, "A: shell history saved to AIOS.HIS");

    /* 设置变更 + 运行期日志 + 刷新 */
    CHECK(settings_set("fontsize", "3") == 0, "A: settings change applied");
    persist_save_settings_now();
    CHECK(fs_file_exists(0, "AIOS.CFG", buf, sizeof(buf)) &&
          strstr(buf, "fontsize=3") != NULL, "A: changed settings written back");
    console_puts("LATE LOG MARKER\n");
    CHECK(persist_flush() == 1, "A: persist_flush writes pending logs");
    CHECK(fs_file_exists(0, "AIOS.LOG", buf, sizeof(buf)) &&
          strstr(buf, "LATE LOG MARKER") != NULL, "A: runtime logs appended");
    persist_poll();
    CHECK(fs_file_exists(0, "AIOS.STA", buf, sizeof(buf)), "A: status still readable after poll");

    /* 第二次启动：boot_count 递增且历史可回读 */
    persist_init(&bi);
    CHECK(persist_boot_count() == 2, "A: boot_count increments across boots");
    char his[4096];
    CHECK(persist_load_history(his, sizeof(his), (uint32_t *)0) == 0 &&
          strstr(his, "echo one") != NULL, "A: history reloaded on next boot");
    return g_stats[1] ? 1 : 0;
}

/* ---------------- 场景 B：ISO/CD 只读启动 ---------------- */
static int scenario_b(const char *img)
{
    uint64_t sz;
    void *p = map_image(img, &sz);
    blkdev_add_ramdisk("iso_disk", p, sz, 512);
    fs_init();
    settings_init();
    struct ai_boot_info bi = make_bi(AI_BOOT_MEDIA_ISO, 1, 2048);
    persist_early_init();
    console_puts("BOOT LOG MARKER for ISO boot\n");
    persist_init(&bi);

    CHECK(persist_ready() == 1, "B: writable partition found on ISO device");
    CHECK(persist_boot_part_matched() == 1, "B: ISO boot partition identified");
    CHECK(persist_media_kind() == AI_BOOT_MEDIA_ISO, "B: media reported as ISO/CD");
    CHECK(persist_volume() != 0, "B: not writing into read-only El Torito partition");
    CHECK(strstr(stdout_log, "ISO/CD") != NULL, "B: boot media printed in log");
    struct ai_vol_info vi;
    struct ai_part_info pi;
    fs_vol_info(persist_volume(), &vi);
    fs_part_info(vi.part, &pi);
    CHECK(pi.start != 2048, "B: state stored on another partition of same device");
    CHECK(pi.disk == 0, "B: state stays on the boot device");
    char buf[16384];
    CHECK(fs_file_exists(persist_volume(), "AIOS.LOG", buf, sizeof(buf)) &&
          strstr(buf, "BOOT LOG MARKER for ISO") != NULL, "B: logs on writable partition");
    CHECK(fs_file_exists(persist_volume(), "AIOS.STA", buf, sizeof(buf)) &&
          strstr(buf, "boot_media=ISO/CD") != NULL, "B: STA records ISO media");
    CHECK(fs_file_exists(persist_volume(), "AIOS.CFG", buf, sizeof(buf)) &&
          fs_file_exists(persist_volume(), "AIOS.HIS", buf, sizeof(buf)) == 0,
          "B: CFG created, HIS not yet written");
    return g_stats[1] ? 1 : 0;
}

/* ---------------- 场景 C：只读 NTFS 单卷，降级内存态 ---------------- */
static int scenario_c(const char *img)
{
    uint64_t sz;
    void *p = map_image(img, &sz);
    blkdev_add_ramdisk("ro_ntfs", p, sz, 512);
    fs_init();
    settings_init();
    struct ai_boot_info bi = make_bi(AI_BOOT_MEDIA_ISO, 1, 0);
    persist_early_init();
    console_puts("MEMORY ONLY MARKER\n");
    CHECK(persist_init(&bi) == -1, "C: persist_init reports memory-only fallback");
    CHECK(persist_ready() == 0 && persist_volume() == -1, "C: no persistence volume");
    CHECK(strstr(stdout_log, "MEMORY-ONLY") == NULL, "C: status not yet printed");
    persist_status();
    CHECK(strstr(stdout_log, "MEMORY-ONLY") != NULL, "C: honestly reports memory-only mode");
    CHECK(persist_flush() == 0, "C: flush is a no-op without a volume");
    persist_poll();
    return g_stats[1] ? 1 : 0;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "build/fsimg";
    g_stats = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (g_stats == MAP_FAILED) return 1;
    char src[512];
    struct { const char *tag, *src_name, *out; int (*fn)(const char *); } scenes[] = {
        {"fixed/img", "disk_gpt.img", "/tmp/aios_persist_A.img", scenario_a},
        {"ISO/CD",    "disk_gpt.img", "/tmp/aios_persist_B.img", scenario_b},
        {"read-only NTFS", "ntfs.img", "/tmp/aios_persist_C.img", scenario_c},
    };
    for (unsigned i = 0; i < sizeof(scenes)/sizeof(scenes[0]); ++i) {
        snprintf(src, sizeof(src), "%s/%s", dir, scenes[i].src_name);
        copy_file(src, scenes[i].out);
        printf("\n---- scenario %s (%s) ----\n", scenes[i].tag, scenes[i].src_name);
        fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) {
            int rc = scenes[i].fn(scenes[i].out);
            printf("scenario %s: %s\n", scenes[i].tag, rc ? "FAILED" : "OK");
            fflush(stdout);
            _exit(rc ? 1 : 0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
              i == 0 ? "scenario A passed" : (i == 1 ? "scenario B passed" : "scenario C passed"));
    }

    /* 外部验证：直接读镜像字节，确认状态真的写进启动设备分区 */
    printf("\n---- on-disk verification ----\n");
    CHECK(file_contains("/tmp/aios_persist_A.img", "AIOS_STATE_V1"),
          "A: state header persisted in image bytes");
    CHECK(file_contains("/tmp/aios_persist_A.img", "BOOT LOG MARKER"),
          "A: boot log persisted in image bytes");
    CHECK(file_contains("/tmp/aios_persist_A.img", "LATE LOG MARKER"),
          "A: runtime log persisted in image bytes");
    CHECK(file_contains("/tmp/aios_persist_A.img", "fontsize=3"),
          "A: changed settings persisted in image bytes");
    CHECK(file_contains("/tmp/aios_persist_A.img", "echo two"),
          "A: shell history persisted in image bytes");
    CHECK(file_contains("/tmp/aios_persist_B.img", "AIOS_STATE_V1"),
          "B: ISO-boot state persisted on same device");
    CHECK(file_contains("/tmp/aios_persist_B.img", "BOOT LOG MARKER for ISO"),
          "B: ISO-boot log persisted");
    CHECK(!file_contains("/tmp/aios_persist_C.img", "AIOS_STATE_V1"),
          "C: read-only media left untouched");

    printf("\n%s (%d checks, %d failure(s))\n",
           g_stats[1] ? "TESTS FAILED" : "ALL TESTS PASSED", g_stats[0], g_stats[1]);
    return g_stats[1] ? 1 : 0;
}
