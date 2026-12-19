#ifndef _AI_SYS_STAT_H
#define _AI_SYS_STAT_H
#ifdef __cplusplus
extern "C" {
#endif
#include <sys/types.h>
struct stat {
    dev_t st_dev; ino_t st_ino; mode_t st_mode; uint64_t st_nlink;
    uid_t st_uid; gid_t st_gid; off_t st_size; time_t st_mtime;
};
int stat(const char *path, struct stat *st);
int fstat(int fd, struct stat *st);
int mkdir(const char *path, mode_t mode);
#define S_IFMT  0170000
#define S_IFDIR 0040000
#define S_IFREG 0100000
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#ifdef __cplusplus
}
#endif
#endif
