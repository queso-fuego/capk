#ifndef _CAPK_DIRENT_H
#define _CAPK_DIRENT_H
/* Reading a directory: opendir, then readdir until NULL, then closedir. */
#include <stdint.h>
#include <sys/types.h>
typedef struct DIR DIR;
struct dirent {                     /* Bionic's, the same on every 64-bit ABI */
    uint64_t d_ino;
    int64_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;           /* DT_DIR, DT_REG ...; DT_UNKNOWN if the file system does not say */
    char d_name[256];
};
enum { DT_UNKNOWN = 0, DT_FIFO = 1, DT_CHR = 2, DT_DIR = 4, DT_BLK = 6, DT_REG = 8, DT_LNK = 10,
       DT_SOCK = 12 };
DIR *opendir(const char *path);
struct dirent *readdir(DIR *d);
int closedir(DIR *d);
#endif
