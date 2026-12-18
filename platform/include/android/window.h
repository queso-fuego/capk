#ifndef _CAPK_ANDROID_WINDOW_H
#define _CAPK_ANDROID_WINDOW_H
/* for ANativeActivity_setWindowFlags; runtime/jni.c sets the lock screen's flags from Java */
enum {
    AWINDOW_FLAG_KEEP_SCREEN_ON = 0x00000080,      /* while the window shows */
    AWINDOW_FLAG_SECURE = 0x00002000               /* no screenshots */
};
#endif
