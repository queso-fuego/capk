/*
 * EGL/eglplatform.h: EGL's native types on Android (capk platform header, written from the
 * EGL 1.5 specification). A window surface is made from the activity's ANativeWindow.
 */
#ifndef _CAPK_EGL_EGLPLATFORM_H
#define _CAPK_EGL_EGLPLATFORM_H
#include <stdint.h>

struct ANativeWindow;
struct egl_native_pixmap_t;
typedef void *EGLNativeDisplayType;
typedef struct egl_native_pixmap_t *EGLNativePixmapType;
typedef struct ANativeWindow *EGLNativeWindowType;
typedef EGLNativeDisplayType NativeDisplayType;
typedef EGLNativePixmapType NativePixmapType;
typedef EGLNativeWindowType NativeWindowType;
typedef int32_t EGLint;

#define EGL_CAST(type, value) ((type) (value))

#endif
