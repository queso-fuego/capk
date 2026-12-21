/* capk job: what Android runs every so often in an app that wants it (capk_job in capk.h). Built in with
 * JOB := 1 in the app's Makefile, which also puts the class capk.Job in the APK (tools/mkdex.c): a JobService,
 * whose methods are these functions. They run on the main thread. The work is in runtime/jni.c. */
#include "capk.h"
#include <jni.h>

#define METHOD(type, name) __attribute__((visibility("default"))) type Java_capk_##name

/* true: it goes on after this, until capk_job_done */
METHOD(jboolean, Job_onStartJob)(JNIEnv *env, jobject self, jobject params)
{
    capk__wake(env, self);              /* app_init, if the process is new; a service is a Context */
    return (jboolean)capk__job_start(env, self, params);
}
/* it took too long, or the network is gone. false: not again before its time */
METHOD(jboolean, Job_onStopJob)(JNIEnv *env, jobject self, jobject params)
{
    (void)self; (void)params;
    capk__job_stop(env);
    return 0;
}
