/* Compiled by tests/Makefile for every toolchain and ABI: the limits and types that
 * platform/include defines by hand must agree with what the compiler knows of the target. */
#include <dirent.h>
#include <ifaddrs.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <termios.h>
#include <zlib.h>
#include <android/bitmap.h>
#include <android/native_activity.h>
#include <android/sensor.h>
#include <jni.h>
#include <media/NdkMediaCodec.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>

/* C99 has no _Static_assert or _Generic. SAME: an array of size -1 does not compile.
 * TYPE: a `want **` converts to a `t **` without a cast only if t and want are the same
 * type; otherwise it is a diagnosed constraint violation, which -Werror makes fatal. */
#define CAT_(a, b) a##b
#define CAT(a, b) CAT_(a, b)
#define SAME(a, b) typedef char CAT(capk_same_, __LINE__)[(a) == (b) ? 1 : -1]
#define TYPE(t, want) want *CAT(capk_want_, __LINE__); \
    t **CAT(capk_type_, __LINE__) = &CAT(capk_want_, __LINE__)

SAME(sizeof(struct termios), 36);
SAME(offsetof(struct termios, c_cc), 17);
SAME(sizeof(struct winsize), 8);
SAME(sizeof(sigset_t), 8);
SAME(sizeof(z_stream), 112);
SAME(offsetof(z_stream, adler), 96);
SAME(sizeof(AndroidBitmapInfo), 20);
SAME(sizeof(AMediaCodecBufferInfo), 24);
SAME(offsetof(AMediaCodecBufferInfo, presentationTimeUs), 8);
SAME(offsetof(AMediaCodecBufferInfo, flags), 16);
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

/* JNI: each function's place in the JNIEnv table, as the JNI specification numbers them
   ("index N in the JNIEnv interface function table"), and the JavaVM table's */
#define JNI_AT(name, index) SAME(offsetof(struct JNINativeInterface, name), (index) * sizeof(void *))
JNI_AT(GetVersion, 4);
JNI_AT(FindClass, 6);
JNI_AT(ExceptionDescribe, 16);
JNI_AT(PushLocalFrame, 19);
JNI_AT(NewGlobalRef, 21);
JNI_AT(DeleteLocalRef, 23);
JNI_AT(NewObject, 28);
JNI_AT(GetObjectClass, 31);
JNI_AT(GetMethodID, 33);
JNI_AT(CallObjectMethod, 34);
JNI_AT(CallIntMethod, 49);
JNI_AT(CallVoidMethod, 61);
JNI_AT(CallNonvirtualVoidMethod, 91);
JNI_AT(GetFieldID, 94);
JNI_AT(GetIntField, 100);
JNI_AT(SetDoubleField, 112);
JNI_AT(GetStaticMethodID, 113);
JNI_AT(CallStaticObjectMethod, 114);
JNI_AT(CallStaticVoidMethod, 141);
JNI_AT(GetStaticFieldID, 144);
JNI_AT(SetStaticDoubleField, 162);
JNI_AT(NewString, 163);
JNI_AT(GetStringChars, 165);
JNI_AT(NewStringUTF, 167);
JNI_AT(GetStringUTFChars, 169);
JNI_AT(GetArrayLength, 171);
JNI_AT(NewBooleanArray, 175);
JNI_AT(GetBooleanArrayElements, 183);
JNI_AT(ReleaseBooleanArrayElements, 191);
JNI_AT(GetBooleanArrayRegion, 199);
JNI_AT(SetBooleanArrayRegion, 207);
JNI_AT(RegisterNatives, 215);
JNI_AT(GetJavaVM, 219);
JNI_AT(GetStringRegion, 220);
JNI_AT(GetPrimitiveArrayCritical, 222);
JNI_AT(NewWeakGlobalRef, 226);
JNI_AT(ExceptionCheck, 228);
JNI_AT(NewDirectByteBuffer, 229);
JNI_AT(GetObjectRefType, 232);
SAME(sizeof(struct JNINativeInterface), 233 * sizeof(void *));
SAME(offsetof(struct JNIInvokeInterface, AttachCurrentThread), 4 * sizeof(void *));
SAME(offsetof(struct JNIInvokeInterface, GetEnv), 6 * sizeof(void *));
SAME(sizeof(jvalue), 8);
SAME(sizeof(jboolean), 1);
SAME(sizeof(jchar), 2);
/* ANativeActivity, whose layout the NDK fixes */
SAME(offsetof(ANativeActivity, vm), 8);
SAME(offsetof(ANativeActivity, clazz), 24);
SAME(offsetof(ANativeActivity, sdkVersion), 48);
SAME(offsetof(ANativeActivity, assetManager), 64);

/* sockets: the kernel's layouts, and bionic's addrinfo (BSD order: ai_canonname before ai_addr) */
SAME(sizeof(struct dirent), 280);
SAME(offsetof(struct dirent, d_type), 18);
SAME(offsetof(struct dirent, d_name), 19);
SAME(sizeof(socklen_t), 4);
SAME(sizeof(struct sockaddr), 16);
SAME(sizeof(struct sockaddr_in), 16);
SAME(offsetof(struct sockaddr_in, sin_addr), 4);
SAME(sizeof(struct sockaddr_in6), 28);
SAME(offsetof(struct sockaddr_in6, sin6_addr), 8);
SAME(sizeof(struct sockaddr_storage), 128);
SAME(sizeof(struct addrinfo), 48);
SAME(offsetof(struct addrinfo, ai_addrlen), 16);
SAME(offsetof(struct addrinfo, ai_canonname), 24);
SAME(offsetof(struct addrinfo, ai_addr), 32);
SAME(offsetof(struct addrinfo, ai_next), 40);
SAME(sizeof(struct ifaddrs), 56);
SAME(offsetof(struct ifaddrs, ifa_addr), 24);
SAME(sizeof(struct pollfd), 8);
SAME(sizeof(pthread_t), 8);
SAME(sizeof(pthread_attr_t), 56);

int capk_probe;

/* the kernel's new_utsname: six 65-byte strings */
SAME(sizeof(struct utsname), 6 * 65);
SAME(sizeof(struct itimerspec), 2 * sizeof(struct timespec));
SAME(sizeof(struct timespec), 16);

SAME(sizeof(struct statx), 256);
SAME(offsetof(struct statx, stx_mode), 28);
SAME(offsetof(struct statx, stx_size), 40);
SAME(offsetof(struct statx, stx_mtime), 112);
