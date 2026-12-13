#ifndef _CAPK_ANDROID_NATIVE_ACTIVITY_H
#define _CAPK_ANDROID_NATIVE_ACTIVITY_H
#include <stddef.h>
#include <stdint.h>
#include <android/asset_manager.h>
#include <android/input.h>
#include <android/native_window.h>
#include <android/rect.h>
#include <jni.h>
struct ANativeActivityCallbacks;
/* Layout must match the platform's exactly. */
typedef struct ANativeActivity {
    struct ANativeActivityCallbacks *callbacks;
    JavaVM *vm;
    JNIEnv *env;              /* the main thread's */
    jobject clazz;            /* the NativeActivity object, not its class */
    const char *internalDataPath;
    const char *externalDataPath;
    int32_t sdkVersion;
    void *instance;
    AAssetManager *assetManager;
    const char *obbPath;
} ANativeActivity;
typedef struct ANativeActivityCallbacks {
    void (*onStart)(ANativeActivity *a);
    void (*onResume)(ANativeActivity *a);
    void *(*onSaveInstanceState)(ANativeActivity *a, size_t *outSize);
    void (*onPause)(ANativeActivity *a);
    void (*onStop)(ANativeActivity *a);
    void (*onDestroy)(ANativeActivity *a);
    void (*onWindowFocusChanged)(ANativeActivity *a, int hasFocus);
    void (*onNativeWindowCreated)(ANativeActivity *a, ANativeWindow *w);
    void (*onNativeWindowResized)(ANativeActivity *a, ANativeWindow *w);
    void (*onNativeWindowRedrawNeeded)(ANativeActivity *a, ANativeWindow *w);
    void (*onNativeWindowDestroyed)(ANativeActivity *a, ANativeWindow *w);
    void (*onInputQueueCreated)(ANativeActivity *a, AInputQueue *q);
    void (*onInputQueueDestroyed)(ANativeActivity *a, AInputQueue *q);
    void (*onContentRectChanged)(ANativeActivity *a, const ARect *r);
    void (*onConfigurationChanged)(ANativeActivity *a);
    void (*onLowMemory)(ANativeActivity *a);
} ANativeActivityCallbacks;
typedef void ANativeActivity_createFunc(ANativeActivity *a, void *savedState, size_t savedStateSize);
enum { ANATIVEACTIVITY_SHOW_SOFT_INPUT_IMPLICIT = 1, ANATIVEACTIVITY_SHOW_SOFT_INPUT_FORCED = 2 };
enum { ANATIVEACTIVITY_HIDE_SOFT_INPUT_IMPLICIT_ONLY = 1, ANATIVEACTIVITY_HIDE_SOFT_INPUT_NOT_ALWAYS = 2 };
void ANativeActivity_finish(ANativeActivity *a);
void ANativeActivity_setWindowFormat(ANativeActivity *a, int32_t format);
void ANativeActivity_setWindowFlags(ANativeActivity *a, uint32_t addFlags, uint32_t removeFlags);
void ANativeActivity_showSoftInput(ANativeActivity *a, uint32_t flags);
void ANativeActivity_hideSoftInput(ANativeActivity *a, uint32_t flags);
#endif
