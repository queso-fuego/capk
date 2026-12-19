#ifndef _CAPK_ANDROID_NATIVE_WINDOW_H
#define _CAPK_ANDROID_NATIVE_WINDOW_H
#include <stdint.h>
#include <android/rect.h>
typedef struct ANativeWindow ANativeWindow;
enum { WINDOW_FORMAT_RGBA_8888 = 1, WINDOW_FORMAT_RGBX_8888 = 2, WINDOW_FORMAT_RGB_565 = 4 };
typedef struct ANativeWindow_Buffer {
    int32_t width, height, stride, format;   /* stride in pixels */
    void *bits;
    uint32_t reserved[6];
} ANativeWindow_Buffer;
void ANativeWindow_acquire(ANativeWindow *w);
void ANativeWindow_release(ANativeWindow *w);
int32_t ANativeWindow_getWidth(ANativeWindow *w);
int32_t ANativeWindow_getHeight(ANativeWindow *w);
int32_t ANativeWindow_getFormat(ANativeWindow *w);
int32_t ANativeWindow_setBuffersGeometry(ANativeWindow *w, int32_t width, int32_t height, int32_t format);
int32_t ANativeWindow_lock(ANativeWindow *w, ANativeWindow_Buffer *out, ARect *dirty);
int32_t ANativeWindow_unlockAndPost(ANativeWindow *w);
/* how often a second new pictures come, for the display to suit; 0: no wish (API 30) */
enum { ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT = 0, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE = 1 };
int32_t ANativeWindow_setFrameRate(ANativeWindow *w, float frameRate, int8_t compatibility);
#endif
