#ifndef AI_PERSIST_H
#define AI_PERSIST_H

/* ==========================================================================
 * AI OS 持久化：把所有运行时日志 / 设置 / 状态 / shell 历史写到
 * 「启动本系统的那个设备」的对应分区。
 *   - 硬盘 / img 镜像启动：写引导程序所在分区（UEFI 从 HardDrive DevicePath
 *     拿到 PartitionStart，内核匹配到扫描出的分区）
 *   - ISO(El Torito) / 只读介质启动：引导 FAT 镜像只读，自动找同一设备上的
 *     可写分区；找不到才降级为内存态并如实打印
 * 文件均为 8.3 名，放在卷根目录：AIOS.CFG / AIOS.LOG / AIOS.STA / AIOS.HIS
 * ========================================================================== */
#include <stdint.h>
#include <ai/boot_info.h>

/* 尽早调用（console_init 之后、任何打印之前）：注册日志 sink，缓存启动日志 */
void persist_early_init(void);
/* fs_init 之后调用：定位分区、回读设置/状态、把启动日志落盘 */
int  persist_init(const struct ai_boot_info *bi);
/* 主循环里节流刷新：日志、设置变更、运行时间 */
void persist_poll(void);
/* 键盘/串口输入活动时可调用，立即尝试刷新（返回是否写了盘） */
int  persist_flush(void);
int  persist_ready(void);          /* 1 = 有可用持久化卷 */
int  persist_volume(void);         /* 卷号，无则 -1 */
const char *persist_prefix(void);  /* "<卷号>:/" 或 "" */

int  persist_save_text(const char *name, const char *text);
int  persist_load_text(const char *name, char *buf, uint32_t cap, uint32_t *got);
int  persist_save_history(const char *text);
int  persist_load_history(char *buf, uint32_t cap, uint32_t *got);
void persist_save_settings_now(void);
void persist_status(void);
/* 仅供测试/诊断：返回当前启动介质类型与启动分区匹配情况 */
int  persist_media_kind(void);
int  persist_boot_part_matched(void);
uint32_t persist_boot_count(void);

#endif
