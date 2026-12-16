/* capk wake: what an alarm starts in an app that Android killed, or a reboot if the manifest
 * asks for it (capk_wake_at in capk.h). Built in with WAKE := 1 in the app's Makefile, which
 * also puts the class capk.Wake in the APK (tools/mkdex.c): a BroadcastReceiver that loads
 * this library, and whose onReceive is this function. It runs on the main thread. In a process
 * that is still alive it has nothing to do: the broadcast thawed the process, and the app's
 * timerfds fire by themselves. */
#include "capk.h"
#include <jni.h>

__attribute__((visibility("default")))
void Java_capk_Wake_onReceive(JNIEnv *env, jobject self, jobject context, jobject intent)
{
    (void)self; (void)intent;
    capk__wake(env, context);
}
