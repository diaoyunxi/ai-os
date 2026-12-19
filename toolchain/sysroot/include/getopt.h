#ifndef _AI_GETOPT_H
#define _AI_GETOPT_H
#ifdef __cplusplus
extern "C" {
#endif
extern char *optarg;
extern int optind, opterr, optopt;
int getopt(int argc, char *const argv[], const char *opts);
#ifdef __cplusplus
}
#endif
#endif
