/* capk and the main thread's looper, which waits for whatever happens next. */
#include "capk.h"
#include <time.h>

int64_t capk_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
