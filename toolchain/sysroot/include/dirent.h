#ifndef _AI_DIRENT_H
#define _AI_DIRENT_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stdint.h>
#define NAME_MAX 64
struct dirent { uint64_t d_ino; char d_name[NAME_MAX + 1]; };
typedef struct { int fd; } DIR;
DIR *opendir(const char *name);
struct dirent *readdir(DIR *d);
int closedir(DIR *d);
#ifdef __cplusplus
}
#endif
#endif
