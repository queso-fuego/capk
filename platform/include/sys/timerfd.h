#ifndef _CAPK_SYS_TIMERFD_H
#define _CAPK_SYS_TIMERFD_H
/* timers as file descriptors: the fd becomes readable when the timer expires, and a read
   of 8 bytes (a uint64_t) returns how many times it has expired since the last read. Add
   it to an ALooper with ALooper_addFd. CLOCK_BOOTTIME counts while the device sleeps;
   CLOCK_MONOTONIC does not. */
#include <fcntl.h>
#include <time.h>
#define TFD_CLOEXEC O_CLOEXEC
#define TFD_NONBLOCK O_NONBLOCK
#define TFD_TIMER_ABSTIME (1 << 0)      /* it_value is a time on the clock, not a delay */
int timerfd_create(clockid_t clock, int flags);
/* an it_value of 0 disarms the timer */
int timerfd_settime(int fd, int flags, const struct itimerspec *value, struct itimerspec *old);
int timerfd_gettime(int fd, struct itimerspec *value);
#endif
