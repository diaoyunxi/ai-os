#ifndef AI_KERNEL_PINYIN_H
#define AI_KERNEL_PINYIN_H
#include <stdint.h>

/* 极简拼音输入法：拼音串 -> UTF-8 候选汉字串（每字 3 字节） */
#define PINYIN_MAX 16
#define PINYIN_CAND 9

/* 返回候选个数；cands 输出 UTF-8 字符串数组（指向静态表） */
int pinyin_lookup(const char *py, const char *cands[PINYIN_CAND]);

#endif
