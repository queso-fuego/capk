/* Compiled by tests/Makefile for every toolchain and ABI: the limits and types that
 * platform/include defines by hand must agree with what the compiler knows of the target. */
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <android/sensor.h>

/* C99 has no _Static_assert or _Generic. SAME: an array of size -1 does not compile.
 * TYPE: a `want **` converts to a `t **` without a cast only if t and want are the same
 * type; otherwise it is a diagnosed constraint violation, which -Werror makes fatal. */
#define CAT_(a, b) a##b
#define CAT(a, b) CAT_(a, b)
#define SAME(a, b) typedef char CAT(capk_same_, __LINE__)[(a) == (b) ? 1 : -1]
#define TYPE(t, want) want *CAT(capk_want_, __LINE__); \
    t **CAT(capk_type_, __LINE__) = &CAT(capk_want_, __LINE__)

SAME(CHAR_MIN, (char)-1 < 0 ? SCHAR_MIN : 0);
SAME(CHAR_MAX, (char)-1 < 0 ? SCHAR_MAX : UCHAR_MAX);
SAME(INT_MAX, __INT_MAX__);
SAME(LONG_MAX, __LONG_MAX__);
SAME(LLONG_MAX, __LONG_LONG_MAX__);
SAME(INT64_MAX, __INT64_MAX__);
SAME(INTPTR_MAX, __INTPTR_MAX__);
SAME(INTMAX_MAX, __INTMAX_MAX__);
SAME(SIZE_MAX, __SIZE_MAX__);
SAME(PTRDIFF_MAX, __PTRDIFF_MAX__);
SAME(sizeof(void *), 8);
/* Android's arm64 and x86_64 long double are both IEEE quad */
SAME(sizeof(long double), 16);
SAME(__LDBL_MANT_DIG__, 113);

TYPE(int64_t, __INT64_TYPE__);
TYPE(uint64_t, __UINT64_TYPE__);
TYPE(intptr_t, __INTPTR_TYPE__);
TYPE(uintptr_t, __UINTPTR_TYPE__);
TYPE(intmax_t, __INTMAX_TYPE__);
TYPE(ssize_t, __PTRDIFF_TYPE__);

/* ASensorEvent as the NDK lays it out (capk names the NDK's anonymous union u) */
SAME(sizeof(ASensorVector), 16);
SAME(sizeof(ASensorEvent), 104);
SAME(offsetof(ASensorEvent, timestamp), 16);
SAME(offsetof(ASensorEvent, u), 24);
SAME(offsetof(ASensorEvent, flags), 88);

int capk_probe;
