#ifndef _AI_STDIO_H
#define _AI_STDIO_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stddef.h>
#include <stdarg.h>
#include <sys/types.h>

typedef struct { int fd; int eof; int err; } FILE;
extern FILE *stdout;
extern FILE *stderr;
extern FILE *stdin;
#define EOF (-1)
#define BUFSIZ 1024
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

int      printf(const char *fmt, ...);
int      vprintf(const char *fmt, va_list ap);
int      fprintf(FILE *s, const char *fmt, ...);
int      vfprintf(FILE *s, const char *fmt, va_list ap);
int      sprintf(char *buf, const char *fmt, ...);
int      snprintf(char *buf, size_t n, const char *fmt, ...);
int      vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int      puts(const char *s);
int      fputs(const char *s, FILE *f);
int      putchar(int c);
int      fputc(int c, FILE *f);
char    *fgets(char *s, int n, FILE *f);
/* 上游 gguf.cpp 用 gguf_ftell/gguf_fseek 映射到 fseeko/ftello（off_t 版） */
off_t    ftello(FILE *f);
int      fseeko(FILE *f, off_t off, int whence);
/* POSIX getline：上游 ggml.c 的 ggml_print_backtrace() 会调用；
   实现由 user/ggml_base_compat.c 提供（裸机无进程/文件行读取，如实失败）。 */
ssize_t  getline(char **line, size_t *cap, FILE *f);
int      getchar(void);
size_t   fwrite(const void *p, size_t sz, size_t n, FILE *f);
size_t   fread(void *p, size_t sz, size_t n, FILE *f);
int      fflush(FILE *f);
int      feof(FILE *f);
int      ferror(FILE *f);
void     clearerr(FILE *f);
FILE    *fopen(const char *path, const char *mode);
int      fclose(FILE *f);
int      fseek(FILE *f, long off, int whence);
long     ftell(FILE *f);
int      remove(const char *path);
int      rename(const char *a, const char *b);
void     perror(const char *s);
void     setbuf(FILE *f, char *buf);
#ifdef __cplusplus
}
#endif
#endif
