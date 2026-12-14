#ifndef _CAPK_ANDROID_ASSET_MANAGER_JNI_H
#define _CAPK_ANDROID_ASSET_MANAGER_JNI_H
/* The native side of a Java android.content.res.AssetManager (libandroid.so, API 9). The
   pointer is valid while the Java object is. As in the NDK's asset_manager_jni.h. */
#include <android/asset_manager.h>
#include <jni.h>
AAssetManager *AAssetManager_fromJava(JNIEnv *env, jobject assetManager);
#endif
