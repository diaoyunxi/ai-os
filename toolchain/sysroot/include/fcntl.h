#ifndef _AI_FCNTL_H
#define _AI_FCNTL_H
#ifdef __cplusplus
extern "C" {
#endif
#include <sys/types.h>
int open(const char *path, int flags, ...);
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR   2
#define O_CREAT  0100
#define O_TRUNC  01000
#define O_APPEND 02000
#ifdef __cplusplus
}
#endif
#endif
