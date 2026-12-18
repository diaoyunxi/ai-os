#ifndef AI_KERNEL_SETTINGS_H
#define AI_KERNEL_SETTINGS_H
#include <stdint.h>
#include <ai/net.h>

/* CLI 可修改的全局设置；启动时从持久化卷 AIOS.CFG 回读，变更后写回 */
struct ai_settings {
    ipaddr_t ip, netmask, gateway, dns;
    int      dhcp;              /* 1 = 启动时 DHCP 覆盖静态地址 */
    uint32_t fontsize;         /* 1..4 */
    int      ime;              /* 1 = 中文拼音输入模式 */
    char     wifi_ssid[33];
    char     wifi_psk[64];
    int      wifi_autoconnect;
};

void settings_init(void);
struct ai_settings *settings_get(void);
/* set <key> <value>：返回 0 成功；改网络项后自动下发到协议栈 */
int  settings_set(const char *key, const char *value);
void settings_print(void);
int  settings_apply(void);     /* 把设置同步到 fb / net / CLI 状态 */
/* 持久化：key=value 文本 <-> 内存设置（settings_load_text 逐项下发） */
int  settings_serialize(char *buf, uint32_t cap);
int  settings_load_text(const char *text);

#endif
