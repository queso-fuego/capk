#ifndef _CAPK_SYS_IOCTL_H
#define _CAPK_SYS_IOCTL_H
struct winsize {
    unsigned short ws_row, ws_col, ws_xpixel, ws_ypixel;
};
#define TIOCSCTTY 0x540e                /* the terminal becomes the session's own */
#define TIOCGWINSZ 0x5413
#define TIOCSWINSZ 0x5414
int ioctl(int fd, int request, ...);
#endif
