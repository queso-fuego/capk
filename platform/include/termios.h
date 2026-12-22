#ifndef _CAPK_TERMIOS_H
#define _CAPK_TERMIOS_H
typedef unsigned int tcflag_t;
typedef unsigned char cc_t;
struct termios {
    tcflag_t c_iflag, c_oflag, c_cflag, c_lflag;
    cc_t c_line;
    cc_t c_cc[19];
};
#define IUTF8 0040000                   /* c_iflag: erasing a character takes all its bytes */
#define ICANON 0000002                  /* c_lflag: what is typed comes in lines */
#define TCSANOW 0
int tcgetattr(int fd, struct termios *t);
int tcsetattr(int fd, int when, const struct termios *t);
#endif
