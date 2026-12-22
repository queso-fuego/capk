/* capk: the service that keeps an app going when it is not on the screen: capk.CLASS, whose methods, called
 * on the main thread, are these functions. came(env, service), in runtime/jni.c, does the work. */
#ifndef CAPK_SERVICE_H
#define CAPK_SERVICE_H
#include "capk.h"
#include <jni.h>

#define CAPK_SERVICE(CLASS, came) \
__attribute__((visibility("default"))) jobject Java_capk_##CLASS##_onBind(JNIEnv *env, jobject self, jobject intent) \
{ \
    (void)env; (void)self; (void)intent; \
    return NULL; \
} \
__attribute__((visibility("default"))) jint Java_capk_##CLASS##_onStartCommand(JNIEnv *env, jobject self, jobject intent, \
                                                                              jint flags, jint id) \
{ \
    (void)intent; (void)flags; (void)id; \
    came(env, self); \
    return 2;           /* START_NOT_STICKY: started again from the background, it could not go on */ \
}
#endif
