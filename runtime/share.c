/* capk share: what lets another app read a file that this one shares (capk_share_file in capk.h).
 * Built in with SHARE := 1 in the app's Makefile, which also puts the class capk.Share in the APK
 * (tools/mkdex.c): a ContentProvider that loads this library, and whose methods are these functions.
 * Android calls them on threads of its own, and starts the app's process for it if there is none, so
 * nothing here uses the app's state. The address of a file is content://PACKAGE.files and its path.
 * The manifest has the provider closed (exported="false"): Android lets another app in only for the
 * one address that it was given, and only to read. The work is in runtime/jni.c. */
#include "capk.h"
#include <jni.h>

#define METHOD(type, name) __attribute__((visibility("default"))) type Java_capk_Share_##name

METHOD(jboolean, onCreate)(JNIEnv *env, jobject self) { (void)env; (void)self; return 1; }

METHOD(jobject, openFile)(JNIEnv *env, jobject self, jobject uri, jstring mode)
{
    (void)self; (void)mode;             /* always to read */
    return capk__share_open(env, uri);
}
METHOD(jstring, getType)(JNIEnv *env, jobject self, jobject uri)
{
    (void)self;
    return capk__share_type(env, uri);
}
METHOD(jobject, query)(JNIEnv *env, jobject self, jobject uri, jobjectArray columns, jstring where, jobjectArray args, jstring order)
{
    (void)self; (void)where; (void)args; (void)order;
    return capk__share_about(env, uri, columns);
}

/* nothing can be changed */
METHOD(jobject, insert)(JNIEnv *env, jobject self, jobject uri, jobject values)
{
    (void)env; (void)self; (void)uri; (void)values;
    return NULL;
}
METHOD(jint, delete)(JNIEnv *env, jobject self, jobject uri, jstring where, jobjectArray args)
{
    (void)env; (void)self; (void)uri; (void)where; (void)args;
    return 0;
}
METHOD(jint, update)(JNIEnv *env, jobject self, jobject uri, jobject values, jstring where, jobjectArray args)
{
    (void)env; (void)self; (void)uri; (void)values; (void)where; (void)args;
    return 0;
}
