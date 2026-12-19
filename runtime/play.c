/* capk play: what Android calls in an app that plays on in the background (capk_media in capk.h).
 * Built in with PLAY := 1 in the app's Makefile, which also puts the classes capk.Play, capk.Keys
 * and capk.Noisy in the APK (tools/mkdex.c): their methods are these functions, which run on the
 * main thread. The work is in runtime/jni.c. */
#include "capk.h"
#include <jni.h>

#define METHOD(type, name) __attribute__((visibility("default"))) type Java_capk_##name

/* the service */
METHOD(jobject, Play_onBind)(JNIEnv *env, jobject self, jobject intent)
{
    (void)env; (void)self; (void)intent;
    return NULL;
}
METHOD(jint, Play_onStartCommand)(JNIEnv *env, jobject self, jobject intent, jint flags, jint id)
{
    (void)flags; (void)id;
    capk__media_service(env, self, intent);
    return 2;                           /* START_NOT_STICKY: a killed player stays silent */
}
METHOD(void, Play_onTaskRemoved)(JNIEnv *env, jobject self, jobject intent)      /* swiped off the recents */
{
    (void)env; (void)self; (void)intent;
    capk__media_stop(1);
}

/* the media session's buttons, and the audio focus */
#define KEY(name, what) METHOD(void, Keys_##name)(JNIEnv *env, jobject self) \
    { (void)env; (void)self; capk__media_event(what, 0); }
KEY(onPlay, CAPK_PLAY)
KEY(onPause, CAPK_PAUSE)
KEY(onSkipToNext, CAPK_NEXT)
KEY(onSkipToPrevious, CAPK_PREVIOUS)
METHOD(void, Keys_onSeekTo)(JNIEnv *env, jobject self, jlong ms)
{
    (void)env; (void)self;
    capk__media_event(CAPK_SEEK, ms);
}
METHOD(void, Keys_onStop)(JNIEnv *env, jobject self)
{
    (void)env; (void)self;
    capk__media_stop(0);
}
METHOD(void, Keys_onAudioFocusChange)(JNIEnv *env, jobject self, jint change)
{
    (void)env; (void)self;
    capk__media_focus(change);
}

/* Android tells those who want the audio focus apart by AudioManager.toString() + this: the default,
   the class and a hash code, can be the same in two capk apps, and neither would hear of the other */
METHOD(jstring, Keys_toString)(JNIEnv *env, jobject self)
{
    (void)self;
    return (*env)->NewStringUTF(env, capk__data_dir());     /* it has the package's name in it */
}

/* headphones unplugged: the rest is not for the whole room */
METHOD(void, Noisy_onReceive)(JNIEnv *env, jobject self, jobject context, jobject intent)
{
    (void)env; (void)self; (void)context; (void)intent;
    capk__media_event(CAPK_PAUSE, 0);
}
