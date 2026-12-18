#ifndef _CAPK_SYS_STAT_H
#define _CAPK_SYS_STAT_H
/* Making directories, and statx for a file's size, times and kind: capk declares no struct stat,
   which differs between the ABIs, as struct statx does not. */
#include <stdint.h>
#include <sys/types.h>
struct statx_timestamp {
    int64_t tv_sec;
    uint32_t tv_nsec;
    int32_t __reserved;
};
struct statx {
    uint32_t stx_mask;              /* which of the fields below are filled in */
    uint32_t stx_blksize;
    uint64_t stx_attributes;
    uint32_t stx_nlink, stx_uid, stx_gid;
    uint16_t stx_mode, __spare0;    /* S_ISREG(mode), S_ISDIR(mode) */
    uint64_t stx_ino, stx_size, stx_blocks, stx_attributes_mask;
    struct statx_timestamp stx_atime, stx_btime, stx_ctime, stx_mtime;
    uint32_t stx_rdev_major, stx_rdev_minor, stx_dev_major, stx_dev_minor;
    uint64_t __spare2[14];
};
#define STATX_TYPE 0x1u
#define STATX_MTIME 0x40u
#define STATX_SIZE 0x200u
#define S_IFMT 0170000
#define S_ISDIR(mode) (((mode) & S_IFMT) == 0040000)
#define S_ISREG(mode) (((mode) & S_IFMT) == 0100000)
int mkdir(const char *path, mode_t mode);
/* a relative path starts from dir, or from the current directory with AT_FDCWD (<fcntl.h>) */
int statx(int dir, const char *path, int flags, unsigned int mask, struct statx *st);
#endif
