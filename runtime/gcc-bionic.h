/* Force-included (-include) when compiling against Bionic headers with GCC.
 * Bionic marks API availability with clang-only attributes; GCC doesn't
 * understand them, so turn them off. Everything else in the headers is plain C. */
#ifndef CAPK_GCC_BIONIC_H
#define CAPK_GCC_BIONIC_H
#define BIONIC_IOCTL_NO_SIGNEDNESS_OVERLOAD 1   /* clang-only overload in bits/ioctl.h */
#include <android/versioning.h>
#undef __BIONIC_AVAILABILITY
#define __BIONIC_AVAILABILITY(...)
/* clang nullability qualifiers */
#define _Nonnull
#define _Nullable
#define _Null_unspecified
#define _Nullable_result
#endif
