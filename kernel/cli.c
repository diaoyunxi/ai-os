/* ==========================================================================
 * AI OS 内核 CLI（图形控制台 + 串口双通道）
 *   - 中英文输入：串口可直接收 UTF-8；键盘走内置拼音输入法（Ctrl+Space 切换）
 *   - 文字大小：`fontsize <1-4>`，最近邻缩放点阵字形
 *   - 系统设置：`set <key> <value>` / `settings`，含联网参数
 *   - WiFi：`wifi scan|connect|status|disconnect|selftest`
 * ========================================================================== */
#include <stdint.h>
#include <ai/net.h>
#include <ai/wifi.h>
#include <ai/fs.h>
#include "cli.h"
#include "fb.h"
#include "kbd.h"
#include "uart_rx.h"
#include "pinyin.h"
#include "settings.h"
#include "console.h"
#include "shell.h"
#include "proc.h"
#include "net/netdev.h"

#define LINE_MAX 200
#define ARGC_MAX 8

static char     py[PINYIN_MAX + 1];
static uint32_t py_len;
static const char *cands[PINYIN_CAND];
static int      ncand;
static int      ime;
static const struct ai_boot_info *g_bi;

static int eq(const char *a, const char *b)
{ while (*a && *b) { if (*a != *b) return 0; ++a; ++b; } return *a == *b; }

static void put_u(uint64_t v)
{
    char b[24];
    int n = 0;
    if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) { char t[2] = {b[--n], 0}; cli_print(t); }
}

void cli_print(const char *s) { shell_out(s); }

void cli_set_ime(int on) { ime = on ? 1 : 0; }
int  cli_ime(void) { return ime; }

static void show_candidates(void)
{
    if (!ncand) return;
    cli_print("  候选: ");
    for (int i = 0; i < ncand; ++i) {
        char num[3] = {(char)('1' + i), ':', 0};
        cli_print(num);
        char ch[4] = {cands[i][0], cands[i][1], cands[i][2], 0};
        cli_print(ch);
        cli_print(" ");
    }
    cli_print("\n");
}

/* ---------------- 命令实现 ---------------- */
static void cmd_help(void)
{
    cli_print(
        "AI OS CLI 命令:\n"
        "  help / clear / echo <文字>    帮助 / 清屏 / 回显（可用中文）\n"
        "  fontsize <1-4>               调节文字大小\n"
        "  ime                          切换中英文输入（键盘 Ctrl+Space）\n"
        "  info                         系统信息与运行统计\n"
        "  settings / set <键> <值>     查看/修改系统设置\n"
        "    键: ip netmask gateway dns dhcp fontsize ime wifi_ssid wifi_psk wifi_autoconnect\n"
        "  net / arp / dns [名字]       网络栈状态 / ARP 缓存 / 域名解析\n"
        "  ping <IP>                   ICMP Echo\n"
        "  ifconfig <IP> <掩码> <网关>  快速设置静态地址\n"
        "  dhcp on|off                  开关 DHCP\n"
        "  wifi scan                    扫描无线网络\n"
        "  wifi connect <SSID> [密码]   连接（WPA2-PSK / 开放）\n"
        "  wifi status / disconnect     链路状态 / 断开\n"
        "  wifi selftest                完整握手 + CCMP 自检\n"
        "  disks / parts / vols         磁盘 / 分区 / 已挂载卷\n"
        "  ls <卷>:/目录                 列目录（如 ls 0:/）\n"
        "  cat <卷>:/文件                 读文件内容\n"
        "  write <卷>:/文件 <文字>       写入/新建文件\n"
        "  rm <卷>:/文件  /  fsstat      删除 / 查看文件信息\n"
        "  fstest                       文件系统自检\n"
        "  persist                      持久化状态与启动介质\n"
        "  ps / mem                     进程列表 / 页表与内存状态\n"
        "  exec <卷>:/程序.elf          加载用户态 ELF 为独立 ring3 进程\n"
        "  kill <pid>                   终止进程\n"
        "  isolation                    隔离自检（越界进程被 #PF 单独杀死）\n"
        "aish (仿 zsh): 历史 ↑↓ / !! / !n / ^旧^新, Tab 补全, 变量 $?,\n"
        "  别名 alias, 管道 |, 重定向 > >>, && || ;, 通配符, cd/pwd, source\n");
}

static void cmd_info(const struct ai_boot_info *bi)
{
    extern uint64_t irq_ticks(void);
    char b[16];
    cli_print("AI OS v0.1  x86_64  内核命令行界面\n");
    cli_print("  文字大小 : "); put_u(fb_scale()); cli_print("x  (");
    put_u(fb_cols()); cli_print(" 列 x "); put_u(fb_rows()); cli_print(" 行)\n");
    cli_print("  输入模式 : "); cli_print(ime ? "中文拼音" : "英文/UTF-8"); cli_print("\n");
    cli_print("  本机地址 : "); cli_print(ip_ntoa(net_config()->ip, b)); cli_print("\n");
    cli_print("  WiFi     : "); cli_print(wifi_link_up() ? "已连接" : "未连接"); cli_print("\n");
    if (bi) {
        cli_print("  内核区间 : ");
        char hexbuf[20];
        uint64_t x = bi->kernel_phys_start;
        hexbuf[0]='0'; hexbuf[1]='x';
        for (int i = 0; i < 16; ++i) {
            uint8_t d = (uint8_t)((x >> (60 - 4*i)) & 0xf);
            hexbuf[2+i] = (char)(d < 10 ? '0'+d : 'A'+d-10);
        }
        hexbuf[18]=0;
        cli_print(hexbuf);
        cli_print("\n");
    }
    cli_print("  运行时钟 : "); put_u(irq_ticks()); cli_print(" ticks\n");
}

static void cmd_settings(void)
{
    char b[16];
    struct ai_settings *s = settings_get();
    cli_print("系统设置:\n  ip="); cli_print(ip_ntoa(s->ip, b));
    cli_print("  netmask="); cli_print(ip_ntoa(s->netmask, b));
    cli_print("\n  gateway="); cli_print(ip_ntoa(s->gateway, b));
    cli_print("  dns="); cli_print(ip_ntoa(s->dns, b));
    cli_print("\n  dhcp="); cli_print(s->dhcp ? "on" : "off");
    cli_print("  fontsize=");
    char n[2] = {(char)('0' + s->fontsize), 0}; cli_print(n);
    cli_print("  ime="); cli_print(s->ime ? "中文" : "English");
    cli_print("\n  wifi_ssid="); cli_print(s->wifi_ssid[0] ? s->wifi_ssid : "(none)");
    cli_print("  wifi_autoconnect="); cli_print(s->wifi_autoconnect ? "on" : "off");
    cli_print("\n");
}

static void cmd_net(void)
{
    cli_print("网络栈: eth / arp / ipv4 / icmp / udp / tcp / dns / dhcp\n");
    char b[16];
    cli_print("  地址 : "); cli_print(ip_ntoa(net_config()->ip, b));
    cli_print("  网关 : "); cli_print(ip_ntoa(net_config()->gateway, b));
    cli_print("\n  网卡 : ");
    cli_print(g_netdev ? g_netdev->name : "none");
    cli_print("\n  WiFi : "); cli_print(wifi_link_up() ? "UP (CCMP)" : "down");
    cli_print("\n");
    extern void arp_print_cache(void);
    arp_print_cache();
}

/* 用户输入 IP 解析（写进 settings） */
static int set_ip_key(const char *key, const char *val)
{
    return settings_set(key, val);
}

static void cmd_wifi(const char **argv, int argc)
{
    if (argc < 2 || eq(argv[1], "status")) { wifi_print_status(); return; }
    if (eq(argv[1], "scan")) {
        wifi_scan();
        for (int i = 0; i < 6; ++i) wifi_poll();
        wifi_print_networks();
        return;
    }
    if (eq(argv[1], "connect")) {
        if (argc < 3) { cli_print("用法: wifi connect <SSID> [密码]\n"); return; }
        const char *psk = argc >= 4 ? argv[3] : "";
        int r = wifi_connect(argv[2], psk);
        if (r) { cli_print("wifi: 连接失败\n"); return; }
        for (int i = 0; i < 10; ++i) wifi_poll();
        wifi_print_status();
        if (wifi_link_up()) {
            struct ai_settings *s = settings_get();
            uint32_t i = 0;
            for (; i + 1 < sizeof(s->wifi_ssid) && argv[2][i]; ++i)
                s->wifi_ssid[i] = argv[2][i];
            s->wifi_ssid[i] = 0;
            i = 0;
            for (; i + 1 < sizeof(s->wifi_psk) && psk[i]; ++i)
                s->wifi_psk[i] = psk[i];
            s->wifi_psk[i] = 0;
            cli_print("wifi: 已联网\n");
        }
        return;
    }
    if (eq(argv[1], "disconnect")) { wifi_disconnect(); return; }
    if (eq(argv[1], "selftest")) { wifi_selftest(); return; }
    cli_print("用法: wifi scan|connect <SSID> [密码]|status|disconnect|selftest\n");
}

/* ---------------- 磁盘与文件系统命令 ---------------- */
static void cmd_disks(void)
{
    cli_print("块设备:\n");
    for (int i = 0; i < fs_disk_count(); ++i) {
        struct ai_disk_info d;
        if (fs_disk_info(i, &d)) continue;
        cli_print("  "); cli_print(d.name);
        cli_print("  "); put_u(d.sectors); cli_print(" x ");
        put_u(d.sector_size); cli_print(" B = ");
        put_u(d.sectors * d.sector_size >> 20); cli_print(" MiB\n");
    }
}
static void cmd_parts(void)
{
    cli_print("分区:\n");
    for (int i = 0; i < fs_part_count(); ++i) {
        struct ai_part_info p;
        if (fs_part_info(i, &p)) continue;
        cli_print("  p"); put_u((uint64_t)(i + 1));
        cli_print(p.scheme == AI_PART_GPT ? "  GPT" :
                  (p.scheme == AI_PART_MBR ? "  MBR" : "  整盘"));
        cli_print("  type=0x"); put_u(p.mbr_type);
        cli_print("  lba="); put_u(p.start);
        cli_print("  sectors="); put_u(p.sectors);
        if (p.label[0]) { cli_print("  ["); cli_print(p.label); cli_print("]"); }
        cli_print("\n");
    }
}
static void cmd_vols(void)
{
    cli_print("已挂载卷:\n");
    for (int i = 0; i < fs_vol_count(); ++i) {
        struct ai_vol_info v;
        if (fs_vol_info(i, &v)) continue;
        cli_print("  vol "); put_u((uint64_t)i);
        cli_print(": "); cli_print(fs_type_name(v.fstype));
        cli_print("  "); put_u(v.total_bytes >> 20); cli_print(" MiB");
        if (v.label[0]) { cli_print("  label="); cli_print(v.label); }
        cli_print("\n");
    }
}
struct ls_ctx { int n; };
static int ls_cb(const char *name, uint32_t size, int is_dir, void *ctx)
{
    struct ls_ctx *c = ctx;
    cli_print("  "); cli_print(name);
    if (is_dir) cli_print("/");
    else { cli_print("  "); put_u(size); cli_print(" B"); }
    cli_print("\n");
    ++c->n;
    return 0;
}
static void cmd_cat(const char *path)
{
    static uint8_t buf[1024];
    uint32_t got = 0;
    if (fs_read_file(path, buf, sizeof(buf) - 1, &got)) {
        cli_print("cat: 读取失败（路径示例: cat 0:/HELLO.TXT）\n"); return;
    }
    buf[got] = 0;
    cli_print((const char *)buf);
    cli_print("\n");
}

int cli_execute(const char *argv[], int argc)
{
    if (!argc) return 0;

    if (eq(argv[0], "help"))           cmd_help();
    else if (eq(argv[0], "clear"))     { if (fb_ready()) fb_clear(); }
    else if (eq(argv[0], "echo"))      { for (int i = 1; i < argc; ++i) { cli_print(argv[i]); cli_print(" "); } cli_print("\n"); }
    else if (eq(argv[0], "fontsize"))  {
        if (argc < 2 || settings_set("fontsize", argv[1])) cli_print("用法: fontsize <1-4>\n");
        else cli_print("文字大小已调整\n");
    }
    else if (eq(argv[0], "ime"))       {
        ime ^= 1; settings_get()->ime = ime;
        cli_print(ime ? "中文输入模式（拼音 + 空格选字 + 数字）\n" : "英文输入模式\n");
    }
    else if (eq(argv[0], "info"))      cmd_info(g_bi);
    else if (eq(argv[0], "settings"))  cmd_settings();
    else if (eq(argv[0], "set"))       {
        if (argc < 3 || settings_set(argv[1], argv[2]))
            cli_print("用法: set <键> <值>（见 help）\n");
        else cli_print("设置已生效\n");
    }
    else if (eq(argv[0], "net"))       cmd_net();
    else if (eq(argv[0], "arp"))       { extern void arp_print_cache(void); arp_print_cache(); }
    else if (eq(argv[0], "dns"))       {
        extern int dns_resolve_async(const char *, ipaddr_t);
        extern ipaddr_t dns_result(const char *);
        if (argc < 2) { extern void dns_print_cache(void); dns_print_cache(); }
        else {
            dns_resolve_async(argv[1], net_config()->dns);
            char b[16]; ipaddr_t r = dns_result(argv[1]);
            cli_print(r ? ip_ntoa(r, b) : "dns: 查询已发出");
            cli_print("\n");
        }
    }
    else if (eq(argv[0], "ping"))      {
        extern int icmp_ping(ipaddr_t, uint16_t, uint16_t);
        if (argc < 2) { cli_print("用法: ping <IP>\n"); return 1; }
        ipaddr_t dst = 0;
        /* 复用 settings 的解析器：借 set ip 临时解析会影响配置，故手写 */
        unsigned v[4] = {0,0,0,0}; int idx = 0, dg = 0;
        for (const char *q = argv[1]; ; ++q) {
            if (*q >= '0' && *q <= '9') { v[idx] = v[idx]*10 + (unsigned)(*q-'0'); ++dg; }
            else if (*q == '.' || *q == 0) {
                if (!dg) break;
                dg = 0;
                if (*q == 0) { if (idx == 3) dst = AI_IP(v[0],v[1],v[2],v[3]); break; }
                if (++idx > 3) break;
            } else break;
        }
        if (!dst) { cli_print("ping: 地址无效\n"); return 1; }
        icmp_ping(dst, 0x434c, 1);
        cli_print("ping: 已发送\n");
    }
    else if (eq(argv[0], "ifconfig"))  {
        if (argc < 4) { cli_print("用法: ifconfig <IP> <掩码> <网关>\n"); return 1; }
        if (set_ip_key("ip", argv[1]) || set_ip_key("netmask", argv[2]) ||
            set_ip_key("gateway", argv[3])) cli_print("ifconfig: 参数错误\n");
        else cli_print("静态地址已生效\n");
    }
    else if (eq(argv[0], "dhcp"))      {
        if (argc < 2 || settings_set("dhcp", argv[1])) cli_print("用法: dhcp on|off\n");
        else cli_print("DHCP 设置已生效\n");
    }
    else if (eq(argv[0], "wifi"))      cmd_wifi(argv, argc);
    else if (eq(argv[0], "disks"))    cmd_disks();
    else if (eq(argv[0], "parts"))    cmd_parts();
    else if (eq(argv[0], "vols"))     cmd_vols();
    else if (eq(argv[0], "ls"))       {
        if (argc < 2) { cli_print("用法: ls <卷>:/目录\n"); return 1; }
        struct ls_ctx c = {0};
        fs_list(argv[1], ls_cb, &c);
        put_u((uint64_t)c.n); cli_print(" 项\n");
    }
    else if (eq(argv[0], "cat"))      {
        const char *pin = shell_pipe_input();
        if (argc < 2) {
            if (pin) { cli_print(pin); return 0; }
            cli_print("用法: cat <卷>:/文件\n"); return 1;
        }
        cmd_cat(argv[1]);
    }
    else if (eq(argv[0], "write"))    {
        if (argc < 3) { cli_print("用法: write <卷>:/文件 <文字>\n"); return 1; }
        char text[LINE_MAX];
        uint32_t n = 0;
        for (int i = 2; i < argc && n + 1 < sizeof(text); ++i) {
            uint32_t k = 0;
            while (argv[i][k] && n + 1 < sizeof(text)) text[n++] = argv[i][k++];
            if (i + 1 < argc && n + 1 < sizeof(text)) text[n++] = ' ';
        }
        text[n] = 0;
        if (fs_write_file(argv[1], text, n, 1)) cli_print("write: 失败（该 FS 可能不支持新建）\n");
        else cli_print("write: 完成\n");
    }
    else if (eq(argv[0], "rm"))       {
        if (argc < 2 || fs_delete_file(argv[1])) cli_print("rm: 失败\n");
        else cli_print("rm: 已删除\n");
    }
    else if (eq(argv[0], "fsstat"))   {
        if (argc < 2) { cli_print("用法: fsstat <卷>:/文件\n"); return 1; }
        uint32_t sz = 0; int isdir = 0;
        if (fs_stat(argv[1], &sz, &isdir)) cli_print("fsstat: 不存在\n");
        else { put_u(sz); cli_print(" B  "); cli_print(isdir ? "目录" : "文件"); cli_print("\n"); }
    }
    else if (eq(argv[0], "fstest"))   { fs_selftest(); cli_print("fstest: 完成\n"); }
    else if (eq(argv[0], "persist"))  {
        extern void persist_status(void);
        persist_status();
        if (argc > 1 && eq(argv[1], "flush")) {
            extern int persist_flush(void);
            cli_print(persist_flush() ? "persist: 日志已落盘\n" : "persist: 无待写日志\n");
        }
    }
    else if (eq(argv[0], "ps"))       proc_list();
    else if (eq(argv[0], "mem"))      proc_mem_info();
    else if (eq(argv[0], "kill"))     {
        if (argc < 2) { cli_print("用法: kill <pid>\n"); return 1; }
        int pid = 0;
        for (const char *q = argv[1]; *q >= '0' && *q <= '9'; ++q)
            pid = pid * 10 + (*q - '0');
        if (proc_kill(pid)) cli_print("kill: 未找到该进程\n");
        else cli_print("kill: 已终止\n");
    }
    else if (eq(argv[0], "exec"))     {
        if (argc < 2) { cli_print("用法: exec <卷>:/程序.elf\n"); return 1; }
        static uint8_t elf[262144];
        uint32_t got = 0;
        if (fs_read_file(argv[1], elf, sizeof(elf), &got)) {
            cli_print("exec: 读取失败（路径示例: exec 0:/HELLO.ELF）\n"); return 1;
        }
        int pid = proc_spawn_elf(argv[1], elf, got);
        if (pid < 0) cli_print("exec: 加载失败（非法 ELF / 地址越界 / 内存不足）\n");
        else { cli_print("exec: 进程已创建，等待时钟调度\n"); }
    }
    else if (eq(argv[0], "isolation")) {
        cli_print(proc_isolation_selftest() ? "isolation: 创建失败\n"
                                            : "isolation: 自检已启动\n");
    }
    else if (eq(argv[0], "selftest"))  wifi_selftest();
    else {
        cli_print("aish: unknown command: "); cli_print(argv[0]);
        cli_print(" (help)\n");
        return 127;
    }
    return 0;
}

void cli_feed(uint8_t c)
{
    if (c == 0) {                        /* Ctrl+Space：切换中英文 */
        ime ^= 1;
        settings_get()->ime = ime;
        py_len = 0; py[0] = 0; ncand = 0;
        console_puts(ime ? "\n[中文输入]\n" : "\n[英文输入]\n");
        return;
    }
    if (ime && ncand && c >= '1' && c <= '9') {
        int i = c - '1';
        if (i < ncand) shell_insert(cands[i]);
        py_len = 0; py[0] = 0; ncand = 0;
        return;
    }
    if (ime && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
        if (py_len < PINYIN_MAX) {
            py[py_len++] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
            py[py_len] = 0;
            console_putc(c);
            ncand = 0;
        }
        return;
    }
    if (ime && py_len && (c == ' ' || c == '\t')) {
        ncand = pinyin_lookup(py, cands);
        if (!ncand) console_puts("\n拼音无候选，按退格修改\n");
        else { console_puts("\n"); show_candidates(); }
        return;
    }
    if (c == '\b' || c == 0x7f) {
        if (ime && py_len) { py[--py_len] = 0; ncand = 0; console_puts("\b \b"); }
        else shell_feed(c);
        return;
    }
    shell_feed(c);
}

void cli_poll(void)
{
    for (int i = 0; i < 32; ++i) {
        int c = kbd_getc();
        if (c < 0) c = uart_rx_getc();
        if (c < 0) break;
        cli_feed((uint8_t)c);
    }
}

void cli_init(const struct ai_boot_info *bi)
{
    g_bi = bi;
    py_len = 0;
    py[0] = 0;
    ncand = 0;
    settings_apply();
    kbd_init();
    uart_rx_init();
    cli_print("\n");
    cli_print("  AI OS v0.1  内核命令行界面\n");
    cli_print("  中文输入: Ctrl+Space 或 ime  |  文字大小: fontsize <1-4>\n");
    cli_print("  联网设置: settings / set / wifi scan / wifi connect\n");
    cli_print("  磁盘文件: disks / parts / vols / ls / cat / write\n");
    cli_print("  Shell: aish (仿 zsh), 历史/补全/管道/重定向/变量/别名\n");
    cli_print("  输入 help 查看全部命令\n\n");
    if (settings_get()->wifi_autoconnect && settings_get()->wifi_ssid[0]) {
        wifi_connect(settings_get()->wifi_ssid, settings_get()->wifi_psk);
        for (int i = 0; i < 10; ++i) wifi_poll();
    }
    /* 每次启动自动做一次真实 ring3 隔离自检（串口可验证） */
    cli_print("proc: boot isolation selftest starting\n");
    __asm__ volatile("cli" ::: "memory");
    proc_isolation_selftest();
    __asm__ volatile("sti" ::: "memory");
    shell_init();
}
