/* capk JNI helpers: Android features that only have Java APIs, called through JNI. Every capk
 * callback runs on the activity's main thread, whose JNIEnv is activity->env, so no thread
 * is attached. Each helper works inside its own local reference frame, and a Java exception
 * is logged (with its stack trace) and cleared, so a failed call returns an error instead of
 * killing the app. */
#include "capk.h"
#include <android/asset_manager_jni.h>
#include <android/bitmap.h>
#include <android/choreographer.h>
#include <fcntl.h>
#include <jni.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define J(f, ...) (*env)->f(env, __VA_ARGS__)

/* ------------------------------------------------------------------ plumbing */

/* The process can outlive its activity (see onDestroy in capk.c), and a timer may then want
   to post a notification. For that, the first call made with an activity keeps the JavaVM
   and a global reference to the Application, a Context that lives as long as the process. */
static JavaVM *vm;
static jobject app_ctx;
static int sdk;
static void remember(JNIEnv *env, capk_app *a);

static JNIEnv *begin(capk_app *a)
{
    JNIEnv *env = a && a->activity ? a->activity->env : NULL;
    if (env && J(PushLocalFrame, 16) < 0) {
        (*env)->ExceptionClear(env);
        return NULL;
    }
    if (env && !app_ctx) remember(env, a);
    return env;
}
static void end(JNIEnv *env) { J(PopLocalFrame, NULL); }

/* 1 if the last call threw: the exception is logged and cleared */
static int threw(JNIEnv *env, const char *what)
{
    if (!(*env)->ExceptionCheck(env)) return 0;
    (*env)->ExceptionDescribe(env);
    (*env)->ExceptionClear(env);
    LOGE("JNI: %s failed", what);
    return 1;
}

static void remember(JNIEnv *env, capk_app *a)
{
    jobject act = a->activity->clazz;
    vm = a->activity->vm;
    sdk = a->activity->sdkVersion;
    jclass c = J(GetObjectClass, act);
    jmethodID get = J(GetMethodID, c, "getApplicationContext", "()Landroid/content/Context;");
    jobject ctx = get ? J(CallObjectMethod, act, get) : NULL;
    if (!threw(env, "getApplicationContext") && ctx) app_ctx = J(NewGlobalRef, ctx);
}

/* like begin, but also once the activity is gone (on the main thread: its JNIEnv is the
   activity's); *ctx is the Application */
static JNIEnv *begin_ctx(capk_app *a, jobject *ctx)
{
    JNIEnv *env = begin(a);
    if (!env) {
        if (!vm || (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK || !env) return NULL;
        if (J(PushLocalFrame, 16) < 0) { (*env)->ExceptionClear(env); return NULL; }
    }
    if (!app_ctx) { end(env); return NULL; }
    *ctx = app_ctx;
    return env;
}

/* UTF-8 -> Java string. Not NewStringUTF: that takes "modified UTF-8", and with CheckJNI
   (on for debuggable apps) a 4-byte sequence such as an emoji aborts the app. Bad bytes
   become U+FFFD. */
static jstring jstr(JNIEnv *env, const char *s)
{
    size_t n = strlen(s), k = 0;
    jchar *u = malloc((n + 1) * sizeof *u);
    if (!u) return NULL;
    while (*s) {
        unsigned cp = capk_utf8_next(&s);
        if (cp >= 0x10000) {
            u[k++] = (jchar)(0xd800 | (cp - 0x10000) >> 10);
            u[k++] = (jchar)(0xdc00 | (cp & 0x3ff));
        } else {
            u[k++] = (jchar)cp;
        }
    }
    jstring r = J(NewString, u, (jsize)k);
    free(u);
    return threw(env, "NewString") ? NULL : r;
}

/* Java string -> malloc'd UTF-8 (unpaired surrogates become U+FFFD) */
static char *cstr(JNIEnv *env, jstring js)
{
    jsize n = J(GetStringLength, js);
    jchar *u = malloc(((size_t)n + 1) * sizeof *u);
    char *s = malloc((size_t)n * 3 + 1);
    if (!u || !s) { free(u); free(s); return NULL; }
    J(GetStringRegion, js, 0, n, u);
    size_t k = 0;
    for (jsize i = 0; i < n; i++) {
        unsigned cp = u[i];
        if (cp >= 0xd800 && cp < 0xdc00 && i + 1 < n && u[i + 1] >= 0xdc00 && u[i + 1] < 0xe000)
            cp = 0x10000 + ((cp - 0xd800) << 10 | (u[++i] - 0xdc00u));
        else if (cp >= 0xd800 && cp < 0xe000)
            cp = 0xfffd;
        k += (size_t)capk_utf8_put(s + k, cp);     /* 4 bytes only for 2 UTF-16 units: fits */
    }
    s[k] = 0;
    free(u);
    return s;
}

/* ------------------------------------------------------------------ runs of calls */

/* A run of calls into Java: once one fails (it threw, or the object to call is NULL), the
   rest do nothing and return 0 or NULL. So a function makes its calls one after the other,
   passing on what they return, and looks at ok once, at the end. A call that throws is logged
   with its stack (threw) and cleared; in a quiet run it is kept in thrown instead, for the
   caller to say what went wrong. A NULL that a call returns does not stop the run; calling
   something on it does. */
typedef struct {
    JNIEnv *env;
    int ok, quiet;
    jthrowable thrown;
} jrun;

static jrun run(JNIEnv *env)
{
    jrun r = { env, 1, 0, NULL };
    return r;
}

static const jvalue none;

/* 1 if the last call threw: the run has failed */
static int failed(jrun *r, const char *what)
{
    JNIEnv *env = r->env;
    if (!(*env)->ExceptionCheck(env)) return 0;
    if (r->quiet) {
        r->thrown = (*env)->ExceptionOccurred(env);
        (*env)->ExceptionClear(env);
    } else {
        threw(env, what);
    }
    r->ok = 0;
    return 1;
}

/* the method of class c, or a static one (obj NULL), called with the Call...MethodV that its
   signature's return type asks for, as CheckJNI (on for debuggable apps) insists */
static jvalue invoke(jrun *r, jclass c, jobject obj, const char *name, const char *sig, va_list ap)
{
    JNIEnv *env = r->env;
    jmethodID m = obj ? J(GetMethodID, c, name, sig) : J(GetStaticMethodID, c, name, sig);
    if (failed(r, name)) return none;
    jvalue v = none;
#define CALL(T, field) v.field = obj ? J(Call##T##MethodV, obj, m, ap) : J(CallStatic##T##MethodV, c, m, ap)
    switch (strchr(sig, ')')[1]) {
    case 'V':
        if (obj) J(CallVoidMethodV, obj, m, ap);
        else J(CallStaticVoidMethodV, c, m, ap);
        break;
    case 'Z': CALL(Boolean, z); break;
    case 'B': CALL(Byte, b); break;
    case 'C': CALL(Char, c); break;
    case 'S': CALL(Short, s); break;
    case 'I': CALL(Int, i); break;
    case 'J': CALL(Long, j); break;
    case 'F': CALL(Float, f); break;
    case 'D': CALL(Double, d); break;
    default: CALL(Object, l); break;
    }
#undef CALL
    return failed(r, name) ? none : v;
}

/* obj.name(...), by obj's own class */
static jvalue jcall(jrun *r, jobject obj, const char *name, const char *sig, ...)
{
    if (!r->ok || !obj) { r->ok = 0; return none; }
    JNIEnv *env = r->env;
    jclass c = J(GetObjectClass, obj);
    va_list ap;
    va_start(ap, sig);
    jvalue v = invoke(r, c, obj, name, sig, ap);
    va_end(ap);
    J(DeleteLocalRef, c);
    return v;
}

/* the class's static method, cls in JNI's form: "android/widget/Toast" */
static jvalue jstatic(jrun *r, const char *cls, const char *name, const char *sig, ...)
{
    if (!r->ok) return none;
    JNIEnv *env = r->env;
    jclass c = J(FindClass, cls);
    if (failed(r, cls)) return none;
    va_list ap;
    va_start(ap, sig);
    jvalue v = invoke(r, c, NULL, name, sig, ap);
    va_end(ap);
    J(DeleteLocalRef, c);
    return v;
}

/* new cls(...), sig the constructor's: "(II)V" */
static jobject jnew(jrun *r, const char *cls, const char *sig, ...)
{
    if (!r->ok) return NULL;
    JNIEnv *env = r->env;
    jclass c = J(FindClass, cls);
    if (failed(r, cls)) return NULL;
    jmethodID m = J(GetMethodID, c, "<init>", sig);
    jobject o = NULL;
    if (!failed(r, cls)) {
        va_list ap;
        va_start(ap, sig);
        o = J(NewObjectV, c, m, ap);
        va_end(ap);
        if (failed(r, cls)) o = NULL;
    }
    J(DeleteLocalRef, c);
    return o;
}

/* a method of the class, for a caller that calls it many times itself */
static jmethodID jmethod(jrun *r, const char *cls, const char *name, const char *sig)
{
    if (!r->ok) return NULL;
    JNIEnv *env = r->env;
    jclass c = J(FindClass, cls);
    if (failed(r, cls)) return NULL;
    jmethodID m = J(GetMethodID, c, name, sig);
    J(DeleteLocalRef, c);
    return failed(r, name) ? NULL : m;
}

/* obj.name, a field of that type ("I"), read or written */
static jfieldID field(jrun *r, jobject obj, const char *name, const char *type)
{
    if (!r->ok || !obj) { r->ok = 0; return NULL; }
    JNIEnv *env = r->env;
    jclass c = J(GetObjectClass, obj);
    jfieldID f = J(GetFieldID, c, name, type);
    J(DeleteLocalRef, c);
    return failed(r, name) ? NULL : f;
}
static jint jget_int(jrun *r, jobject obj, const char *name)
{
    jfieldID f = field(r, obj, name, "I");
    return f ? (*r->env)->GetIntField(r->env, obj, f) : 0;
}
static float jget_float(jrun *r, jobject obj, const char *name)
{
    jfieldID f = field(r, obj, name, "F");
    return f ? (*r->env)->GetFloatField(r->env, obj, f) : 0;
}
static void jset_int(jrun *r, jobject obj, const char *name, jint value)
{
    jfieldID f = field(r, obj, name, "I");
    if (f) (*r->env)->SetIntField(r->env, obj, f, value);
}

/* the class's static field: type "I" (in .i) or an object's ("Landroid/...;", in .l) */
static jvalue jstatic_field(jrun *r, const char *cls, const char *name, const char *type)
{
    if (!r->ok) return none;
    JNIEnv *env = r->env;
    jclass c = J(FindClass, cls);
    if (failed(r, cls)) return none;
    jfieldID f = J(GetStaticFieldID, c, name, type);
    jvalue v = none;
    if (!failed(r, name)) {
        if (*type == 'I') v.i = J(GetStaticIntField, c, f);
        else v.l = J(GetStaticObjectField, c, f);
    }
    J(DeleteLocalRef, c);
    return v;
}

/* jstr in a run */
static jstring jtext(jrun *r, const char *s)
{
    if (!r->ok) return NULL;
    jstring js = jstr(r->env, s);
    if (!js) r->ok = 0;
    return js;
}

/* new String[] { s }, or { s, t } if t is not NULL */
static jobjectArray jstrings(jrun *r, jstring s, jstring t)
{
    if (!r->ok) return NULL;
    JNIEnv *env = r->env;
    jclass c = J(FindClass, "java/lang/String");
    if (failed(r, "String")) return NULL;
    jobjectArray a = J(NewObjectArray, t ? 2 : 1, c, s);
    J(DeleteLocalRef, c);
    if (a && t) J(SetObjectArrayElement, a, 1, t);
    return failed(r, "NewObjectArray") ? NULL : a;
}

/* context.getSystemService(name) */
static jobject service(jrun *r, jobject ctx, const char *name)
{
    return jcall(r, ctx, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;",
                 jtext(r, name)).l;
}

/* activity.getWindow().getDecorView() */
static jobject decor_view(jrun *r, capk_app *a)
{
    jobject w = jcall(r, a->activity->clazz, "getWindow", "()Landroid/view/Window;").l;
    return jcall(r, w, "getDecorView", "()Landroid/view/View;").l;
}

/* the activity's configuration: uiMode's night bits. AConfiguration lags behind it in
   onConfigurationChanged (it still has the old value there). */
int capk__read_config(capk_app *a, AConfiguration *cfg)
{
    /* NativeActivity's assetManager belongs to the resources the activity started with. When
       the activity handles a configuration change itself (configChanges), its resources get
       a new implementation, and the old asset manager keeps the old configuration: turned to
       landscape, it still says portrait. getResources().getAssets() is the current one. */
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jrun r = run(env);
    jobject res = jcall(&r, a->activity->clazz, "getResources", "()Landroid/content/res/Resources;").l;
    jobject am = jcall(&r, res, "getAssets", "()Landroid/content/res/AssetManager;").l;
    AAssetManager *m = am ? AAssetManager_fromJava(env, am) : NULL;
    if (m) AConfiguration_fromAssetManager(cfg, m);     /* copied while the object lives */
    end(env);
    return m ? 0 : -1;
}

/* the status and navigation bars' icons: dark (light 1, for a light app) or light */
int capk__light_bars(capk_app *a, int light)
{
    enum { LIGHT_STATUS_BARS = 8, LIGHT_NAVIGATION_BARS = 16 };   /* WindowInsetsController */
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jrun r = run(env);
    jobject w = jcall(&r, a->activity->clazz, "getWindow", "()Landroid/view/Window;").l;
    jobject ic = jcall(&r, w, "getInsetsController", "()Landroid/view/WindowInsetsController;").l;
    jint mask = LIGHT_STATUS_BARS | LIGHT_NAVIGATION_BARS;
    jcall(&r, ic, "setSystemBarsAppearance", "(II)V", light ? mask : 0, mask);
    end(env);
    return r.ok ? 0 : -1;
}

/* ------------------------------------------------------------------ the helpers */

void capk_toast(capk_app *a, const char *text)
{
    JNIEnv *env = begin(a);
    if (!env) return;
    jrun r = run(env);
    jint duration = strlen(text) > 40;                /* LENGTH_SHORT, or LENGTH_LONG */
    jobject t = jstatic(&r, "android/widget/Toast", "makeText",
                        "(Landroid/content/Context;Ljava/lang/CharSequence;I)Landroid/widget/Toast;",
                        a->activity->clazz, jtext(&r, text), duration).l;
    jcall(&r, t, "show", "()V");
    end(env);
}

int capk_vibrate(capk_app *a, int ms)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jrun r = run(env);
    jobject vib = service(&r, a->activity->clazz, "vibrator");
    jobject e = jstatic(&r, "android/os/VibrationEffect", "createOneShot",
                        "(JI)Landroid/os/VibrationEffect;", (jlong)ms, (jint)-1).l;  /* default strength */
    /* Android 13+: say it is media vibration. With no usage it counts as touch feedback, which
       the phone's settings may turn off (and do on the Pixel 8 this was tested on) */
    jobject attr = NULL;
    if (a->activity->sdkVersion >= 33) {
        jrun o = run(env);
        const char *va = "android/os/VibrationAttributes";
        attr = jstatic(&o, va, "createForUsage", "(I)Landroid/os/VibrationAttributes;",
                       jstatic_field(&o, va, "USAGE_MEDIA", "I").i).l;
        if (!o.ok) attr = NULL;
    }
    int ready = r.ok;
    if (attr)
        jcall(&r, vib, "vibrate", "(Landroid/os/VibrationEffect;Landroid/os/VibrationAttributes;)V",
              e, attr);
    else
        jcall(&r, vib, "vibrate", "(Landroid/os/VibrationEffect;)V", e);
    if (ready && !r.ok)
        LOGE("vibrating needs <uses-permission android:name=\"android.permission.VIBRATE\"/>");
    end(env);
    return r.ok ? 0 : -1;
}

int capk_clipboard_set(capk_app *a, const char *text)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jrun r = run(env);
    jobject cm = service(&r, a->activity->clazz, "clipboard");
    jstring label = jtext(&r, "text"), s = jtext(&r, text);
    jobject clip = jstatic(&r, "android/content/ClipData", "newPlainText",
        "(Ljava/lang/CharSequence;Ljava/lang/CharSequence;)Landroid/content/ClipData;", label, s).l;
    jcall(&r, cm, "setPrimaryClip", "(Landroid/content/ClipData;)V", clip);
    end(env);
    return r.ok ? 0 : -1;
}

char *capk_clipboard_get(capk_app *a)
{
    JNIEnv *env = begin(a);
    if (!env) return NULL;
    jrun r = run(env);
    jobject act = a->activity->clazz;
    jobject cm = service(&r, act, "clipboard");
    jobject clip = jcall(&r, cm, "getPrimaryClip", "()Landroid/content/ClipData;").l;  /* NULL: empty */
    jint n = jcall(&r, clip, "getItemCount", "()I").i;
    jobject item = n > 0 ? jcall(&r, clip, "getItemAt", "(I)Landroid/content/ClipData$Item;", (jint)0).l
                         : NULL;
    /* coerceToText: also turns a copied link or intent into text */
    jobject cs = jcall(&r, item, "coerceToText",
                       "(Landroid/content/Context;)Ljava/lang/CharSequence;", act).l;
    jstring s = jcall(&r, cs, "toString", "()Ljava/lang/String;").l;
    char *ret = s ? cstr(env, s) : NULL;
    end(env);
    return ret;
}

/* the activity for action and uri; none for it is ActivityNotFoundException */
static void start_activity(jrun *r, jobject from, const char *action, jobject uri)
{
    jobject intent = jnew(r, "android/content/Intent", "(Ljava/lang/String;Landroid/net/Uri;)V", jtext(r, action), uri);
    jcall(r, from, "startActivity", "(Landroid/content/Intent;)V", intent);
}

int capk_open_url(capk_app *a, const char *url)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jrun r = run(env);
    jobject uri = jstatic(&r, "android/net/Uri", "parse", "(Ljava/lang/String;)Landroid/net/Uri;",
                          jtext(&r, url)).l;
    start_activity(&r, a->activity->clazz, "android.intent.action.VIEW", uri);
    end(env);
    return r.ok ? 0 : -1;
}

int capk_media_scan(capk_app *a, const char *path)
{
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    jrun r = run(env);
    /* the scan runs on a thread of the framework's; no listener, no MIME types (guessed) */
    jstatic(&r, "android/media/MediaScannerConnection", "scanFile",
            "(Landroid/content/Context;[Ljava/lang/String;[Ljava/lang/String;"
            "Landroid/media/MediaScannerConnection$OnScanCompletedListener;)V",
            ctx, jstrings(&r, jtext(&r, path), NULL), NULL, NULL);
    end(env);
    return r.ok ? 0 : -1;
}

int capk_key_char(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_KEY) return 0;
    JNIEnv *env = begin(a);
    if (!env) return 0;
    jrun r = run(env);
    /* KeyCharacterMap.load(deviceId).get(keyCode, metaState), as KeyEvent.getUnicodeChar does */
    jobject map = jstatic(&r, "android/view/KeyCharacterMap", "load", "(I)Landroid/view/KeyCharacterMap;",
                          (jint)AInputEvent_getDeviceId(e)).l;
    jint c = jcall(&r, map, "get", "(II)I", (jint)AKeyEvent_getKeyCode(e),
                   (jint)AKeyEvent_getMetaState(e)).i;
    end(env);
    return r.ok ? c & 0x7fffffff : 0;                   /* without the dead-key bit */
}

/* ------------------------------------------------------------------ the on-screen keyboard */

/* A keyboard types into a text field, and goes by what is in it: it suggests and corrects the
   word at the cursor, and makes out from the word so far which key an inexact tap meant. So
   while the keyboard is up, a hidden EditText has the focus (it is never drawn: NativeActivity
   draws the whole window itself), and it holds the app's text. Every frame, and around every
   input event, the two are brought together: first the app hears what was typed into the field,
   then the field takes over what the app has made of its text. As long as they agree the field
   is left alone: changing it under the keyboard makes that start over, its suggestions gone.
   (NativeActivity has no text field of its own. Without one, keyboards fall back to key events,
   and what has no key, an accented letter or an emoji, is lost.) */
static jobject edit;                     /* global reference */
static ANativeActivity *edit_owner;      /* the activity it was added to */
static capk_app *text_app;
static capk_edit *typing;                /* NULL: the keyboard is hidden, or sends key events */
static char *known;                      /* the field's text as the app knows it; NULL: not set yet */
static int known_cur, known_sel;         /* its cursor and the selection's other end, byte offsets */
static intptr_t text_gen;                /* bumped to cancel the per-frame check */
static int kb_seen;                      /* the keyboard has been seen up since it was shown */

static jobject own_object(jrun *r, jobject ctx, const char *name);
static jobject make_edit(JNIEnv *env, capk_app *a)
{
    jrun r = run(env);
    jobject act = a->activity->clazz;
    jobject e = jnew(&r, "android/widget/EditText", "(Landroid/content/Context;)V", act);
    /* IME_FLAG_NO_FULLSCREEN | IME_FLAG_NO_EXTRACT_UI: in landscape too, the keyboard leaves
       the app in sight, rather than showing this field over all of it */
    jcall(&r, e, "setImeOptions", "(I)V", (jint)(0x02000000 | 0x10000000));
    jobject lp = jnew(&r, "android/view/ViewGroup$LayoutParams", "(II)V", (jint)1, (jint)1);
    jcall(&r, act, "addContentView", "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V",
          e, lp);
    /* out of sight, and no view to a screen reader, which finds the text where the app draws it (access.c) */
    jcall(&r, e, "setTranslationX", "(F)V", -8.0);
    jcall(&r, e, "setImportantForAccessibility", "(I)V", (jint)4);     /* ..._NO_HIDE_DESCENDANTS */
    jcall(&r, e, "setAccessibilityDelegate", "(Landroid/view/View$AccessibilityDelegate;)V", own_object(&r, act, "capk.Access"));
    return r.ok ? J(NewGlobalRef, e) : NULL;
}

/* Java counts a string in UTF-16 units: how many the first n bytes of s are, and back */
static int units(const char *s, int n)
{
    int u = 0;
    for (const char *end = s + n; s < end && *s; ) u += capk_utf8_next(&s) >= 0x10000 ? 2 : 1;
    return u;
}
static int bytes(const char *s, int u)
{
    const char *p = s;
    while (u > 0 && *p) u -= capk_utf8_next(&p) >= 0x10000 ? 2 : 1;
    return (int)(p - s);
}

/* the app hears what the keyboard has changed in the field */
static void take_text(void)
{
    JNIEnv *env = begin(text_app);
    if (!env) return;
    jrun r = run(env);
    jobject ed = jcall(&r, edit, "getText", "()Landroid/text/Editable;").l;
    jstring str = jcall(&r, ed, "toString", "()Ljava/lang/String;").l;
    const char *sel_class = "android/text/Selection";
    jint at = jstatic(&r, sel_class, "getSelectionEnd", "(Ljava/lang/CharSequence;)I", ed).i;
    jint other = jstatic(&r, sel_class, "getSelectionStart", "(Ljava/lang/CharSequence;)I", ed).i;
    char *now = r.ok ? cstr(env, str) : NULL;
    end(env);
    if (!now) return;
    int cur = bytes(now, at), sel = bytes(now, other), same = !strcmp(now, known);
    if (same && cur == known_cur && sel == known_sel) { free(now); return; }

    /* all but what they start and end with in common, in whole characters */
    size_t from = 0, was = strlen(known), is = strlen(now);
    while (known[from] && known[from] == now[from]) from++;
    from = capk_utf8_start(now, from);
    while (was > from && is > from && known[was - 1] == now[is - 1]) { was--; is--; }
    while ((now[is] & 0xc0) == 0x80) { was++; is++; }
    char *typed = strndup(now + from, is - from);
    free(known);
    known = now;
    known_cur = cur;
    known_sel = sel;
    if (typed) capk__edit_typed(text_app, typing, (int)from, (int)was, typed, cur, sel);
    free(typed);
}

/* the field takes over the app's text and cursor, where they are not what it holds */
static void put_text(void)
{
    int len, cur, sel;
    const char *s = capk__edit_text(typing, &len, &cur, &sel);
    int same = known && strlen(known) == (size_t)len && !memcmp(known, s, (size_t)len);
    if (same && cur == known_cur && sel == known_sel) return;
    char *text = strndup(s, (size_t)len);
    JNIEnv *env = text ? begin(text_app) : NULL;
    if (!env) { free(text); return; }
    jrun r = run(env);
    jobject ed = jcall(&r, edit, "getText", "()Landroid/text/Editable;").l;
    if (!same)
        jcall(&r, ed, "replace", "(IILjava/lang/CharSequence;)Landroid/text/Editable;", (jint)0,
              jcall(&r, ed, "length", "()I").i, jstr(env, text));
    jstatic(&r, "android/text/Selection", "setSelection", "(Landroid/text/Spannable;II)V", ed,
            (jint)units(text, sel), (jint)units(text, cur));
    end(env);
    free(known);
    known = text;
    known_cur = cur;
    known_sel = sel;
}

void capk__typed(capk_app *a)
{
    if (!typing || a->activity != edit_owner) return;
    if (known) take_text();
    if (typing) put_text();                         /* what was typed may have hidden the keyboard */
}

/* how far up from the window's bottom the on-screen keyboard reaches, in pixels: 0 while it
   is hidden, -1 if that cannot be read */
static int ime_height(JNIEnv *env, capk_app *a)
{
    jrun r = run(env);
    jobject ins = jcall(&r, decor_view(&r, a), "getRootWindowInsets", "()Landroid/view/WindowInsets;").l;
    /* insets.getInsets(Type.ime()).bottom */
    jint mask = jstatic(&r, "android/view/WindowInsets$Type", "ime", "()I").i;
    jobject in = jcall(&r, ins, "getInsets", "(I)Landroid/graphics/Insets;", mask).l;
    jint h = jget_int(&r, in, "bottom");
    return r.ok ? h : -1;
}

/* Every frame while the keyboard is up: see to what was typed, and follow the keyboard's
   height. The user can close the keyboard without the app hearing of it (BACK goes to the
   keyboard, and so does its own hide button), so once it has been up and is gone, it is down. */
static void on_text_frame(int64_t t, void *gen)
{
    (void)t;
    if ((intptr_t)gen != text_gen) return;          /* cancelled */
    capk_app *a = text_app;
    capk__typed(a);
    if ((intptr_t)gen != text_gen) return;          /* what was typed hid the keyboard */
    JNIEnv *env = begin(a);
    int h = env ? ime_height(env, a) : -1;
    if (env) end(env);
    if (h > 0) kb_seen = 1;
    if (h >= 0 && h != a->keyboard_height) { a->keyboard_height = h; capk_redraw(a); }
    if (h == 0 && kb_seen) {
        LOGI("keyboard: closed by the user");
        capk_keyboard(a, 0, NULL);
        capk_redraw(a);
        return;
    }
    AChoreographer_postFrameCallback64(AChoreographer_getInstance(), on_text_frame, gen);
}

static void text_check(int on)
{
    text_gen++;
    if (!on) return;
    AChoreographer *ch = AChoreographer_getInstance();
    if (ch) AChoreographer_postFrameCallback64(ch, on_text_frame, (void *)text_gen);
}

static void on_lifecycle(int resumed) { text_check(resumed && text_app && text_app->keyboard_up); }

void capk_keyboard(capk_app *a, int show, capk_edit *e)
{
    JNIEnv *env = begin(a);
    if (!env) return;
    int done = 0;
    capk_on_lifecycle(on_lifecycle);
    if (edit && edit_owner != a->activity) { J(DeleteGlobalRef, edit); edit = NULL; }
    if (show && e && !edit) { edit = make_edit(env, a); edit_owner = a->activity; }
    text_app = a;
    typing = show && edit ? e : NULL;
    a->keyboard_up = show;
    if (!show) a->keyboard_height = 0;
    kb_seen = 0;
    text_check(show);

    jrun r = run(env);
    jobject imm = service(&r, a->activity->clazz, "input_method"), decor = decor_view(&r, a);
    if (show) {
        /* the field takes the focus; without one, ask on the root view: newer Android (17 on a
           Pixel 8) serves input there and ignores ANativeActivity_showSoftInput's request */
        if (typing) {
            jrun f = run(env);
            /* TYPE_CLASS_TEXT | TYPE_TEXT_FLAG_MULTI_LINE: enter types "\n"; with
               TYPE_TEXT_VARIATION_URI | TYPE_TEXT_FLAG_NO_SUGGESTIONS (Gboard corrects words in
               spite of the flag alone), or TYPE_TEXT_FLAG_AUTO_CORRECT */
            jcall(&f, edit, "setInputType", "(I)V",
                  (jint)(0x1 | 0x20000 | (e->address ? 0x10 | 0x80000 : 0x8000)));
            free(known);
            known = NULL;
            put_text();
            jcall(&f, edit, "setFocusableInTouchMode", "(Z)V", (jint)1);
            jcall(&f, edit, "requestFocus", "()Z");
        }
        done = jcall(&r, imm, "showSoftInput", "(Landroid/view/View;I)Z", typing ? edit : decor,
                     (jint)0).z && r.ok;
    } else {
        jobject token = jcall(&r, decor, "getWindowToken", "()Landroid/os/IBinder;").l;
        if (token)
            done = jcall(&r, imm, "hideSoftInputFromWindow", "(Landroid/os/IBinder;I)Z", token,
                         (jint)0).z && r.ok;
        if (edit) {
            jrun f = run(env);
            /* clearFocus alone is not enough. The keyboard stays connected to the field, as nothing else takes the
               focus, and a hardware key gives that back to the field: the keyboard then comes up again and types
               where nobody looks. TYPE_NULL ends the connection. */
            jcall(&f, edit, "setInputType", "(I)V", (jint)0);
            jcall(&f, edit, "setFocusable", "(Z)V", (jint)0);
        }
    }
    end(env);
    if (done) return;
    if (show) ANativeActivity_showSoftInput(a->activity, ANATIVEACTIVITY_SHOW_SOFT_INPUT_FORCED);
    else ANativeActivity_hideSoftInput(a->activity, 0);
}

/* ------------------------------------------------------------------ window insets */

/* the system bars' and display cutout's insets, from the window's root WindowInsets; 0 if
   they are known, -1 to keep the guess (no insets yet, or a JNI failure) */
int capk__read_insets(capk_app *a)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jrun r = run(env);
    jobject ins = jcall(&r, decor_view(&r, a), "getRootWindowInsets", "()Landroid/view/WindowInsets;").l;
    /* insets.getInsetsIgnoringVisibility(Type.systemBars() | Type.displayCutout()): the same while
       capk_fullscreen hides the bars */
    const char *type = "android/view/WindowInsets$Type";
    jint bars = jstatic(&r, type, "systemBars", "()I").i;
    jint cut = jstatic(&r, type, "displayCutout", "()I").i;
    jobject in = jcall(&r, ins, "getInsetsIgnoringVisibility", "(I)Landroid/graphics/Insets;", bars | cut).l;
    int left = jget_int(&r, in, "left"), top = jget_int(&r, in, "top");
    int right = jget_int(&r, in, "right"), bottom = jget_int(&r, in, "bottom");
    end(env);
    if (!r.ok) return -1;
    a->safe_left = left; a->safe_top = top; a->safe_right = right; a->safe_bottom = bottom;
    return 0;
}

int capk_fullscreen(capk_app *a, int on)
{
    enum { SHOW_BY_SWIPE = 2 };                 /* BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE */
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jrun r = run(env);
    jobject w = jcall(&r, a->activity->clazz, "getWindow", "()Landroid/view/Window;").l;
    jobject ic = jcall(&r, w, "getInsetsController", "()Landroid/view/WindowInsetsController;").l;
    jint bars = jstatic(&r, "android/view/WindowInsets$Type", "systemBars", "()I").i;
    if (on) jcall(&r, ic, "setSystemBarsBehavior", "(I)V", (jint)SHOW_BY_SWIPE);
    jcall(&r, ic, on ? "hide" : "show", "(I)V", bars);
    end(env);
    return r.ok ? 0 : -1;
}

int capk_orientation(capk_app *a, int how)
{
    static const jint as[] = { -1, 7, 6 };      /* SCREEN_ORIENTATION_UNSPECIFIED, SENSOR_PORTRAIT, SENSOR_LANDSCAPE */
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jrun r = run(env);
    jcall(&r, a->activity->clazz, "setRequestedOrientation", "(I)V", as[how]);
    end(env);
    return r.ok ? 0 : -1;
}

/* getDisplay().getRotation() */
int capk_rotation(capk_app *a)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jrun r = run(env);
    jobject d = jcall(&r, a->activity->clazz, "getDisplay", "()Landroid/view/Display;").l;
    jint rot = jcall(&r, d, "getRotation", "()I").i;
    end(env);
    return r.ok && rot >= 0 && rot <= 3 ? rot * 90 : -1;
}

/* ------------------------------------------------------------------ audio focus */

/* 1 if Android says yes. listener: what hears of other players later, or NULL */
static int focus(jrun *r, jobject ctx, jobject listener, int on)
{
    jobject am = service(r, ctx, "audio");
    jint ok = on ? jcall(r, am, "requestAudioFocus",
                         "(Landroid/media/AudioManager$OnAudioFocusChangeListener;II)I",
                         listener, (jint)3, (jint)1).i              /* STREAM_MUSIC, AUDIOFOCUS_GAIN */
                 : jcall(r, am, "abandonAudioFocus",
                         "(Landroid/media/AudioManager$OnAudioFocusChangeListener;)I", listener).i;
    return r->ok && ok == 1;                                        /* AUDIOFOCUS_REQUEST_GRANTED */
}

int capk_audio_focus(capk_app *a, int on)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jrun r = run(env);
    int ok = focus(&r, a->activity->clazz, NULL, on);
    end(env);
    return ok ? 0 : -1;
}

/* ------------------------------------------------------------------ permissions */

int capk_permission(capk_app *a, const char *name, int ask)
{
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return 0;
    jrun r = run(env);
    /* before Android 13, one permission is for all of them */
    if (sdk < 33 && !strncmp(name, "android.permission.READ_MEDIA_", 30)) name = "android.permission.READ_EXTERNAL_STORAGE";
    jstring s = jtext(&r, name);
    jint state = jcall(&r, ctx, "checkSelfPermission", "(Ljava/lang/String;)I", s).i;
    int granted = r.ok && state == 0;                          /* PERMISSION_GRANTED */
    if (r.ok && !granted && ask && a->activity) {
        /* the answer comes to onRequestPermissionsResult, which NativeActivity ignores: ask
           again with ask 0 when it matters, as after the next onResume. Android 12+ does not
           ask for the exact location alone: the user may allow only the approximate one. Those for
           Bluetooth are one question, if they are asked for together */
        jstring with = !strcmp(name, "android.permission.ACCESS_FINE_LOCATION")
                           ? jtext(&r, "android.permission.ACCESS_COARSE_LOCATION")
                       : !strcmp(name, "android.permission.BLUETOOTH_SCAN")
                           ? jtext(&r, "android.permission.BLUETOOTH_CONNECT") : NULL;
        jcall(&r, a->activity->clazz, "requestPermissions", "([Ljava/lang/String;I)V",
              jstrings(&r, s, with), (jint)1);
    }
    end(env);
    return granted;
}

/* ------------------------------------------------------------------ notifications */

#define PI_FLAGS (0x04000000 | 0x08000000)          /* FLAG_IMMUTABLE | FLAG_UPDATE_CURRENT */

/* new Intent(), with the action (unless NULL), for this app's class `name` */
static jobject intent_for(jrun *r, jobject ctx, const char *action, const char *name)
{
    jobject in = jnew(r, "android/content/Intent", "()V");
    if (action)
        jcall(r, in, "setAction", "(Ljava/lang/String;)Landroid/content/Intent;", jtext(r, action));
    jcall(r, in, "setClassName", "(Landroid/content/Context;Ljava/lang/String;)Landroid/content/Intent;",
          ctx, jtext(r, name));
    return r->ok ? in : NULL;
}

/* get: getActivity, getService or getBroadcast */
static jobject pending(jrun *r, jobject ctx, const char *get, int code, jobject intent)
{
    return jstatic(r, "android/app/PendingIntent", get,
                   "(Landroid/content/Context;ILandroid/content/Intent;I)Landroid/app/PendingIntent;",
                   ctx, (jint)code, intent, (jint)PI_FLAGS).l;
}

/* a PendingIntent that opens the app as its launcher icon does: its task comes to the front,
   or the app starts */
static jobject open_app(jrun *r, jobject ctx)
{
    jobject in = intent_for(r, ctx, "android.intent.action.MAIN", "android.app.NativeActivity");
    jcall(r, in, "addCategory", "(Ljava/lang/String;)Landroid/content/Intent;",
          jtext(r, "android.intent.category.LAUNCHER"));
    /* NEW_TASK | CLEAR_TOP | SINGLE_TOP: the app's activity comes back, however its task began
       (from the launcher or not); only a closed app gets a new one */
    jcall(r, in, "setFlags", "(I)Landroid/content/Intent;", (jint)(0x10000000 | 0x04000000 | 0x20000000));
    return pending(r, ctx, "getActivity", 0, in);
}

/* the two channels: one for what runs, and one that rings like an alarm. The first has the
   default importance but no sound or vibration: a low importance would make its notifications
   "silent", which the lock screen may hide. (A channel's importance is fixed when it is first
   made, hence the id capk.running, not the earlier capk.status.) Its settings are wishes: one
   that fails is logged, and the channel is made all the same. Once in a process is enough. */
static void channel(jrun *r, jobject nm, int alert)
{
    static int made[2];
    if (made[alert != 0]) return;
    jobject ch = jnew(r, "android/app/NotificationChannel",
                      "(Ljava/lang/String;Ljava/lang/CharSequence;I)V",
                      jtext(r, alert ? "capk.alert" : "capk.running"),
                      jtext(r, alert ? "Alerts" : "Running"), (jint)(alert ? 4 : 3));  /* HIGH, DEFAULT */
    if (!r->ok) return;
    jrun o = run(r->env);
    const char *sound = "(Landroid/net/Uri;Landroid/media/AudioAttributes;)V";
    if (alert) {
        /* the alarm sound (or the notification sound, where no alarm sound is set), played as
           an alarm: it sounds in Do Not Disturb's alarms-only mode, at the alarm volume */
        const char *rm = "android/media/RingtoneManager";
        jobject uri = jstatic(&o, rm, "getDefaultUri", "(I)Landroid/net/Uri;", (jint)4).l;   /* ALARM */
        if (!uri) uri = jstatic(&o, rm, "getDefaultUri", "(I)Landroid/net/Uri;", (jint)2).l;
        jobject b = jnew(&o, "android/media/AudioAttributes$Builder", "()V");
        jcall(&o, b, "setUsage", "(I)Landroid/media/AudioAttributes$Builder;", (jint)4);   /* ALARM */
        jcall(&o, b, "setContentType", "(I)Landroid/media/AudioAttributes$Builder;", (jint)4);
        jobject attr = jcall(&o, b, "build", "()Landroid/media/AudioAttributes;").l;
        if (uri) jcall(&o, ch, "setSound", sound, uri, attr);
        o = run(r->env);
        jcall(&o, ch, "enableVibration", "(Z)V", (jboolean)1);
        jcall(&o, ch, "setBypassDnd", "(Z)V", (jboolean)1);     /* if the user allows it in settings */
    } else {
        jcall(&o, ch, "setSound", sound, NULL, NULL);
        jcall(&o, ch, "enableVibration", "(Z)V", (jboolean)0);
        jcall(&o, ch, "setShowBadge", "(Z)V", (jboolean)0);
    }
    o = run(r->env);
    jcall(&o, ch, "setLockscreenVisibility", "(I)V", (jint)1);    /* VISIBILITY_PUBLIC */
    jcall(r, nm, "createNotificationChannel", "(Landroid/app/NotificationChannel;)V", ch);
    made[alert != 0] = r->ok;
}

/* a canvas as a Bitmap */
static jobject bitmap_of(jrun *r, const capk_canvas *c)
{
    if (!r->ok) return NULL;
    JNIEnv *env = r->env;
    jint n = c->w * c->h;
    jint *argb = malloc((size_t)n * sizeof *argb);
    jintArray arr = argb ? J(NewIntArray, n) : NULL;
    if (!arr) { free(argb); failed(r, "NewIntArray"); r->ok = 0; return NULL; }
    for (int y = 0; y < c->h; y++)
        for (int x = 0; x < c->w; x++) {
            uint32_t p = c->px[y * c->stride + x];                    /* 0xAABBGGRR */
            argb[y * c->w + x] = (jint)((p & 0xff00ff00u) | (p & 0xff) << 16 | (p >> 16 & 0xff));
        }
    J(SetIntArrayRegion, arr, 0, n, argb);
    free(argb);
    jobject config = jstatic_field(r, "android/graphics/Bitmap$Config", "ARGB_8888",
                                   "Landroid/graphics/Bitmap$Config;").l;
    return jstatic(r, "android/graphics/Bitmap", "createBitmap",
                   "([IIILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;",
                   arr, (jint)c->w, (jint)c->h, config).l;
}

/* a canvas as an Icon (of a notification's small one only the alpha counts); NULL: the launcher icon */
static jobject icon_of(jrun *r, jobject ctx, const capk_canvas *c)
{
    const char *icon = "android/graphics/drawable/Icon";
    if (c) return jstatic(r, icon, "createWithBitmap", "(Landroid/graphics/Bitmap;)Landroid/graphics/drawable/Icon;",
                          bitmap_of(r, c)).l;
    jobject ai = jcall(r, ctx, "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;").l;
    jint res = jget_int(r, ai, "icon");
    return jstatic(r, icon, "createWithResource",
                   "(Landroid/content/Context;I)Landroid/graphics/drawable/Icon;", ctx, res).l;
}

/* a CLOCK_BOOTTIME time as wall-clock milliseconds, which notifications take */
static jlong wall_ms(int64_t boot)
{
    struct timespec w;
    clock_gettime(CLOCK_REALTIME, &w);
    return (jlong)((int64_t)w.tv_sec * 1000 + w.tv_nsec / 1000000 + (boot - capk_boot_ns()) / 1000000);
}

/* the Notification that n describes, its channel made */
static jobject notice(jrun *r, jobject ctx, const capk_notice *n)
{
    jobject nm = service(r, ctx, "notification");
    jstring title = jtext(r, n->title ? n->title : "");
    jstring text = n->text ? jtext(r, n->text) : NULL;
    jobject icon = icon_of(r, ctx, n->icon), open = open_app(r, ctx);
    channel(r, nm, n->alert);
    jobject b = jnew(r, "android/app/Notification$Builder",
                     "(Landroid/content/Context;Ljava/lang/String;)V",
                     ctx, jtext(r, n->alert ? "capk.alert" : "capk.running"));
#define B(name, sig, ...) jcall(r, b, name, "(" sig ")Landroid/app/Notification$Builder;", __VA_ARGS__)
    B("setSmallIcon", "Landroid/graphics/drawable/Icon;", icon);
    B("setContentTitle", "Ljava/lang/CharSequence;", title);
    if (text) B("setContentText", "Ljava/lang/CharSequence;", text);
    B("setContentIntent", "Landroid/app/PendingIntent;", open);
    B("setVisibility", "I", (jint)1);           /* VISIBILITY_PUBLIC: all of it on the lock screen */
    B("setShowWhen", "Z", (jboolean)(n->clock != 0));
    if (n->clock) {
        B("setWhen", "J", wall_ms(n->clock));
        B("setUsesChronometer", "Z", (jboolean)1);
        B("setChronometerCountDown", "Z", (jboolean)n->countdown);
    }
    if (n->timeout > 0) B("setTimeoutAfter", "J", (jlong)n->timeout * 1000);
    if (n->alert) {
        B("setCategory", "Ljava/lang/String;", jtext(r, "alarm"));
        B("setFullScreenIntent", "Landroid/app/PendingIntent;Z", open, (jboolean)1);
        B("setAutoCancel", "Z", (jboolean)1);
    } else {
        B("setOngoing", "Z", (jboolean)1);
        B("setOnlyAlertOnce", "Z", (jboolean)1);
        /* Android 16+: ask for a status bar chip, as the Clock app's timers have (it needs
           <uses-permission android:name="android.permission.POST_PROMOTED_NOTIFICATIONS"/>) */
        if (sdk >= 36) B("setRequestPromotedOngoing", "Z", (jboolean)1);
    }
    B("setForegroundServiceBehavior", "I", (jint)1);        /* a service's shows at once, not after 10 s */
#undef B
    jobject note = jcall(r, b, "build", "()Landroid/app/Notification;").l;
    if (n->alert)                       /* FLAG_INSISTENT: the sound repeats until it is seen */
        jset_int(r, note, "flags", jget_int(r, note, "flags") | 4);
    return note;
}

int capk_notify(capk_app *a, int id, const capk_notice *n)
{
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    jrun r = run(env);
    jobject note = notice(&r, ctx, n);
    jcall(&r, service(&r, ctx, "notification"), "notify", "(ILandroid/app/Notification;)V", (jint)id, note);
    end(env);
    return r.ok ? 0 : -1;
}

void capk_notify_cancel(capk_app *a, int id)
{
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return;
    jrun r = run(env);
    jcall(&r, service(&r, ctx, "notification"), "cancel", "(I)V", (jint)id);
    end(env);
}

/* ------------------------------------------------------------------ playing in the background */

/* Three classes that tools/mkdex.c writes call back here, by way of runtime/play.c: capk.Play,
   the foreground service that keeps Android from freezing or killing the process; capk.Keys,
   which the media session and the audio focus call; capk.Noisy, which hears of headphones being
   unplugged. All of it is on the main thread. The service comes a moment after it is asked for,
   with onStartCommand, and must then become a foreground one, whatever happened meanwhile. */
#define PLAY_SERVICE "capk.Play"
#define PLAY_NOTE 0x6b70                /* its notification's id; an app's own are small numbers */
#define PLAY_IDLE (10 * 60 * 1000)      /* held for so long, it is over */

static struct {
    capk_app *app;
    capk_media_fn *fn;
    jobject session, keys, noisy, lock, service;        /* global references; session NULL: it is off */
    jobject song, icon;                 /* also global: a MediaMetadata and an Icon, the last song's */
    int asked;                          /* for the service, which is not there yet */
    int playing;
    int held;                           /* by a call, say: it goes on after that */
    int quiet;                          /* CAPK_QUIET was sent */
    char *title, *artist;
    capk_timer idle;
} media;

static void drop(JNIEnv *env, jobject *o)
{
    if (*o) J(DeleteGlobalRef, *o);
    *o = NULL;
}
static jobject keep(jrun *r, jobject o)
{
    return r->ok && o ? (*r->env)->NewGlobalRef(r->env, o) : NULL;
}

/* new capk.NAME(): FindClass does not see an app's own classes from a looper's callback */
static jobject own_object(jrun *r, jobject ctx, const char *name)
{
    JNIEnv *env = r->env;
    jobject loader = jcall(r, ctx, "getClassLoader", "()Ljava/lang/ClassLoader;").l;
    jclass c = jcall(r, loader, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;", jtext(r, name)).l;
    if (!r->ok || !c) { LOGE("no class %s: is PLAY, LOCATION or BLE in the Makefile?", name); r->ok = 0; return NULL; }
    jmethodID m = J(GetMethodID, c, "<init>", "()V");
    jobject o = failed(r, name) ? NULL : J(NewObject, c, m);
    return failed(r, name) ? NULL : o;
}

/* the processor stays awake with the screen off, as long as *lock is there */
static void stay_awake(jrun *r, jobject ctx, jobject *lock, int on, const char *tag)
{
    if (on && !*lock) {
        *lock = keep(r, jcall(r, service(r, ctx, "power"), "newWakeLock",
                              "(ILjava/lang/String;)Landroid/os/PowerManager$WakeLock;",
                              (jint)1, jtext(r, tag)).l);                       /* PARTIAL_WAKE_LOCK */
        jcall(r, *lock, "acquire", "()V");
    } else if (!on && *lock) {
        jcall(r, *lock, "release", "()V");
        drop(r->env, lock);
    }
}

/* 0: refused, as it is if the app is in the background */
static int start_service(jrun *r, jobject ctx, const char *name)
{
    jcall(r, ctx, "startForegroundService", "(Landroid/content/Intent;)Landroid/content/ComponentName;",
          intent_for(r, ctx, NULL, name));
    return r->ok;
}
static void end_service(jrun *r, jobject *service)
{
    jcall(r, *service, "stopForeground", "(I)V", (jint)1);                      /* STOP_FOREGROUND_REMOVE */
    jcall(r, *service, "stopSelf", "()V");
    drop(r->env, service);
}

/* what a button of the notification sends: the service gets it in onStartCommand */
static jobject media_intent(jrun *r, jobject ctx, const char *action)
{
    return pending(r, ctx, "getService", 0, intent_for(r, ctx, action, PLAY_SERVICE));
}

/* The notification. From Android 13 on its buttons are the session's actions, and those here are
   for older ones. */
static jobject media_note(jrun *r, jobject ctx)
{
    JNIEnv *env = r->env;
    channel(r, service(r, ctx, "notification"), 0);
    jobject b = jnew(r, "android/app/Notification$Builder", "(Landroid/content/Context;Ljava/lang/String;)V",
                     ctx, jtext(r, "capk.running"));
#define B(name, sig, ...) jcall(r, b, name, "(" sig ")Landroid/app/Notification$Builder;", __VA_ARGS__)
    B("setSmallIcon", "Landroid/graphics/drawable/Icon;", media.icon ? media.icon : icon_of(r, ctx, NULL));
    B("setContentTitle", "Ljava/lang/CharSequence;", jtext(r, media.title ? media.title : ""));
    B("setContentText", "Ljava/lang/CharSequence;", jtext(r, media.artist ? media.artist : ""));
    B("setContentIntent", "Landroid/app/PendingIntent;", open_app(r, ctx));
    B("setDeleteIntent", "Landroid/app/PendingIntent;", media_intent(r, ctx, "stop"));
    B("setVisibility", "I", (jint)1);           /* VISIBILITY_PUBLIC */
    B("setShowWhen", "Z", (jboolean)0);
    B("setOnlyAlertOnce", "Z", (jboolean)1);
    B("setOngoing", "Z", (jboolean)media.playing);
    const char *const buttons[3] = { "previous", media.playing ? "pause" : "play", "next" };
    const char *const names[3] = { "Previous", media.playing ? "Pause" : "Play", "Next" };
    jobject res = jstatic(r, "android/content/res/Resources", "getSystem", "()Landroid/content/res/Resources;").l;
    for (int i = 0; i < 3; i++) {
        char icon[32];
        snprintf(icon, sizeof icon, "ic_media_%s", buttons[i]);
        jint id = jcall(r, res, "getIdentifier", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)I",
                        jtext(r, icon), jtext(r, "drawable"), jtext(r, "android")).i;
        jobject ab = jnew(r, "android/app/Notification$Action$Builder",
                          "(Landroid/graphics/drawable/Icon;Ljava/lang/CharSequence;Landroid/app/PendingIntent;)V",
                          jstatic(r, "android/graphics/drawable/Icon", "createWithResource",
                                  "(Ljava/lang/String;I)Landroid/graphics/drawable/Icon;", jtext(r, "android"), id).l,
                          jtext(r, names[i]), media_intent(r, ctx, buttons[i]));
        B("addAction", "Landroid/app/Notification$Action;",
          jcall(r, ab, "build", "()Landroid/app/Notification$Action;").l);
    }
    if (media.session && r->ok) {
        static const jint all[3] = { 0, 1, 2 };
        jintArray compact = J(NewIntArray, 3);
        if (failed(r, "NewIntArray")) return NULL;
        J(SetIntArrayRegion, compact, 0, 3, all);
        jobject style = jnew(r, "android/app/Notification$MediaStyle", "()V");
        jcall(r, style, "setMediaSession", "(Landroid/media/session/MediaSession$Token;)Landroid/app/Notification$MediaStyle;",
              jcall(r, media.session, "getSessionToken", "()Landroid/media/session/MediaSession$Token;").l);
        jcall(r, style, "setShowActionsInCompactView", "([I)Landroid/app/Notification$MediaStyle;", compact);
        B("setStyle", "Landroid/app/Notification$Style;", style);
    }
#undef B
    return jcall(r, b, "build", "()Landroid/app/Notification;").l;
}

static void show_note(jrun *r, jobject ctx)
{
    if (media.service)
        jcall(r, media.service, "startForeground", "(ILandroid/app/Notification;I)V", (jint)PLAY_NOTE,
              media_note(r, ctx), (jint)2);             /* FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK */
}

static int media_open(jrun *r, jobject ctx)
{
    if (media.session) return 0;
    media.keys = keep(r, own_object(r, ctx, "capk.Keys"));
    jobject s = jnew(r, "android/media/session/MediaSession", "(Landroid/content/Context;Ljava/lang/String;)V",
                     ctx, jtext(r, "capk"));
    jcall(r, s, "setCallback", "(Landroid/media/session/MediaSession$Callback;)V", media.keys);
    jcall(r, s, "setSessionActivity", "(Landroid/app/PendingIntent;)V", open_app(r, ctx));
    if (media.song) jcall(r, s, "setMetadata", "(Landroid/media/MediaMetadata;)V", media.song);
    jcall(r, s, "setActive", "(Z)V", (jboolean)1);
    media.session = keep(r, s);
    return media.session ? 0 : -1;
}

/* what is there only while it plays: the processor stays awake with the screen off, and
   unplugged headphones hold it */
static void media_awake(jrun *r, jobject ctx, int on)
{
    stay_awake(r, ctx, &media.lock, on, "capk:media");
    if (on && !media.noisy) {
        media.noisy = keep(r, own_object(r, ctx, "capk.Noisy"));
        jobject f = jnew(r, "android/content/IntentFilter", "(Ljava/lang/String;)V",
                         jtext(r, "android.media.AUDIO_BECOMING_NOISY"));
        jcall(r, ctx, "registerReceiver",
              "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)Landroid/content/Intent;",
              media.noisy, f);
    } else if (!on && media.noisy) {
        jcall(r, ctx, "unregisterReceiver", "(Landroid/content/BroadcastReceiver;)V", media.noisy);
        drop(r->env, &media.noisy);
    }
}

static void media_quiet(int on)
{
    if (media.quiet == on) return;
    media.quiet = on;
    if (media.fn) media.fn(media.app, CAPK_QUIET, on);
}

static void on_idle(void *data)
{
    (void)data;
    LOGI("media: held for long");
    capk_media_stop(media.app);
}

void capk_media_song(capk_app *a, const capk_song *s)
{
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return;
    jrun r = run(env);
    const char *const text[3] = { s->title, s->artist, s->album };
    static const char *const key[3] = { "android.media.metadata.TITLE", "android.media.metadata.ARTIST",
                                        "android.media.metadata.ALBUM" };
    jobject b = jnew(&r, "android/media/MediaMetadata$Builder", "()V");
    for (int i = 0; i < 3; i++)
        if (text[i]) jcall(&r, b, "putString", "(Ljava/lang/String;Ljava/lang/String;)Landroid/media/MediaMetadata$Builder;",
                           jtext(&r, key[i]), jtext(&r, text[i]));
    if (s->length) jcall(&r, b, "putLong", "(Ljava/lang/String;J)Landroid/media/MediaMetadata$Builder;",
                         jtext(&r, "android.media.metadata.DURATION"), (jlong)s->length);
    if (s->cover) jcall(&r, b, "putBitmap", "(Ljava/lang/String;Landroid/graphics/Bitmap;)Landroid/media/MediaMetadata$Builder;",
                        jtext(&r, "android.media.metadata.ART"), bitmap_of(&r, s->cover));
    drop(env, &media.song);                     /* kept also for a session that starts later */
    media.song = keep(&r, jcall(&r, b, "build", "()Landroid/media/MediaMetadata;").l);
    drop(env, &media.icon);
    media.icon = keep(&r, icon_of(&r, ctx, s->icon));
    free(media.title);
    free(media.artist);
    media.title = s->title ? strdup(s->title) : NULL;
    media.artist = s->artist ? strdup(s->artist) : NULL;
    if (media.session) {
        jcall(&r, media.session, "setMetadata", "(Landroid/media/MediaMetadata;)V", media.song);
        show_note(&r, ctx);
    }
    end(env);
}

int capk_media(capk_app *a, int playing, int64_t ms, capk_media_fn *fn)
{
    if (!playing && !media.session) return 0;
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    jrun r = run(env);
    int was = media.playing;
    playing = playing != 0;
    media.app = a;
    media.fn = fn;
    int ok = !media_open(&r, ctx);
    if (ok && playing && !was && !focus(&r, ctx, media.keys, 1)) { LOGI("media: no audio focus"); ok = 0; }
    if (ok && playing && !media.service && !media.asked) media.asked = ok = start_service(&r, ctx, PLAY_SERVICE);
    if (!ok) playing = 0;
    r = run(env);                                       /* the rest also after a failure */
    media.playing = playing;
    if (playing) media.held = 0;
    else media_quiet(0);                                /* nobody says so any more */
    if (!playing && media.session && !media.held) focus(&r, ctx, media.keys, 0);
    media_awake(&r, ctx, playing);
    if (media.session) {
        /* Android counts the time on from here; ACTION_STOP 1, PAUSE 2, PLAY 4, SKIP_TO_PREVIOUS 16,
           SKIP_TO_NEXT 32, SEEK_TO 256, PLAY_PAUSE 512 */
        jobject b = jnew(&r, "android/media/session/PlaybackState$Builder", "()V");
        jcall(&r, b, "setActions", "(J)Landroid/media/session/PlaybackState$Builder;", (jlong)(1 | 2 | 4 | 16 | 32 | 256 | 512));
        jcall(&r, b, "setState", "(IJF)Landroid/media/session/PlaybackState$Builder;",
              (jint)(playing ? 3 : 2), (jlong)ms, playing ? 1.0 : 0.0);         /* STATE_PLAYING, STATE_PAUSED */
        jcall(&r, media.session, "setPlaybackState", "(Landroid/media/session/PlaybackState;)V",
              jcall(&r, b, "build", "()Landroid/media/session/PlaybackState;").l);
        if (playing != was) show_note(&r, ctx);
    }
    if (media.service || media.asked) capk__background = 1;
    if (playing) capk_timer_stop(&media.idle);
    else if (was || !ok) capk_timer_start(&media.idle, PLAY_IDLE, on_idle, NULL);
    end(env);
    return ok ? 0 : -1;
}

void capk_media_stop(capk_app *a)
{
    if (!media.session) return;
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return;
    jrun r = run(env);
    LOGI("media: over");
    capk_timer_stop(&media.idle);
    media.playing = media.held = 0;
    capk__background = 0;
    focus(&r, ctx, media.keys, 0);
    media_awake(&r, ctx, 0);
    r = run(env);
    jcall(&r, media.session, "release", "()V");
    drop(env, &media.session);
    drop(env, &media.keys);
    if (media.service) end_service(&r, &media.service);         /* else it stops when it comes */
    end(env);
}

void capk__media_event(int what, int64_t arg)
{
    if (media.session && media.fn) media.fn(media.app, what, arg);
}

/* someone else plays (AudioManager.AUDIOFOCUS_*) */
void capk__media_focus(int change)
{
    LOGI("media: audio focus %d", change);
    if (change == 1) {                                  /* GAIN: it is ours again */
        media_quiet(0);
        if (media.held) capk__media_event(CAPK_PLAY, 0);
    } else if (change == -3) {                          /* LOSS_TRANSIENT_CAN_DUCK */
        media_quiet(1);
    } else if (media.playing) {                         /* LOSS_TRANSIENT, or LOSS: for good */
        media.held = change == -2;
        capk__media_event(CAPK_PAUSE, 0);
    }
}

/* the service has started, or a button of the notification was pressed */
void capk__media_service(void *jnienv, void *service_object, void *intent)
{
    JNIEnv *env = jnienv;
    jrun r = run(env);
    if (!media.service) media.service = J(NewGlobalRef, service_object);
    media.asked = 0;
    show_note(&r, service_object);
    if (!media.session) {                               /* it was over before this came */
        r = run(env);
        end_service(&r, &media.service);
        return;
    }
    jstring js = intent ? jcall(&r, intent, "getAction", "()Ljava/lang/String;").l : NULL;
    char *action = js ? cstr(env, js) : NULL;
    if (!action) return;
    static const struct { const char *name; int what; } actions[] = {
        { "play", CAPK_PLAY }, { "pause", CAPK_PAUSE }, { "next", CAPK_NEXT }, { "previous", CAPK_PREVIOUS } };
    for (size_t i = 0; i < sizeof actions / sizeof *actions; i++)
        if (!strcmp(action, actions[i].name)) capk__media_event(actions[i].what, 0);
    if (!strcmp(action, "stop")) capk__media_stop(0);
    free(action);
}

/* it is to end, from outside; unless_playing: only if it is held */
void capk__media_stop(int unless_playing)
{
    if (!media.session || (unless_playing && media.playing)) return;
    if (media.playing) capk__media_event(CAPK_PAUSE, 0);
    capk_media_stop(media.app);
}

/* ------------------------------------------------------------------ on in the background */

/* What the app does goes on without its activity as long as a foreground service of its own runs, which
   shows a notification. The classes are from tools/mkdex.c; all of it is on the main thread. The caller
   looks at the permission first: without it Android would not let the service into the foreground, and
   would end the app. */
typedef struct {
    const char *service, *tag;          /* its class, and what the log and the wake lock call it */
    int id, type;                       /* the notification's, as PLAY_NOTE; FOREGROUND_SERVICE_TYPE_... */
    int want;                           /* the app wants it */
    int asked;                          /* for the service, which is not there yet */
    int dozes;                          /* the phone may sleep with the screen off */
    jobject object, note, lock;         /* global references */
} behind;
static behind follow = { .service = "capk.Follow", .tag = "location", .id = 0x6b71, .type = 8 };
static behind record = { .service = "capk.Record", .tag = "record", .id = 0x6b72, .type = 128 };
static behind stay = { .service = "capk.Stay", .tag = "app", .id = 0x6b73, .type = 0x40000000 };

static void behind_over(jrun *r, behind *b)
{
    end_service(r, &b->object);
    drop(r->env, &b->note);
}

/* with the notification n, or another one now, or (NULL) no longer: 0 or -1 */
static int go_on(behind *b, capk_app *a, const capk_notice *n)
{
    if (!n && !b->want) return 0;
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    jrun r = run(env);
    int ok = 1, was = b->want;
    if (n) {
        jobject note = keep(&r, notice(&r, ctx, n));
        if ((ok = note != NULL)) { drop(env, &b->note); b->note = note; }
        if (ok && b->object) {
            jcall(&r, service(&r, ctx, "notification"), "notify", "(ILandroid/app/Notification;)V", (jint)b->id, note);
        } else if (ok && !b->asked) {
            b->asked = ok = start_service(&r, ctx, b->service);
        }
        b->want = ok || was;
    } else {
        b->want = 0;
        if (b->object) behind_over(&r, b);              /* else it stops when it comes */
    }
    r = run(env);
    char tag[32];
    snprintf(tag, sizeof tag, "capk:%s", b->tag);
    stay_awake(&r, ctx, &b->lock, b->want && !b->dozes, tag);
    end(env);
    if (was != b->want) LOGI("%s: %s", b->tag, b->want ? "also in the background" : "only on the screen");
    return ok ? 0 : -1;
}

/* the service has started: it goes into the foreground */
static void service_came(behind *b, void *jnienv, void *service_object)
{
    JNIEnv *env = jnienv;
    jrun r = run(env);
    if (!b->object) b->object = J(NewGlobalRef, service_object);
    b->asked = 0;
    if (!b->note) return;                               /* a second start of one that is over */
    jcall(&r, b->object, "startForeground", "(ILandroid/app/Notification;I)V", (jint)b->id, b->note, (jint)b->type);
    if (!b->want) { r = run(env); behind_over(&r, b); } /* it was over before this came */
}

int capk_record_background(capk_app *a, const capk_notice *n)
{
    if (n && !capk_permission(a, "android.permission.RECORD_AUDIO", 0)) return -1;
    int r = go_on(&record, a, n);
    capk__recording = record.want;
    return r;
}

void capk__record_service(void *jnienv, void *service_object) { service_came(&record, jnienv, service_object); }

int capk_background(capk_app *a, const capk_notice *n, int awake)
{
    stay.dozes = !awake;
    return go_on(&stay, a, n);
}

void capk__stay_service(void *jnienv, void *service_object) { service_came(&stay, jnienv, service_object); }

/* ------------------------------------------------------------------ where the phone is */

/* Three more classes of tools/mkdex.c, by way of runtime/location.c: capk.Place, which hears from the
   GPS; capk.Sky, which hears of its satellites; and capk.Follow, the foreground service without which
   Android tells a place only to an app on the screen. All of it is on the main thread. */
#define FINE "android.permission.ACCESS_FINE_LOCATION"

static struct {
    capk_app *app;
    capk_location_fn *fn;               /* NULL: not started */
    int period, resumed;
    jobject place, sky;                 /* global references, while the GPS is on for this app */
    int on, seen, used;                 /* as capk_location_status tells them */
} here;

/* the GPS on, or off, as it is wanted now */
static void location_apply(void)
{
    int want = here.fn && (here.resumed || follow.want);
    if (want == (here.place != NULL) || (want && !capk_permission(here.app, FINE, 0))) return;
    jobject ctx;
    JNIEnv *env = begin_ctx(here.app, &ctx);
    if (!env) return;
    jrun r = run(env);
    jobject lm = service(&r, ctx, "location");
    if (want) {
        jobject place = own_object(&r, ctx, "capk.Place"), sky = own_object(&r, ctx, "capk.Sky");
        here.on = jcall(&r, lm, "isProviderEnabled", "(Ljava/lang/String;)Z", jtext(&r, "gps")).z;
        here.seen = here.used = 0;
        jcall(&r, lm, "requestLocationUpdates",
              "(Ljava/lang/String;JFLandroid/location/LocationListener;Landroid/os/Looper;)V",
              jtext(&r, "gps"), (jlong)here.period, 0.0, place, NULL);       /* NULL: this thread's looper */
        here.place = keep(&r, place);
        jcall(&r, lm, "registerGnssStatusCallback", "(Landroid/location/GnssStatus$Callback;Landroid/os/Handler;)Z", sky, NULL);
        here.sky = keep(&r, sky);
    } else {
        jcall(&r, lm, "removeUpdates", "(Landroid/location/LocationListener;)V", here.place);
        r = run(env);
        if (here.sky) jcall(&r, service(&r, ctx, "location"), "unregisterGnssStatusCallback",
                            "(Landroid/location/GnssStatus$Callback;)V", here.sky);
        drop(env, &here.place);
        drop(env, &here.sky);
    }
    LOGI("location: %s", here.place ? "on" : "off");
    end(env);
}

static void location_life(int resumed)
{
    here.resumed = resumed;
    location_apply();
}

int capk_location_start(capk_app *a, int period_ms, capk_location_fn *fn)
{
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    jrun r = run(env);
    int has = jcall(&r, service(&r, ctx, "location"), "hasProvider", "(Ljava/lang/String;)Z", jtext(&r, "gps")).z;
    end(env);
    if (!r.ok || !has) { LOGI("location: no GPS"); return -1; }
    if (here.place && here.period != period_ms) { here.fn = NULL; location_apply(); }
    here.app = a;
    here.period = period_ms;
    here.fn = fn;
    here.resumed = a->resumed;
    capk_on_lifecycle(location_life);
    location_apply();
    return 0;
}

void capk_location_stop(capk_app *a)
{
    capk_location_background(a, NULL);
    here.fn = NULL;
    location_apply();
}

int capk_location_status(int *seen, int *used)
{
    if (seen) *seen = here.seen;
    if (used) *used = here.used;
    return !here.place ? -1 : here.on;
}

int capk_location_background(capk_app *a, const capk_notice *n)
{
    if (!n && !follow.want) return 0;
    if (n && (!here.fn || !capk_permission(a, FINE, 0))) return -1;
    int r = go_on(&follow, a, n);
    location_apply();
    return r;
}

void capk__location_service(void *jnienv, void *service_object) { service_came(&follow, jnienv, service_object); }

/* a Location's place */
static capk_place place_of(jrun *run_, jobject l)
{
    jrun r = *run_;
    capk_place p = { .accuracy = NAN, .altitude = NAN, .speed = NAN, .bearing = NAN };
    p.lat = jcall(&r, l, "getLatitude", "()D").d;
    p.lon = jcall(&r, l, "getLongitude", "()D").d;
    p.ms = jcall(&r, l, "getTime", "()J").j;
    p.ns = jcall(&r, l, "getElapsedRealtimeNanos", "()J").j;
    if (jcall(&r, l, "hasAccuracy", "()Z").z) p.accuracy = jcall(&r, l, "getAccuracy", "()F").f;
    if (jcall(&r, l, "hasSpeed", "()Z").z) p.speed = jcall(&r, l, "getSpeed", "()F").f;
    if (jcall(&r, l, "hasBearing", "()Z").z) p.bearing = jcall(&r, l, "getBearing", "()F").f;
    if (sdk >= 34 && jcall(&r, l, "hasMslAltitude", "()Z").z)
        p.altitude = (float)jcall(&r, l, "getMslAltitudeMeters", "()D").d;
    else if (jcall(&r, l, "hasAltitude", "()Z").z) p.altitude = (float)jcall(&r, l, "getAltitude", "()D").d;
    *run_ = r;
    return p;
}

/* the one that capk_location_once waits for */
static struct {
    capk_app *app;
    capk_location_fn *fn;               /* NULL: none */
    jobject place;                      /* a global reference: the listener, a capk.Place */
    capk_place found;
    capk_timer late;
} once;

static void once_end(const capk_place *p)
{
    capk_location_fn *fn = once.fn;
    jobject ctx;
    JNIEnv *env = begin_ctx(once.app, &ctx);
    once.fn = NULL;
    capk_timer_stop(&once.late);
    if (env) {
        jrun r = run(env);
        if (once.place) jcall(&r, service(&r, ctx, "location"), "removeUpdates", "(Landroid/location/LocationListener;)V", once.place);
        drop(env, &once.place);
        end(env);
    }
    LOGI("location: %s", p ? "found, about" : "not found");
    if (fn) fn(once.app, p);
}
static void once_late(void *data) { (void)data; if (once.fn) once_end(NULL); }
static void once_known(void *data) { (void)data; if (once.fn) once_end(&once.found); }

int capk_location_once(capk_app *a, capk_location_fn *fn)
{
    static const char *const providers[] = { "fused", "network", "gps" };
    if (once.fn) { once.fn = fn; return 0; }
    if (!capk_permission(a, "android.permission.ACCESS_COARSE_LOCATION", 0)) return -1;
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    jrun r = run(env);
    jobject lm = service(&r, ctx, "location");
    const char *by = NULL;
    for (int i = 0; i < 3 && !by && r.ok; i++)
        if (jcall(&r, lm, "hasProvider", "(Ljava/lang/String;)Z", jtext(&r, providers[i])).z
            && jcall(&r, lm, "isProviderEnabled", "(Ljava/lang/String;)Z", jtext(&r, providers[i])).z) by = providers[i];
    int known = 0;
    if (by) {
        jobject l = jcall(&r, lm, "getLastKnownLocation", "(Ljava/lang/String;)Landroid/location/Location;", jtext(&r, by)).l;
        if (l) once.found = place_of(&r, l);
        known = l && r.ok && capk_boot_ns() - once.found.ns < (int64_t)600 * 1000000000;    /* ten minutes */
        if (!known) {
            jobject place = own_object(&r, ctx, "capk.Place");
            jcall(&r, lm, "requestLocationUpdates", "(Ljava/lang/String;JFLandroid/location/LocationListener;Landroid/os/Looper;)V",
                  jtext(&r, by), (jlong)1000, 0.0, place, NULL);
            once.place = keep(&r, place);
        }
    }
    end(env);
    if (!by || !r.ok) return -1;
    once.app = a;
    once.fn = fn;
    if (known) capk_post(once_known, NULL);
    else capk_timer_start(&once.late, 30000, once_late, NULL);
    return 0;
}

void capk__location_place(void *jnienv, void *location)
{
    jrun r = run(jnienv);
    capk_place p = place_of(&r, location);
    if (!r.ok) return;
    if (here.fn) here.fn(here.app, &p);
    if (once.fn && once.place) once_end(&p);
}

void capk__location_sky(void *jnienv, void *status)
{
    jrun r = run(jnienv);
    jint n = jcall(&r, status, "getSatelliteCount", "()I").i;
    int used = 0;
    for (jint i = 0; i < n; i++) used += jcall(&r, status, "usedInFix", "(I)Z", i).z;
    if (!r.ok || (n == here.seen && used == here.used)) return;
    here.seen = n;
    here.used = used;
    if (here.fn) here.fn(here.app, NULL);
}

void capk__location_on(int on)
{
    LOGI("location: switched %s", on ? "on" : "off");
    here.on = on;
    if (!on) here.seen = here.used = 0;
    if (here.fn) here.fn(here.app, NULL);
}

/* ------------------------------------------------------------------ Bluetooth LE */

/* Three classes of tools/mkdex.c, by way of runtime/ble.c: capk.Near hears of the devices around,
   capk.Link of the one that is connected, capk.Radio of Bluetooth switched on or off. The first and the
   last are called on the main thread by themselves, the second through a Handler. */
#define BLE_SCAN "android.permission.BLUETOOTH_SCAN"
#define BLE_CONNECT "android.permission.BLUETOOTH_CONNECT"
enum { BLE_VALUES = 256, BLE_QUEUE = 512 };
enum { ASK_READ, ASK_LISTEN, ASK_DEAF };

static struct {
    capk_app *app;
    capk_ble_scan_fn *fn;               /* NULL: not started */
    int resumed, on, failed;            /* on: Bluetooth itself */
    jobject near, radio;                /* global references; near while it scans */
    int64_t starts[4];                  /* the last ones, the oldest at next */
    int next;
    capk_timer again;
} ble;

static struct {
    capk_ble_fn *fn;
    jobject gatt, value[BLE_VALUES];    /* global references; gatt NULL: nothing is connected */
    capk_ble_value about[BLE_VALUES];
    int n;
    /* Android does one thing at a time: a value's number times 4, plus one of these */
    short ask[BLE_QUEUE];
    int nask, busy, now;                /* now: the one that busy is about */
    capk_timer away;
} ble_link;

static jobject ble_adapter(jrun *r, jobject ctx)
{
    return jcall(r, service(r, ctx, "bluetooth"), "getAdapter", "()Landroid/bluetooth/BluetoothAdapter;").l;
}

/* s, a Java string that may be NULL, into d */
static void ble_text(jrun *r, jstring s, char *d, size_t size)
{
    char *t = r->ok && s ? cstr(r->env, s) : NULL;
    snprintf(d, size, "%s", t ? t : "");
    free(t);
}

static void ble_paired(jrun *r, jobject adapter)
{
    JNIEnv *env = r->env;
    jobject set = jcall(r, adapter, "getBondedDevices", "()Ljava/util/Set;").l;
    jobjectArray all = jcall(r, set, "toArray", "()[Ljava/lang/Object;").l;
    jsize n = r->ok && all ? J(GetArrayLength, all) : 0;
    for (jsize i = 0; i < n && r->ok && ble.fn; i++) {
        capk_ble_device d = { .paired = 1, .connectable = 1 };
        jobject o = J(GetObjectArrayElement, all, i);
        jint type = jcall(r, o, "getType", "()I").i;
        jstring address = jcall(r, o, "getAddress", "()Ljava/lang/String;").l;
        jstring name = jcall(r, o, "getName", "()Ljava/lang/String;").l;
        ble_text(r, address, d.address, sizeof d.address);
        ble_text(r, name, d.name, sizeof d.name);
        J(DeleteLocalRef, address);
        J(DeleteLocalRef, name);
        J(DeleteLocalRef, o);
        if (r->ok && type != 1) ble.fn(ble.app, &d);            /* DEVICE_TYPE_CLASSIC: no LE */
    }
}

static void ble_tell(void) { if (ble.fn) ble.fn(ble.app, NULL); }
static void ble_apply(void);
static void ble_again(void *data) { (void)data; ble_apply(); }

/* the scan on, or off, as it is wanted now */
static void ble_apply(void)
{
    int want = ble.fn && ble.resumed && !ble_link.gatt;
    capk_timer_stop(&ble.again);
    if (want && !capk_permission(ble.app, BLE_SCAN, 0)) want = 0;
    jobject ctx;
    JNIEnv *env = begin_ctx(ble.app, &ctx);
    if (!env) return;
    jrun r = run(env);
    int before = capk_ble_status();
    jobject adapter = ble_adapter(&r, ctx);
    ble.on = jcall(&r, adapter, "isEnabled", "()Z").z;
    want = want && ble.on;
    if (want && !ble.near) {
        /* Android ignores an app that starts more than 5 scans in 30 s: wait until it does not */
        int64_t now = capk_now_ns(), wait = ble.starts[ble.next] + 31000000000 - now;
        if (ble.starts[ble.next] && wait > 0) {
            capk_timer_start(&ble.again, (int)(wait / 1000000) + 1, ble_again, NULL);
        } else {
            if (capk_permission(ble.app, BLE_CONNECT, 0)) ble_paired(&r, adapter);
            r = run(env);
            jobject scanner = jcall(&r, adapter, "getBluetoothLeScanner", "()Landroid/bluetooth/le/BluetoothLeScanner;").l;
            jobject b = jnew(&r, "android/bluetooth/le/ScanSettings$Builder", "()V");
            jcall(&r, b, "setScanMode", "(I)Landroid/bluetooth/le/ScanSettings$Builder;", (jint)2);      /* LOW_LATENCY */
            jcall(&r, b, "setLegacy", "(Z)Landroid/bluetooth/le/ScanSettings$Builder;", (jint)0);        /* the long ones too */
            jobject set = jcall(&r, b, "build", "()Landroid/bluetooth/le/ScanSettings;").l;
            jobject near = own_object(&r, ctx, "capk.Near");
            jcall(&r, scanner, "startScan", "(Ljava/util/List;Landroid/bluetooth/le/ScanSettings;Landroid/bluetooth/le/ScanCallback;)V",
                  NULL, set, near);
            ble.near = keep(&r, near);
            ble.failed = !ble.near;
            ble.starts[ble.next] = now;
            ble.next = (ble.next + 1) % 4;
            LOGI("bluetooth: %s", ble.near ? "scanning" : "no scan");
        }
    } else if (!want && ble.near) {
        jobject scanner = ble.on ? jcall(&r, adapter, "getBluetoothLeScanner", "()Landroid/bluetooth/le/BluetoothLeScanner;").l : NULL;
        if (scanner) jcall(&r, scanner, "stopScan", "(Landroid/bluetooth/le/ScanCallback;)V", ble.near);
        drop(env, &ble.near);
        LOGI("bluetooth: scan stopped");
    }
    end(env);
    if (capk_ble_status() != before) ble_tell();
}

int capk_ble_status(void)
{
    if (!ble.fn || !ble.resumed || ble_link.gatt || !capk_permission(ble.app, BLE_SCAN, 0)) return -1;
    return !ble.on ? 0 : ble.failed ? -2 : 1;
}

/* off the screen, and not just under a dialog: the connection is given up before Android freezes the app */
static void ble_away(void *data)
{
    (void)data;
    if (!ble_link.gatt || ble.resumed) return;
    if (ble.app->window) { capk_timer_start(&ble_link.away, 2000, ble_away, NULL); return; }
    capk_ble_fn *fn = ble_link.fn;
    capk_ble_disconnect(ble.app);
    capk_ble_event e = { .what = CAPK_BLE_CLOSED };
    fn(ble.app, &e);
}

static void ble_life(int resumed)
{
    ble.resumed = resumed;
    ble_apply();
    if (resumed) capk_timer_stop(&ble_link.away);
    else if (ble_link.gatt) capk_timer_start(&ble_link.away, 2000, ble_away, NULL);
}

/* there is Bluetooth LE, and capk.Radio hears of it */
static int ble_ready(capk_app *a)
{
    if (ble.radio) return 1;
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return 0;
    jrun r = run(env);
    jobject pm = jcall(&r, ctx, "getPackageManager", "()Landroid/content/pm/PackageManager;").l;
    int has = jcall(&r, pm, "hasSystemFeature", "(Ljava/lang/String;)Z", jtext(&r, "android.hardware.bluetooth_le")).z;
    if (has && ble_adapter(&r, ctx)) {
        jobject radio = own_object(&r, ctx, "capk.Radio");
        jobject f = jnew(&r, "android/content/IntentFilter", "(Ljava/lang/String;)V",
                         jtext(&r, "android.bluetooth.adapter.action.STATE_CHANGED"));
        jcall(&r, ctx, "registerReceiver",
              "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)Landroid/content/Intent;", radio, f);
        ble.radio = keep(&r, radio);
    }
    end(env);
    if (!ble.radio) { LOGI("bluetooth: no Bluetooth LE"); return 0; }
    ble.app = a;
    ble.resumed = a->resumed;
    capk_on_lifecycle(ble_life);
    return 1;
}

int capk_ble_scan(capk_app *a, capk_ble_scan_fn *fn)
{
    if (!ble_ready(a)) return -1;
    ble.fn = fn;
    ble.failed = 0;
    ble_apply();
    return 0;
}

void capk_ble_scan_stop(capk_app *a)
{
    (void)a;
    ble.fn = NULL;
    if (ble.app) ble_apply();
}

int capk_ble_turn_on(capk_app *a)
{
    JNIEnv *env = capk_permission(a, BLE_CONNECT, 0) ? begin(a) : NULL;
    if (!env) return -1;
    jrun r = run(env);
    jobject in = jnew(&r, "android/content/Intent", "(Ljava/lang/String;)V", jtext(&r, "android.bluetooth.adapter.action.REQUEST_ENABLE"));
    jcall(&r, a->activity->clazz, "startActivity", "(Landroid/content/Intent;)V", in);
    end(env);
    return r.ok ? 0 : -1;
}

void capk__ble_near(void *jnienv, void *result)
{
    static uint8_t bytes[2048];
    JNIEnv *env = jnienv;
    jrun r = run(env);
    if (!ble.fn || !ble.near) return;
    capk_ble_device d = { .data = bytes };
    jobject device = jcall(&r, result, "getDevice", "()Landroid/bluetooth/BluetoothDevice;").l;
    ble_text(&r, jcall(&r, device, "getAddress", "()Ljava/lang/String;").l, d.address, sizeof d.address);
    d.rssi = jcall(&r, result, "getRssi", "()I").i;
    d.connectable = jcall(&r, result, "isConnectable", "()Z").z;
    jobject record = jcall(&r, result, "getScanRecord", "()Landroid/bluetooth/le/ScanRecord;").l;
    jbyteArray raw = record ? jcall(&r, record, "getBytes", "()[B").l : NULL;
    if (!r.ok) return;
    if (raw) {
        d.size = (int)J(GetArrayLength, raw);
        if (d.size > (int)sizeof bytes) d.size = sizeof bytes;
        J(GetByteArrayRegion, raw, 0, d.size, (jbyte *)bytes);
    }
    ble.fn(ble.app, &d);
}

void capk__ble_scan_failed(int why)
{
    LOGE("bluetooth: the scan failed: %d", why);
    if (!ble.near) return;
    ble.failed = 1;
    ble_apply();
    ble_tell();
}

/* ---- the connected device */

static void link_drop(JNIEnv *env)
{
    for (int i = 0; i < ble_link.n; i++) drop(env, &ble_link.value[i]);
    drop(env, &ble_link.gatt);
    ble_link.n = ble_link.nask = ble_link.busy = 0;
    capk_timer_stop(&ble_link.away);
}

/* the event is the last thing its caller does: fn may disconnect, or connect again */
static void link_tell(int what, int value, int status)
{
    capk_ble_event e = { .what = what, .value = value, .status = status };
    if (ble_link.fn) ble_link.fn(ble.app, &e);
}

static void link_end(JNIEnv *env, int status)
{
    jrun r = run(env);
    r.quiet = 1;                                    /* Bluetooth may be off */
    jcall(&r, ble_link.gatt, "close", "()V");
    if (r.thrown) J(DeleteLocalRef, r.thrown);
    link_drop(env);
    LOGI("bluetooth: the connection is over: %d", status);
    ble_apply();
    link_tell(CAPK_BLE_CLOSED, 0, status);
}

int capk_ble_connect(capk_app *a, const char *address, capk_ble_fn *fn)
{
    if (!ble_ready(a) || !capk_permission(a, BLE_CONNECT, 0)) return -1;
    capk_ble_disconnect(a);
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    jrun r = run(env);
    jobject device = jcall(&r, ble_adapter(&r, ctx), "getRemoteDevice", "(Ljava/lang/String;)Landroid/bluetooth/BluetoothDevice;",
                           jtext(&r, address)).l;
    jobject looper = jstatic(&r, "android/os/Looper", "getMainLooper", "()Landroid/os/Looper;").l;
    jobject handler = jnew(&r, "android/os/Handler", "(Landroid/os/Looper;)V", looper);
    jobject callback = own_object(&r, ctx, "capk.Link");
    ble_link.fn = fn;
    /* now, not whenever it comes near (autoConnect); over LE (2), at the speed that every device has (1) */
    ble_link.gatt = keep(&r, jcall(&r, device, "connectGatt",
        "(Landroid/content/Context;ZLandroid/bluetooth/BluetoothGattCallback;IILandroid/os/Handler;)Landroid/bluetooth/BluetoothGatt;",
        ctx, (jint)0, callback, (jint)2, (jint)1, handler).l);
    end(env);
    ble_apply();
    LOGI("bluetooth: %s", ble_link.gatt ? "connecting" : "cannot connect");
    return ble_link.gatt ? 0 : -1;
}

void capk_ble_disconnect(capk_app *a)
{
    jobject ctx;
    JNIEnv *env = ble_link.gatt ? begin_ctx(a, &ctx) : NULL;
    if (!env) return;
    jrun r = run(env);
    jcall(&r, ble_link.gatt, "disconnect", "()V");
    r = run(env);
    jcall(&r, ble_link.gatt, "close", "()V");
    link_drop(env);
    end(env);
    LOGI("bluetooth: disconnected");
    ble_apply();
}

const capk_ble_value *capk_ble_value_at(int i) { return i >= 0 && i < ble_link.n ? &ble_link.about[i] : NULL; }

/* the first thing in the queue is begun; 0 if Android would not */
static int link_begin(jrun *r, int ask)
{
    JNIEnv *env = r->env;
    jobject c = ble_link.value[ask / 4];
    int on = ask % 4 == ASK_LISTEN;
    if (ask % 4 == ASK_READ)
        return jcall(r, ble_link.gatt, "readCharacteristic", "(Landroid/bluetooth/BluetoothGattCharacteristic;)Z", c).z && r->ok;
    if (!jcall(r, ble_link.gatt, "setCharacteristicNotification", "(Landroid/bluetooth/BluetoothGattCharacteristic;Z)Z", c, (jint)on).z)
        return 0;
    /* and the device is told to send it, by what is written to the value's 0x2902 */
    jobject id = jstatic(r, "java/util/UUID", "fromString", "(Ljava/lang/String;)Ljava/util/UUID;",
                         jtext(r, "00002902-0000-1000-8000-00805f9b34fb")).l;
    jobject d = jcall(r, c, "getDescriptor", "(Ljava/util/UUID;)Landroid/bluetooth/BluetoothGattDescriptor;", id).l;
    jbyteArray bytes = r->ok && d ? J(NewByteArray, 2) : NULL;
    if (!bytes) return 0;
    jbyte how = (jbyte)(!on ? 0 : ble_link.about[ask / 4].can & 16 ? 1 : 2);        /* told, or told and answered */
    J(SetByteArrayRegion, bytes, 0, 1, &how);
    if (sdk >= 33)
        return jcall(r, ble_link.gatt, "writeDescriptor", "(Landroid/bluetooth/BluetoothGattDescriptor;[B)I", d, bytes).i == 0 && r->ok;
    return jcall(r, d, "setValue", "([B)Z", bytes).z
           && jcall(r, ble_link.gatt, "writeDescriptor", "(Landroid/bluetooth/BluetoothGattDescriptor;)Z", d).z && r->ok;
}

static void link_next(void)
{
    while (ble_link.gatt && ble_link.nask && !ble_link.busy) {
        jobject ctx;
        JNIEnv *env = begin_ctx(ble.app, &ctx);
        if (!env) return;
        jrun r = run(env);
        int ask = ble_link.ask[0];
        memmove(ble_link.ask, ble_link.ask + 1, (size_t)--ble_link.nask * sizeof *ble_link.ask);
        ble_link.now = ask;
        ble_link.busy = link_begin(&r, ask);
        end(env);
        if (!ble_link.busy) link_tell(CAPK_BLE_FAILED, ask / 4, -1);
    }
}

static int link_ask(int i, int what)
{
    if (!capk_ble_value_at(i) || ble_link.nask == BLE_QUEUE) return -1;
    ble_link.ask[ble_link.nask++] = (short)(i * 4 + what);
    link_next();
    return 0;
}
int capk_ble_read(capk_app *a, int i) { (void)a; return link_ask(i, ASK_READ); }
int capk_ble_listen(capk_app *a, int i, int on) { (void)a; return link_ask(i, on ? ASK_LISTEN : ASK_DEAF); }

static int link_is(JNIEnv *env, jobject gatt) { return ble_link.gatt && J(IsSameObject, gatt, ble_link.gatt); }

void capk__ble_state(void *jnienv, void *gatt, int status, int state)
{
    JNIEnv *env = jnienv;
    jrun r = run(env);
    if (!link_is(env, gatt)) return;
    LOGI("bluetooth: state %d, status %d", state, status);
    if (state == 0) link_end(env, status ? status : 19);                             /* STATE_DISCONNECTED */
    else if (state == 2 && !jcall(&r, gatt, "discoverServices", "()Z").z) link_end(env, -1);     /* STATE_CONNECTED */
}

static void link_uuid(jrun *r, jobject of, char d[37])
{
    jobject id = jcall(r, of, "getUuid", "()Ljava/util/UUID;").l;
    jstring s = jcall(r, id, "toString", "()Ljava/lang/String;").l;
    ble_text(r, s, d, 37);
    (*r->env)->DeleteLocalRef(r->env, s);
    (*r->env)->DeleteLocalRef(r->env, id);
}

void capk__ble_services(void *jnienv, void *gatt, int status)
{
    JNIEnv *env = jnienv;
    if (!link_is(env, gatt)) return;
    if (status) { link_end(env, status); return; }
    jrun r = run(env);
    for (int i = 0; i < ble_link.n; i++) drop(env, &ble_link.value[i]);
    ble_link.n = 0;
    jobject all = jcall(&r, gatt, "getServices", "()Ljava/util/List;").l;
    jint n = jcall(&r, all, "size", "()I").i;
    for (jint i = 0; i < n && r.ok; i++) {
        capk_ble_value v;
        jobject s = jcall(&r, all, "get", "(I)Ljava/lang/Object;", i).l;
        link_uuid(&r, s, v.service);
        jobject list = jcall(&r, s, "getCharacteristics", "()Ljava/util/List;").l;
        jint m = jcall(&r, list, "size", "()I").i;
        for (jint k = 0; k < m && r.ok && ble_link.n < BLE_VALUES; k++) {
            jobject c = jcall(&r, list, "get", "(I)Ljava/lang/Object;", k).l;
            link_uuid(&r, c, v.id);
            v.can = jcall(&r, c, "getProperties", "()I").i;
            ble_link.about[ble_link.n] = v;
            ble_link.value[ble_link.n] = keep(&r, c);
            if (ble_link.value[ble_link.n]) ble_link.n++;
            J(DeleteLocalRef, c);
        }
        J(DeleteLocalRef, list);
        J(DeleteLocalRef, s);
    }
    LOGI("bluetooth: connected, %d services, %d values", (int)n, ble_link.n);
    link_tell(CAPK_BLE_OPEN, 0, 0);
}

void capk__ble_data(void *jnienv, void *gatt, void *characteristic, void *bytes, int status, int asked)
{
    static uint8_t data[1024];
    JNIEnv *env = jnienv;
    if (!link_is(env, gatt)) return;
    jrun r = run(env);
    int i = 0;
    while (i < ble_link.n && !J(IsSameObject, characteristic, ble_link.value[i])) i++;
    if (asked && ble_link.busy && ble_link.now % 4 == ASK_READ) {
        ble_link.busy = 0;
        i = ble_link.now / 4;
    }
    if (i == ble_link.n) return;
    capk_ble_event e = { .what = status ? CAPK_BLE_FAILED : CAPK_BLE_DATA, .value = i, .status = status, .data = data };
    if (!status) {
        jbyteArray b = bytes ? bytes : jcall(&r, characteristic, "getValue", "()[B").l;
        e.size = b && r.ok ? (int)J(GetArrayLength, b) : 0;
        if (e.size > (int)sizeof data) e.size = sizeof data;
        if (e.size) J(GetByteArrayRegion, b, 0, e.size, (jbyte *)data);
    }
    if (ble_link.fn) ble_link.fn(ble.app, &e);
    link_next();
}

void capk__ble_listening(void *jnienv, void *gatt, int status)
{
    if (!link_is(jnienv, gatt) || !ble_link.busy || ble_link.now % 4 == ASK_READ) return;
    ble_link.busy = 0;
    if (status) link_tell(CAPK_BLE_FAILED, ble_link.now / 4, status);
    link_next();
}

void capk__ble_radio(void *jnienv, void *intent)
{
    JNIEnv *env = jnienv;
    jrun r = run(env);
    jint state = jcall(&r, intent, "getIntExtra", "(Ljava/lang/String;I)I", jtext(&r, "android.bluetooth.adapter.extra.STATE"), (jint)0).i;
    LOGI("bluetooth: its state is %d", (int)state);
    if (state != 12 && ble_link.gatt) link_end(env, 0);     /* not STATE_ON: Android does not say it of the connection */
    else ble_apply();
}

/* ------------------------------------------------------------------ waking up */

/* The receiver: tools/mkdex.c writes its class, which calls capk__wake. The broadcast thaws a frozen process, whose looper then runs, and starts a new
   one if Android killed it. */
#define WAKE_RECEIVER "capk.Wake"

/* a process with no activity yet: keeps the JavaVM and the Application, as remember() does,
   and gives the data directory, the one NativeActivity calls internalDataPath */
int capk__adopt(void *jnienv, void *context, char *dir, size_t size)
{
    JNIEnv *env = jnienv;
    if ((*env)->GetJavaVM(env, &vm) || J(PushLocalFrame, 16) < 0) {
        (*env)->ExceptionClear(env);
        return -1;
    }
    jrun r = run(env);
    sdk = jstatic_field(&r, "android/os/Build$VERSION", "SDK_INT", "I").i;
    jobject ctx = jcall(&r, context, "getApplicationContext", "()Landroid/content/Context;").l;
    jobject files = jcall(&r, ctx, "getFilesDir", "()Ljava/io/File;").l;
    jstring js = jcall(&r, files, "getAbsolutePath", "()Ljava/lang/String;").l;
    char *path = js ? cstr(env, js) : NULL;
    int ok = path && strlen(path) < size;
    if (ok) {
        strcpy(dir, path);
        if (!app_ctx) app_ctx = J(NewGlobalRef, ctx);
    }
    free(path);
    end(env);
    return ok ? 0 : -1;
}

int capk_wake_at(capk_app *a, int64_t when)
{
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    jrun r = run(env);
    jobject am = service(&r, ctx, "alarm");
    jobject pi = pending(&r, ctx, "getBroadcast", 0, intent_for(&r, ctx, NULL, WAKE_RECEIVER));
    if (!pi) r.ok = 0;
    if (!when) {
        jcall(&r, am, "cancel", "(Landroid/app/PendingIntent;)V", pi);
    } else if (r.ok) {
        /* exact needs USE_EXACT_ALARM (or SCHEDULE_EXACT_ALARM granted); without it, an
           inexact alarm, which can come minutes late */
        jrun q = run(env);
        int exact = jcall(&q, am, "canScheduleExactAlarms", "()Z").z && q.ok;
        if (!exact) LOGE("wake: no exact alarms: add <uses-permission "
                         "android:name=\"android.permission.USE_EXACT_ALARM\"/>");
        /* ELAPSED_REALTIME_WAKEUP: SystemClock.elapsedRealtime() is CLOCK_BOOTTIME */
        jcall(&r, am, exact ? "setExactAndAllowWhileIdle" : "setAndAllowWhileIdle",
              "(IJLandroid/app/PendingIntent;)V", (jint)2, (jlong)(when / 1000000), pi);
    }
    end(env);
    return r.ok ? 0 : -1;
}

int capk_lock_screen(capk_app *a, int show)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jrun r = run(env);
    jobject act = a->activity->clazz;
    jcall(&r, act, "setShowWhenLocked", "(Z)V", (jboolean)(show != 0));
    jcall(&r, act, "setTurnScreenOn", "(Z)V", (jboolean)(show != 0));
    end(env);
    return r.ok ? 0 : -1;
}

/* ------------------------------------------------------------------ work every so often */

#define JOB_ID 0x6b72

static struct {
    capk_app *app;
    void (*fn)(capk_app *a);
    jobject service, params;            /* global references, while one runs */
    int starting;                       /* fn is being called; 2: it is done already */
} job;

int capk_job(capk_app *a, int minutes, void (*fn)(capk_app *a))
{
    job.app = a;
    job.fn = fn;
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    jrun r = run(env);
    jobject js = service(&r, ctx, "jobscheduler");
    jobject old = jcall(&r, js, "getPendingJob", "(I)Landroid/app/job/JobInfo;", (jint)JOB_ID).l;
    jlong every = (jlong)minutes * 60000, is = old ? jcall(&r, old, "getIntervalMillis", "()J").j : 0;
    if (!minutes && old) {
        jcall(&r, js, "cancel", "(I)V", (jint)JOB_ID);
        LOGI("job: no more");
    } else if (minutes && is != every) {            /* set again, it would start its time anew */
        jobject name = jnew(&r, "android/content/ComponentName", "(Landroid/content/Context;Ljava/lang/String;)V", ctx, jtext(&r, "capk.Job"));
        jobject b = jnew(&r, "android/app/job/JobInfo$Builder", "(ILandroid/content/ComponentName;)V", (jint)JOB_ID, name);
        jcall(&r, b, "setPeriodic", "(J)Landroid/app/job/JobInfo$Builder;", every);
        jcall(&r, b, "setRequiredNetworkType", "(I)Landroid/app/job/JobInfo$Builder;", (jint)1);     /* NETWORK_TYPE_ANY */
        jcall(&r, b, "setPersisted", "(Z)Landroid/app/job/JobInfo$Builder;", (jint)1);
        jobject info = jcall(&r, b, "build", "()Landroid/app/job/JobInfo;").l;
        if (jcall(&r, js, "schedule", "(Landroid/app/job/JobInfo;)I", info).i != 1) r.ok = 0;       /* RESULT_SUCCESS */
        LOGI("job: every %d minutes%s", minutes, r.ok ? "" : ": Android says no");
    }
    end(env);
    return r.ok ? 0 : -1;
}

int capk__job_start(void *jnienv, void *service_object, void *params)
{
    JNIEnv *env = jnienv;
    if (!job.fn) return 0;
    jrun r = run(env);
    drop(env, &job.service);
    drop(env, &job.params);
    job.service = keep(&r, service_object);
    job.params = keep(&r, params);
    LOGI("job: starts");
    job.starting = 1;
    job.fn(job.app);
    int on = job.starting == 1;
    job.starting = 0;
    if (!on) capk__job_stop(env);
    return on;
}

void capk__job_stop(void *jnienv)
{
    drop(jnienv, &job.service);
    drop(jnienv, &job.params);
}

void capk_job_done(capk_app *a)
{
    if (!job.service) return;
    LOGI("job: done");
    if (job.starting) { job.starting = 2; return; }
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return;
    jrun r = run(env);
    jcall(&r, job.service, "jobFinished", "(Landroid/app/job/JobParameters;Z)V", job.params, (jint)0);
    capk__job_stop(env);
    end(env);
}

/* ------------------------------------------------------------------ the home screen widget */

/* The launcher shows a widget, in its own process, from a RemoteViews: the layout to load from the
   app's APK (mk/widget_layout.xml) and what to do to the views in it, by id. All of ours are one
   picture, and over it a view without any picture for each place to tap. */
#define WIDGET_RECEIVER "capk.Widget"
#define WIDGET_TAP "capk.TAP"
enum { ID_BACKGROUND = 0x01020000, ID_ICON = 0x01020006, ID_CUSTOM = 0x0102002b, ID_BUTTON1 = 0x01020019 };
enum { WIDGET_SIZES = 4 };              /* that one widget is drawn in: a screen turned, or unfolded */

/* the AppWidgetManager, and the name of the app's receiver, which it knows the widget by */
static jobject widget_manager(jrun *r, jobject ctx, jobject *name)
{
    *name = jnew(r, "android/content/ComponentName", "(Landroid/content/Context;Ljava/lang/String;)V", ctx,
                 jtext(r, WIDGET_RECEIVER));
    return service(r, ctx, "appwidget");
}

static jintArray widget_ids(jrun *r, jobject wm, jobject name, int *n)
{
    JNIEnv *env = r->env;
    jintArray ids = jcall(r, wm, "getAppWidgetIds", "(Landroid/content/ComponentName;)[I", name).l;
    *n = ids ? J(GetArrayLength, ids) : 0;
    return ids;
}

/* the sizes, in dp, that the launcher shows widget id in, as it has told the manager; how many */
static int widget_sizes(jrun *r, jobject wm, jint id, float dots, float s[WIDGET_SIZES][2])
{
    jobject o = jcall(r, wm, "getAppWidgetOptions", "(I)Landroid/os/Bundle;", id).l;
    jobject list = jcall(r, o, "getParcelableArrayList", "(Ljava/lang/String;)Ljava/util/ArrayList;",
                         jtext(r, "appWidgetSizes")).l;
    int given = list ? jcall(r, list, "size", "()I").i : 0, n = 0;
    for (int i = 0; i < given && n < WIDGET_SIZES; i++) {
        jobject size = jcall(r, list, "get", "(I)Ljava/lang/Object;", (jint)i).l;
        s[n][0] = jcall(r, size, "getWidth", "()F").f;
        s[n][1] = jcall(r, size, "getHeight", "()F").f;
        int old = !(s[n][0] >= 1 && s[n][1] >= 1);
        for (int k = 0; k < n; k++) old |= s[k][0] == s[n][0] && s[k][1] == s[n][1];
        n += !old;
    }
    if (n || !r->ok) return n;
    /* an older launcher gives only the limits: upright it is narrow and high, lying down wide and low */
    static const char *const limit[2][2] = { { "appWidgetMinWidth", "appWidgetMaxHeight" },
                                             { "appWidgetMaxWidth", "appWidgetMinHeight" } };
    for (int i = 0; i < 2; i++) {
        for (int k = 0; k < 2; k++)
            s[n][k] = (float)jcall(r, o, "getInt", "(Ljava/lang/String;)I", jtext(r, limit[i][k])).i;
        n += s[n][0] >= 1 && s[n][1] >= 1 && !(n && s[0][0] == s[1][0] && s[0][1] == s[1][1]);
    }
    if (n || !r->ok) return n;
    /* it has not said yet: the size that widget.xml asks for */
    jobject info = jcall(r, wm, "getAppWidgetInfo", "(I)Landroid/appwidget/AppWidgetProviderInfo;", id).l;
    if (!info) return 0;
    s[0][0] = (float)jget_int(r, info, "minWidth") / dots;
    s[0][1] = (float)jget_int(r, info, "minHeight") / dots;
    return s[0][0] >= 1 && s[0][1] >= 1;
}

static jobject remote_views(jrun *r, jobject ctx, const char *layout)
{
    jobject res = jcall(r, ctx, "getResources", "()Landroid/content/res/Resources;").l;
    jobject pkg = jcall(r, ctx, "getPackageName", "()Ljava/lang/String;").l;
    jint id = jcall(r, res, "getIdentifier", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)I",
                    jtext(r, layout), jtext(r, "layout"), pkg).i;
    if (!id && r->ok) { LOGE("widget: no layout in the APK: WIDGET := 1 is missing"); r->ok = 0; }
    return jnew(r, "android/widget/RemoteViews", "(Ljava/lang/String;I)V", pkg, id);
}

/* one place to tap: a view of its own, laid over the picture, whose tap is sent to the receiver */
static jobject tap_view(jrun *r, jobject ctx, const capk__tap *t, float dots)
{
    jobject v = remote_views(r, ctx, "widget_tap");
    const jint b = ID_BUTTON1, dip = 1;
    jcall(r, v, "setViewLayoutWidth", "(IFI)V", b, (jfloat)((float)t->box.w / dots), dip);
    jcall(r, v, "setViewLayoutHeight", "(IFI)V", b, (jfloat)((float)t->box.h / dots), dip);
    jcall(r, v, "setViewLayoutMargin", "(IIFI)V", b, (jint)0, (jfloat)((float)t->box.x / dots), dip);  /* left */
    jcall(r, v, "setViewLayoutMargin", "(IIFI)V", b, (jint)1, (jfloat)((float)t->box.y / dots), dip);  /* top */
    if (t->label) jcall(r, v, "setContentDescription", "(ILjava/lang/CharSequence;)V", b, jtext(r, t->label));
    jobject in = intent_for(r, ctx, WIDGET_TAP, WIDGET_RECEIVER);
    jcall(r, in, "setFlags", "(I)Landroid/content/Intent;", (jint)0x10000000);      /* FLAG_RECEIVER_FOREGROUND */
    jcall(r, in, "putExtra", "(Ljava/lang/String;I)Landroid/content/Intent;", jtext(r, "what"), (jint)t->what);
    /* the request code keeps the places' intents apart: extras do not count */
    jcall(r, v, "setOnClickPendingIntent", "(ILandroid/app/PendingIntent;)V", b,
          pending(r, ctx, "getBroadcast", t->what, in));
    return v;
}

/* the widget in one size, light and dark unless the app's theme says which */
static jobject widget_views(jrun *r, jobject ctx, capk_app *a, capk__widget_draw *draw, const float size[2], int dpi)
{
    JNIEnv *env = r->env;
    capk__widget_page p;
    jobject icon[2] = { NULL, NULL };
    int from = a->theme == CAPK_DARK, to = a->theme != CAPK_LIGHT;
    for (int dark = from; dark <= to; dark++) {
        if (draw(a, size[0], size[1], dpi, dark, &p)) { r->ok = 0; return NULL; }
        icon[dark] = icon_of(r, ctx, &p.c);
    }
    jobject v = remote_views(r, ctx, "widget");
    if (from < to)
        jcall(r, v, "setIcon", "(ILjava/lang/String;Landroid/graphics/drawable/Icon;Landroid/graphics/drawable/Icon;)V",
              (jint)ID_ICON, jtext(r, "setImageIcon"), icon[0], icon[1]);
    else
        jcall(r, v, "setImageViewIcon", "(ILandroid/graphics/drawable/Icon;)V", (jint)ID_ICON, icon[from]);
    jcall(r, v, "setOnClickPendingIntent", "(ILandroid/app/PendingIntent;)V", (jint)ID_BACKGROUND, open_app(r, ctx));
    /* The launcher may apply this to the views it has already. Those with a number are used again,
       not removed, or a quick second tap would fall between them and open the app. */
    jcall(r, v, "removeAllViews", "(I)V", (jint)ID_CUSTOM);
    for (int i = 0; i < p.ntaps && r->ok && J(PushLocalFrame, 32) == 0; i++) {
        jcall(r, v, "addStableView", "(ILandroid/widget/RemoteViews;I)V", (jint)ID_CUSTOM,
              tap_view(r, ctx, &p.tap[i], (float)dpi / 160), (jint)i);
        J(PopLocalFrame, NULL);
    }
    return v;
}

int capk__widget_show(capk_app *a, capk__widget_draw *draw)
{
    jobject ctx, name;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    jrun r = run(env);
    int n;
    jobject wm = widget_manager(&r, ctx, &name);
    jintArray ids = widget_ids(&r, wm, name, &n);
    jobject res = n ? jcall(&r, ctx, "getResources", "()Landroid/content/res/Resources;").l : NULL;
    jobject m = n ? jcall(&r, res, "getDisplayMetrics", "()Landroid/util/DisplayMetrics;").l : NULL;
    for (int i = 0; i < n && r.ok && J(PushLocalFrame, 64) == 0; i++) {
        jint id;
        J(GetIntArrayRegion, ids, i, 1, &id);
        int dpi = jget_int(&r, m, "densityDpi");
        float size[WIDGET_SIZES][2], dots = (float)dpi / 160, all = 0;
        int sizes = r.ok ? widget_sizes(&r, wm, id, dots, size) : 0;
        /* Android refuses pictures of more than 1.5 screens in all: if need be they are drawn
           smaller, and the launcher stretches them */
        for (int k = 0; k < sizes; k++) all += size[k][0] * size[k][1] * dots * dots * (a->theme == CAPK_AUTO ? 2 : 1);
        float room = 1.4f * (float)jget_int(&r, m, "widthPixels") * (float)jget_int(&r, m, "heightPixels");
        if (all > room) dpi = (int)((float)dpi * sqrtf(room / all));
        jobject v = NULL, map = sizes > 1 ? jnew(&r, "android/util/ArrayMap", "()V") : NULL;
        for (int k = 0; k < sizes; k++) {
            v = widget_views(&r, ctx, a, draw, size[k], dpi);
            if (!map) break;
            jobject key = jnew(&r, "android/util/SizeF", "(FF)V", (jfloat)size[k][0], (jfloat)size[k][1]);
            jcall(&r, map, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;", key, v);
        }
        if (map) v = jnew(&r, "android/widget/RemoteViews", "(Ljava/util/Map;)V", map);
        if (v) jcall(&r, wm, "updateAppWidget", "(ILandroid/widget/RemoteViews;)V", id, v);
        if (sizes) LOGI("widget %d: %.0fx%.0f dp, %d size%s at %d dpi%s", (int)id, (double)size[0][0], (double)size[0][1],
                        sizes, sizes == 1 ? "" : "s", dpi, r.ok ? "" : ": failed");
        J(PopLocalFrame, NULL);
    }
    end(env);
    return r.ok ? n : -1;
}

int capk__widget_tapped(void *jnienv, void *intent, int *what)
{
    JNIEnv *env = jnienv;
    if (J(PushLocalFrame, 16) < 0) { (*env)->ExceptionClear(env); return -1; }
    jrun r = run(env);
    jstring js = jcall(&r, intent, "getAction", "()Ljava/lang/String;").l;
    char *action = js ? cstr(env, js) : NULL;
    int tap = action && !strcmp(action, WIDGET_TAP);
    /* one was taken off the home screen, or the last one: there is nothing to draw */
    int gone = !action || strstr(action, "APPWIDGET_DELETED") || strstr(action, "APPWIDGET_DISABLED");
    if (tap) *what = jcall(&r, intent, "getIntExtra", "(Ljava/lang/String;I)I", jtext(&r, "what"), (jint)0).i;
    free(action);
    end(env);
    return !r.ok || gone ? -1 : tap;
}

int capk_widget_count(capk_app *a)
{
    jobject ctx, name;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return 0;
    jrun r = run(env);
    int n;
    jobject wm = widget_manager(&r, ctx, &name);
    widget_ids(&r, wm, name, &n);
    end(env);
    return n;
}

int capk_widget_pin(capk_app *a)
{
    jobject ctx, name;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    jrun r = run(env);
    jobject wm = widget_manager(&r, ctx, &name);
    int ok = jcall(&r, wm, "requestPinAppWidget",
                   "(Landroid/content/ComponentName;Landroid/os/Bundle;Landroid/app/PendingIntent;)Z", name, NULL, NULL).z;
    end(env);
    return r.ok && ok ? 0 : -1;
}

/* ------------------------------------------------------------------ TLS, for https */

/* capk_http_get's worker thread talks https through Android's own TLS: a java.net.Socket
   connects, an SSLSocket from the default factory is layered over it (the host's name goes
   with it, for SNI), the handshake checks the chain against the system's trusted CAs, and
   the default HostnameVerifier checks that the certificate is for the host. net.c's C code
   still makes the request and reads the response; this only moves the bytes. Everything
   here runs on that worker thread, attached to the JavaVM from open to close. */
struct capk__tls {
    JNIEnv *env;
    jobject sock, in, out;
    jbyteArray buf;
    jmethodID read, write, flush;
};
#define TLS_BUF 16384

int capk__java_ready(capk_app *a)
{
    JNIEnv *env = begin(a);                          /* keeps the JavaVM for the worker */
    if (env) end(env);
    return vm ? 0 : -1;
}

/* what e (thrown in a quiet run) says, as a message in err: what it was is found down its
   causes */
static void why(JNIEnv *env, jthrowable e, const char *host, char *err, size_t n)
{
    snprintf(err, n, "TLS: failed with %s", host);
    if (!e || J(PushLocalFrame, 64) < 0) { (*env)->ExceptionClear(env); return; }
    static const struct { const char *cls, *say; } kinds[] = {
        { "java/net/UnknownHostException", "cannot look up %s" },
        { "java/net/SocketTimeoutException", "timed out with %s" },
        { "java/net/ConnectException", "cannot connect to %s" },
        { "java/net/NoRouteToHostException", "cannot connect to %s" },
        { "java/security/cert/CertificateException", "TLS: bad certificate from %s" },
        { "java/security/cert/CertPathValidatorException", "TLS: certificate of %s not trusted" },
    };                                    /* the last of these in the causes says it */
    int kind = -1;
    jthrowable root = e;
    jrun q = run(env);
    q.quiet = 1;
    for (int depth = 0; e && depth < 8; depth++) {
        for (int k = kind + 1; k < (int)(sizeof kinds / sizeof *kinds); k++) {
            jclass c = J(FindClass, kinds[k].cls);
            if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); continue; }
            if (J(IsInstanceOf, e, c)) kind = k;
        }
        root = e;
        e = jcall(&q, e, "getCause", "()Ljava/lang/Throwable;").l;
    }
    q = run(env);
    q.quiet = 1;
    jstring s = jcall(&q, root, "toString", "()Ljava/lang/String;").l;
    char *msg = s ? cstr(env, s) : NULL;
    int k = snprintf(err, n, kind >= 0 ? kinds[kind].say : "TLS: failed with %s", host);
    if (msg && kind != 0 && kind != 1 && k > 0 && (size_t)k < n)   /* lookups, timeouts: clear */
        snprintf(err + k, n - (size_t)k, " (%s)", msg);
    free(msg);
    J(PopLocalFrame, NULL);
}

/* the exception the last call threw, cleared, as why() takes it */
static jthrowable taken(JNIEnv *env)
{
    jthrowable e = (*env)->ExceptionOccurred(env);
    (*env)->ExceptionClear(env);
    return e;
}

capk__tls *capk__tls_open(const char *host, int port, int timeout_ms, char *err, size_t n,
                          char *proto, size_t pn)
{
    JNIEnv *env = NULL;
    if (!vm || (*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK || !env) {
        snprintf(err, n, "TLS: no Java VM");
        return NULL;
    }
    capk__tls *t = calloc(1, sizeof *t);
    if (!t || J(PushLocalFrame, 32) < 0) {
        (*env)->ExceptionClear(env);
        snprintf(err, n, "out of memory");
        free(t);
        (*vm)->DetachCurrentThread(vm);
        return NULL;
    }
    t->env = env;
    jrun r = run(env);
    r.quiet = 1;
    jstring jhost = jtext(&r, host);
    jobject plain = jnew(&r, "java/net/Socket", "()V");
    jobject addr = jnew(&r, "java/net/InetSocketAddress", "(Ljava/lang/String;I)V", jhost, (jint)port);
    jcall(&r, plain, "connect", "(Ljava/net/SocketAddress;I)V", addr, (jint)timeout_ms);
    jcall(&r, plain, "setSoTimeout", "(I)V", (jint)timeout_ms);
    jobject factory = jstatic(&r, "javax/net/ssl/SSLSocketFactory", "getDefault",
                              "()Ljavax/net/SocketFactory;").l;
    jobject sock = jcall(&r, factory, "createSocket",
                         "(Ljava/net/Socket;Ljava/lang/String;IZ)Ljava/net/Socket;",
                         plain, jhost, (jint)port, JNI_TRUE).l;
    jcall(&r, sock, "startHandshake", "()V");
    jobject session = jcall(&r, sock, "getSession", "()Ljavax/net/ssl/SSLSession;").l;
    jobject verifier = jstatic(&r, "javax/net/ssl/HttpsURLConnection", "getDefaultHostnameVerifier",
                               "()Ljavax/net/ssl/HostnameVerifier;").l;
    jboolean match = jcall(&r, verifier, "verify", "(Ljava/lang/String;Ljavax/net/ssl/SSLSession;)Z",
                           jhost, session).z;
    jstring protocol = jcall(&r, session, "getProtocol", "()Ljava/lang/String;").l;
    jstring cipher = jcall(&r, session, "getCipherSuite", "()Ljava/lang/String;").l;
    jobject in = jcall(&r, sock, "getInputStream", "()Ljava/io/InputStream;").l;
    jobject out = jcall(&r, sock, "getOutputStream", "()Ljava/io/OutputStream;").l;
    t->read = jmethod(&r, "java/io/InputStream", "read", "([BII)I");
    t->write = jmethod(&r, "java/io/OutputStream", "write", "([BII)V");
    t->flush = jmethod(&r, "java/io/OutputStream", "flush", "()V");
    jbyteArray buf = r.ok ? J(NewByteArray, TLS_BUF) : NULL;
    if (r.ok && !buf) failed(&r, "NewByteArray");
    if (r.ok && match) {
        char *p = protocol ? cstr(env, protocol) : NULL, *c = cipher ? cstr(env, cipher) : NULL;
        snprintf(proto, pn, "%s %s", p ? p : "?", c ? c : "?");
        free(p);
        free(c);
        t->sock = J(NewGlobalRef, sock);
        t->in = J(NewGlobalRef, in);
        t->out = J(NewGlobalRef, out);
        t->buf = J(NewGlobalRef, buf);
        J(PopLocalFrame, NULL);
        return t;
    }
    if (r.ok) snprintf(err, n, "TLS: the certificate is not for %s", host);   /* !match */
    else why(env, r.thrown, host, err, n);
    jrun q = run(env);                       /* the SSLSocket closes the plain one with it */
    q.quiet = 1;
    jcall(&q, sock ? sock : plain, "close", "()V");
    J(PopLocalFrame, NULL);
    free(t);
    (*vm)->DetachCurrentThread(vm);
    return NULL;
}

int capk__tls_write(capk__tls *t, const void *p, size_t n, const char *host, char *err, size_t en)
{
    JNIEnv *env = t->env;
    for (size_t done = 0; done < n;) {
        jint k = (jint)(n - done < TLS_BUF ? n - done : TLS_BUF);
        J(SetByteArrayRegion, t->buf, 0, k, (const jbyte *)p + done);
        J(CallVoidMethod, t->out, t->write, t->buf, 0, k);
        if ((*env)->ExceptionCheck(env)) { why(env, taken(env), host, err, en); return -1; }
        done += (size_t)k;
    }
    J(CallVoidMethod, t->out, t->flush);
    if ((*env)->ExceptionCheck(env)) { why(env, taken(env), host, err, en); return -1; }
    return 0;
}

long capk__tls_read(capk__tls *t, void *p, size_t n, const char *host, char *err, size_t en)
{
    JNIEnv *env = t->env;
    jint k = J(CallIntMethod, t->in, t->read, t->buf, 0, (jint)(n < TLS_BUF ? n : TLS_BUF));
    if ((*env)->ExceptionCheck(env)) { why(env, taken(env), host, err, en); return -1; }
    if (k <= 0) return 0;
    J(GetByteArrayRegion, t->buf, 0, k, p);
    return k;
}

void capk__tls_close(capk__tls *t)
{
    if (!t) return;
    JNIEnv *env = t->env;
    jrun q = run(env);
    q.quiet = 1;
    jcall(&q, t->sock, "close", "()V");
    J(DeleteGlobalRef, t->sock);
    J(DeleteGlobalRef, t->in);
    J(DeleteGlobalRef, t->out);
    J(DeleteGlobalRef, t->buf);
    free(t);
    (*vm)->DetachCurrentThread(vm);
}

/* ------------------------------------------------------------------ PDF */

/* android.graphics.pdf.PdfRenderer for pdf.c, all on its worker thread. A page that is damaged
   throws: that page fails, and the rest go on. */
struct capk__pdf {
    JNIEnv *env;
    jobject renderer, file;                     /* global references */
    jobject bitmap;                             /* kept for the next draw of the same size */
    int w, h;
};

capk__pdf *capk__pdf_open(int fd, int *pages, char *err, size_t n)
{
    JNIEnv *env = NULL;
    snprintf(err, n, "no Java VM");
    if (!vm || (*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK || !env) { close(fd); return NULL; }
    capk__pdf *p = calloc(1, sizeof *p);
    if (!p || J(PushLocalFrame, 32) < 0) {
        (*env)->ExceptionClear(env);
        snprintf(err, n, "out of memory");
        free(p);
        close(fd);
        (*vm)->DetachCurrentThread(vm);
        return NULL;
    }
    p->env = env;
    jrun r = run(env);
    r.quiet = 1;
    jobject file = jstatic(&r, "android/os/ParcelFileDescriptor", "adoptFd",
                           "(I)Landroid/os/ParcelFileDescriptor;", (jint)fd).l;
    if (!file) close(fd);
    jobject o = jnew(&r, "android/graphics/pdf/PdfRenderer", "(Landroid/os/ParcelFileDescriptor;)V", file);
    *pages = jcall(&r, o, "getPageCount", "()I").i;
    if (r.ok) {
        p->renderer = J(NewGlobalRef, o);
        p->file = J(NewGlobalRef, file);
        J(PopLocalFrame, NULL);
        return p;
    }
    jclass locked = J(FindClass, "java/lang/SecurityException");
    int password = locked && r.thrown && J(IsInstanceOf, r.thrown, locked);
    (*env)->ExceptionClear(env);
    snprintf(err, n, "%s", password ? "it needs a password" : "not a PDF, or a damaged one");
    jrun q = run(env);
    q.quiet = 1;
    if (file) jcall(&q, file, "close", "()V");
    J(PopLocalFrame, NULL);
    free(p);
    (*vm)->DetachCurrentThread(vm);
    return NULL;
}

static jobject pdf_page(capk__pdf *p, jrun *r, int page)
{
    return jcall(r, p->renderer, "openPage", "(I)Landroid/graphics/pdf/PdfRenderer$Page;", (jint)page).l;
}
/* only one page can be open: close it, also after a call that threw */
static void pdf_page_done(capk__pdf *p, jobject page)
{
    jrun q = run(p->env);
    if (page) jcall(&q, page, "close", "()V");
}

int capk__pdf_size(capk__pdf *p, int page, float *w, float *h)
{
    JNIEnv *env = p->env;
    if (J(PushLocalFrame, 16) < 0) { (*env)->ExceptionClear(env); return -1; }
    jrun r = run(env);
    jobject o = pdf_page(p, &r, page);
    *w = (float)jcall(&r, o, "getWidth", "()I").i;
    *h = (float)jcall(&r, o, "getHeight", "()I").i;
    pdf_page_done(p, o);
    J(PopLocalFrame, NULL);
    return r.ok ? 0 : -1;
}

static jobject pdf_bitmap(capk__pdf *p, jrun *r, int w, int h)
{
    JNIEnv *env = p->env;
    if (p->bitmap && p->w == w && p->h == h) return p->bitmap;
    if (p->bitmap) {
        jcall(r, p->bitmap, "recycle", "()V");          /* its pixels now, not at some later GC */
        J(DeleteGlobalRef, p->bitmap);
        p->bitmap = NULL;
    }
    jobject argb = jstatic_field(r, "android/graphics/Bitmap$Config", "ARGB_8888",
                                 "Landroid/graphics/Bitmap$Config;").l;
    jobject b = jstatic(r, "android/graphics/Bitmap", "createBitmap",
                        "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;", (jint)w, (jint)h, argb).l;
    if (!r->ok || !b) return NULL;
    p->bitmap = J(NewGlobalRef, b);
    p->w = w;
    p->h = h;
    return p->bitmap;
}

int capk__pdf_draw(capk__pdf *p, const capk_pdf_view *v, uint32_t *px)
{
    enum { FOR_DISPLAY = 1 };                           /* PdfRenderer.Page.RENDER_MODE_FOR_DISPLAY */
    JNIEnv *env = p->env;
    if (J(PushLocalFrame, 16) < 0) { (*env)->ExceptionClear(env); return -1; }
    jrun r = run(env);
    jobject b = pdf_bitmap(p, &r, v->w, v->h);
    jcall(&r, b, "eraseColor", "(I)V", (jint)-1);       /* a page draws no paper of its own */
    jobject o = pdf_page(p, &r, v->page);
    jint w = jcall(&r, o, "getWidth", "()I").i, h = jcall(&r, o, "getHeight", "()I").i;
    jobject m = jnew(&r, "android/graphics/Matrix", "()V");     /* from points to the bitmap */
    jcall(&r, m, "setScale", "(FF)V", (double)v->pw / (w > 0 ? w : 1), (double)v->ph / (h > 0 ? h : 1));
    jcall(&r, m, "postTranslate", "(FF)Z", -(double)v->x, -(double)v->y);
    jcall(&r, o, "render", "(Landroid/graphics/Bitmap;Landroid/graphics/Rect;Landroid/graphics/Matrix;I)V",
          b, (jobject)NULL, m, (jint)FOR_DISPLAY);
    pdf_page_done(p, o);
    AndroidBitmapInfo info;
    void *from;
    int ok = r.ok && AndroidBitmap_getInfo(env, b, &info) == 0 && info.format == ANDROID_BITMAP_FORMAT_RGBA_8888 &&
             info.width == (uint32_t)v->w && info.height == (uint32_t)v->h && AndroidBitmap_lockPixels(env, b, &from) == 0;
    if (ok) {
        for (int y = 0; y < v->h; y++)
            memcpy(px + (size_t)y * (size_t)v->w, (const char *)from + (size_t)y * info.stride, (size_t)v->w * 4);
        AndroidBitmap_unlockPixels(env, b);
    }
    J(PopLocalFrame, NULL);
    return ok ? 0 : -1;
}

int capk__pdf_find(capk__pdf *p, int page, const char *text, capk_pdf_box **box)
{
    JNIEnv *env = p->env;
    int n = 0;
    *box = NULL;
    if (J(PushLocalFrame, 32) < 0) { (*env)->ExceptionClear(env); return 0; }
    jrun r = run(env);
    jobject o = pdf_page(p, &r, page);
    jobject found = jcall(&r, o, "searchText", "(Ljava/lang/String;)Ljava/util/List;", jtext(&r, text)).l;
    jint matches = jcall(&r, found, "size", "()I").i;
    for (jint i = 0; i < matches && r.ok; i++) {
        jobject match = jcall(&r, found, "get", "(I)Ljava/lang/Object;", i).l;
        jobject bounds = jcall(&r, match, "getBounds", "()Ljava/util/List;").l;
        jint rects = jcall(&r, bounds, "size", "()I").i;
        for (jint k = 0; k < rects && r.ok; k++) {
            jobject rect = jcall(&r, bounds, "get", "(I)Ljava/lang/Object;", k).l;
            capk_pdf_box *more = r.ok ? realloc(*box, (size_t)(n + 1) * sizeof *more) : NULL;
            if (more) {
                *box = more;
                more[n++] = (capk_pdf_box){ jget_float(&r, rect, "left"), jget_float(&r, rect, "top"),
                                            jget_float(&r, rect, "right"), jget_float(&r, rect, "bottom") };
            }
            J(DeleteLocalRef, rect);
        }
        J(DeleteLocalRef, bounds);
        J(DeleteLocalRef, match);
    }
    pdf_page_done(p, o);
    J(PopLocalFrame, NULL);
    return n;
}

/* All that is on the page, selected: the text comes in the order it is read, with a \r\n after each line, and a
   box for each. (getTextContents gives the same text, but no boxes.) */
char *capk__pdf_text(capk__pdf *p, int page, capk_pdf_box **box, int *n)
{
#define SELECTION "android/graphics/pdf/models/selection/"
    JNIEnv *env = p->env;
    char *text = NULL;
    size_t len = 0;
    *box = NULL;
    *n = 0;
    if (J(PushLocalFrame, 32) < 0) { (*env)->ExceptionClear(env); return NULL; }
    jrun r = run(env);
    jobject o = pdf_page(p, &r, page);
    jobject from = jnew(&r, SELECTION "SelectionBoundary", "(I)V", (jint)0), to = jnew(&r, SELECTION "SelectionBoundary", "(I)V", (jint)INT32_MAX);
    jobject all = jcall(&r, o, "selectContent", "(L" SELECTION "SelectionBoundary;L" SELECTION "SelectionBoundary;)L" SELECTION "PageSelection;", from, to).l;
    jobject parts = all ? jcall(&r, all, "getSelectedTextContents", "()Ljava/util/List;").l : NULL;
    jint count = parts ? jcall(&r, parts, "size", "()I").i : 0;
    for (jint i = 0; i < count && r.ok; i++) {
        jobject part = jcall(&r, parts, "get", "(I)Ljava/lang/Object;", i).l;
        jstring js = jcall(&r, part, "getText", "()Ljava/lang/String;").l;
        jobject bounds = jcall(&r, part, "getBounds", "()Ljava/util/List;").l;
        char *s = js ? cstr(env, js) : NULL, *longer = s ? realloc(text, len + strlen(s) + 2) : NULL;
        if (longer) {
            text = longer;
            len += (size_t)sprintf(text + len, "%s\n", s);
        }
        free(s);
        jint rects = jcall(&r, bounds, "size", "()I").i;
        capk_pdf_box *more = longer && rects > 0 ? realloc(*box, (size_t)(*n + rects) * sizeof *more) : NULL;
        if (more) *box = more;
        for (jint k = 0; more && k < rects && r.ok; k++) {
            jobject rect = jcall(&r, bounds, "get", "(I)Ljava/lang/Object;", k).l;
            more[(*n)++] = (capk_pdf_box){ jget_float(&r, rect, "left"), jget_float(&r, rect, "top"),
                                           jget_float(&r, rect, "right"), jget_float(&r, rect, "bottom") };
            J(DeleteLocalRef, rect);
        }
        J(DeleteLocalRef, bounds);
        J(DeleteLocalRef, js);
        J(DeleteLocalRef, part);
    }
    pdf_page_done(p, o);
    J(PopLocalFrame, NULL);
    return text;
#undef SELECTION
}

void capk__pdf_close(capk__pdf *p)
{
    JNIEnv *env = p->env;
    jrun q = run(env);
    if (p->bitmap) {
        jcall(&q, p->bitmap, "recycle", "()V");
        J(DeleteGlobalRef, p->bitmap);
    }
    q = run(env);
    jcall(&q, p->renderer, "close", "()V");             /* and the file with it */
    J(DeleteGlobalRef, p->renderer);
    J(DeleteGlobalRef, p->file);
    free(p);
    (*vm)->DetachCurrentThread(vm);
}

/* ------------------------------------------------------------------ the user's files */

int capk_all_files(capk_app *a, int ask)
{
    JNIEnv *env = begin(a);
    if (!env) return 0;
    jrun r = run(env);
    int yes = jstatic(&r, "android/os/Environment", "isExternalStorageManager", "()Z").z;
    if (r.ok && !yes && ask) {
        jobject act = a->activity->clazz;
        jstring name = jcall(&r, act, "getPackageName", "()Ljava/lang/String;").l;
        jobject uri = jstatic(&r, "android/net/Uri", "fromParts",
                              "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Landroid/net/Uri;",
                              jtext(&r, "package"), name, (jobject)NULL).l;
        start_activity(&r, act, "android.settings.MANAGE_APP_ALL_FILES_ACCESS_PERMISSION", uri);
    }
    end(env);
    return yes;
}

/* the other app's intent: *action is what it asks for, malloc'd (NULL: nothing) */
static jobject opened(jrun *r, jobject act, char **action)
{
    jobject intent = jcall(r, act, "getIntent", "()Landroid/content/Intent;").l;
    jstring s = intent ? jcall(r, intent, "getAction", "()Ljava/lang/String;").l : NULL;
    *action = s ? cstr(r->env, s) : NULL;
    return intent;
}
#define SEND "android.intent.action.SEND"

int capk_opened_file(capk_app *a, char *name, size_t size)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    snprintf(name, size, "file");
    jrun r = run(env);
    jobject act = a->activity->clazz;
    char *action;
    jobject intent = opened(&r, act, &action), uri = NULL;
    if (action && !strcmp(action, SEND)) {              /* from the share sheet: any object may be there */
        uri = jcall(&r, intent, "getParcelableExtra", "(Ljava/lang/String;)Landroid/os/Parcelable;",
                    jtext(&r, "android.intent.extra.STREAM")).l;
        jclass c = J(FindClass, "android/net/Uri");
        if (!failed(&r, "Uri") && uri && !J(IsInstanceOf, uri, c)) uri = NULL;
    } else if (intent) {
        uri = jcall(&r, intent, "getData", "()Landroid/net/Uri;").l;
    }
    free(action);
    if (!r.ok || !uri) { end(env); return -1; }
    jobject cr = jcall(&r, act, "getContentResolver", "()Landroid/content/ContentResolver;").l;
    jobject file = jcall(&r, cr, "openFileDescriptor",
                         "(Landroid/net/Uri;Ljava/lang/String;)Landroid/os/ParcelFileDescriptor;", uri, jtext(&r, "r")).l;
    int fd = jcall(&r, file, "detachFd", "()I").i;
    if (!r.ok) { end(env); return -2; }
    /* its name: what the other app calls it, or the end of the address */
    jrun q = run(env);
    q.quiet = 1;
    jobject rows = jcall(&q, cr, "query",
        "(Landroid/net/Uri;[Ljava/lang/String;Landroid/os/Bundle;Landroid/os/CancellationSignal;)Landroid/database/Cursor;",
        uri, jstrings(&q, jtext(&q, "_display_name"), NULL), (jobject)NULL, (jobject)NULL).l;
    jstring s = NULL;
    if (q.ok && rows && jcall(&q, rows, "moveToFirst", "()Z").z)
        s = jcall(&q, rows, "getString", "(I)Ljava/lang/String;", (jint)0).l;
    jrun q2 = run(env);
    q2.quiet = 1;
    if (rows) jcall(&q2, rows, "close", "()V");
    if (!s) s = jcall(&q2, uri, "getLastPathSegment", "()Ljava/lang/String;").l;
    char *text = s ? cstr(env, s) : NULL;
    if (text && *text) snprintf(name, size, "%s", text);
    free(text);
    end(env);
    return fd;
}

/* the CharSequence under that name in the intent, malloc'd, or NULL */
static char *extra_text(jrun *r, jobject intent, const char *name)
{
    jobject cs = jcall(r, intent, "getCharSequenceExtra", "(Ljava/lang/String;)Ljava/lang/CharSequence;", jtext(r, name)).l;
    jstring s = cs ? jcall(r, cs, "toString", "()Ljava/lang/String;").l : NULL;
    return s ? cstr(r->env, s) : NULL;
}

char *capk_opened_text(capk_app *a, char *title, size_t size)
{
    enum { LAUNCHED_FROM_HISTORY = 0x00100000 };        /* Intent.FLAG_ACTIVITY_... */
    JNIEnv *env = begin(a);
    if (!env) return NULL;
    if (size) *title = 0;
    jrun r = run(env);
    char *action, *text = NULL;
    jobject intent = opened(&r, a->activity->clazz, &action);
    if (action && !strcmp(action, SEND) && !(jcall(&r, intent, "getFlags", "()I").i & LAUNCHED_FROM_HISTORY)) {
        text = extra_text(&r, intent, "android.intent.extra.TEXT");
        char *subject = text ? extra_text(&r, intent, "android.intent.extra.SUBJECT") : NULL;
        if (subject && size) {
            size_t n = strlen(subject);
            if (n >= size) n = capk_utf8_start(subject, size - 1);
            memcpy(title, subject, n);
            title[n] = 0;
        }
        free(subject);
    }
    free(action);
    end(env);
    return text;
}

/* ------------------------------------------------------------------ the share sheet */

/* the MIME type that the name's ending stands for */
static jstring type_of(jrun *r, const char *path)
{
    const char *dot = strrchr(path, '.');
    jobject map = jstatic(r, "android/webkit/MimeTypeMap", "getSingleton", "()Landroid/webkit/MimeTypeMap;").l;
    jstring s = dot && !strchr(dot, '/') ? jcall(r, map, "getMimeTypeFromExtension",
        "(Ljava/lang/String;)Ljava/lang/String;", jtext(r, dot + 1)).l : NULL;
    return s ? s : jtext(r, "application/octet-stream");
}

/* the sheet with the apps that take the intent, but for this one */
static void share_sheet(jrun *r, jobject act, jobject intent)
{
    JNIEnv *env = r->env;
    jobject sheet = jstatic(r, "android/content/Intent", "createChooser",
        "(Landroid/content/Intent;Ljava/lang/CharSequence;)Landroid/content/Intent;", intent, (jobject)NULL).l;
    jobject self = jcall(r, act, "getComponentName", "()Landroid/content/ComponentName;").l;
    if (!r->ok || !self) return;
    jobjectArray not = J(NewObjectArray, 1, J(GetObjectClass, self), self);
    if (failed(r, "NewObjectArray")) return;
    jcall(r, sheet, "putExtra", "(Ljava/lang/String;[Landroid/os/Parcelable;)Landroid/content/Intent;",
          jtext(r, "android.intent.extra.EXCLUDE_COMPONENTS"), not);
    jcall(r, act, "startActivity", "(Landroid/content/Intent;)V", sheet);
}

/* an intent to send something of that type */
static jobject sending(jrun *r, jstring type)
{
    jobject intent = jnew(r, "android/content/Intent", "(Ljava/lang/String;)V", jtext(r, SEND));
    jcall(r, intent, "setType", "(Ljava/lang/String;)Landroid/content/Intent;", type);
    return intent;
}

int capk_share_text(capk_app *a, const char *text)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jrun r = run(env);
    jobject intent = sending(&r, jtext(&r, "text/plain"));
    jcall(&r, intent, "putExtra", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;",
          jtext(&r, "android.intent.extra.TEXT"), jtext(&r, text));
    share_sheet(&r, a->activity->clazz, intent);
    end(env);
    return r.ok ? 0 : -1;
}

/* the address at which capk.Share gives a file, whose whole path goes to path; NULL if it cannot be read */
static jobject address_of(jrun *r, jobject act, const char *name, char *path, size_t size)
{
    int n = name[0] == '/' ? snprintf(path, size, "%s", name) : snprintf(path, size, "%s/%s", capk__data_dir(), name);
    if (n >= (int)size || access(path, R_OK)) { LOGE("share: cannot read %s", name); r->ok = 0; return NULL; }
    jstring package = jcall(r, act, "getPackageName", "()Ljava/lang/String;").l;
    jstring authority = package ? jcall(r, package, "concat", "(Ljava/lang/String;)Ljava/lang/String;", jtext(r, ".files")).l : NULL;
    const char *const set = "(Ljava/lang/String;)Landroid/net/Uri$Builder;";
    jobject b = jnew(r, "android/net/Uri$Builder", "()V");
    jcall(r, b, "scheme", set, jtext(r, "content"));
    jcall(r, b, "authority", set, authority);
    jcall(r, b, "path", set, jtext(r, path));
    return jcall(r, b, "build", "()Landroid/net/Uri;").l;
}

int capk_share_file(capk_app *a, const char *name)
{
    char path[1024];
    JNIEnv *env = begin(a);
    if (!env) return -1;
    if (J(EnsureLocalCapacity, 32)) { (*env)->ExceptionClear(env); end(env); return -1; }
    jrun r = run(env);
    jobject act = a->activity->clazz, uri = address_of(&r, act, name, path, sizeof path);
    if (!uri) { end(env); return -1; }
    jobject intent = sending(&r, type_of(&r, path));
    jcall(&r, intent, "putExtra", "(Ljava/lang/String;Landroid/os/Parcelable;)Landroid/content/Intent;",
          jtext(&r, "android.intent.extra.STREAM"), uri);
    /* the leave to read it goes with the ClipData, which the sheet needs too, for its preview */
    jobject clip = jstatic(&r, "android/content/ClipData", "newRawUri",
        "(Ljava/lang/CharSequence;Landroid/net/Uri;)Landroid/content/ClipData;", (jobject)NULL, uri).l;
    jcall(&r, intent, "setClipData", "(Landroid/content/ClipData;)V", clip);
    jcall(&r, intent, "addFlags", "(I)Landroid/content/Intent;", (jint)1);      /* FLAG_GRANT_READ_URI_PERMISSION */
    share_sheet(&r, act, intent);
    end(env);
    return r.ok ? 0 : -1;
}

int capk_open_file(capk_app *a, const char *name)
{
    char path[1024];
    JNIEnv *env = begin(a);
    if (!env) return -1;
    if (J(EnsureLocalCapacity, 32)) { (*env)->ExceptionClear(env); end(env); return -1; }
    jrun r = run(env);
    jobject act = a->activity->clazz, uri = address_of(&r, act, name, path, sizeof path);
    if (!uri) { end(env); return -1; }
    jobject intent = jnew(&r, "android/content/Intent", "(Ljava/lang/String;)V", jtext(&r, "android.intent.action.VIEW"));
    jcall(&r, intent, "setDataAndType", "(Landroid/net/Uri;Ljava/lang/String;)Landroid/content/Intent;", uri, type_of(&r, path));
    jcall(&r, intent, "addFlags", "(I)Landroid/content/Intent;", (jint)1);
    jcall(&r, act, "startActivity", "(Landroid/content/Intent;)V", intent);     /* throws if no app takes it */
    end(env);
    return r.ok ? 0 : -1;
}

/* The provider's side (runtime/share.c), on any thread and maybe without an activity: the file whose
   address uri is. What they return is a local reference of the caller's. */
static char *shared_path(jrun *r, jobject uri)
{
    jstring s = jcall(r, uri, "getPath", "()Ljava/lang/String;").l;
    char *path = s ? cstr(r->env, s) : NULL;
    if (!path) r->ok = 0;
    return path;
}

void *capk__share_open(void *jnienv, void *uri)
{
    JNIEnv *env = jnienv;
    if (J(PushLocalFrame, 16) < 0) return NULL;         /* and Java throws */
    jrun r = run(env);
    r.quiet = 1;
    char *path = shared_path(&r, uri);
    jobject file = path ? jnew(&r, "java/io/File", "(Ljava/lang/String;)V", jtext(&r, path)) : NULL;
    jobject fd = jstatic(&r, "android/os/ParcelFileDescriptor", "open", "(Ljava/io/File;I)Landroid/os/ParcelFileDescriptor;",
                         file, (jint)0x10000000).l;     /* MODE_READ_ONLY */
    free(path);
    if (r.ok) return J(PopLocalFrame, fd);
    jthrowable t = J(PopLocalFrame, r.thrown);          /* FileNotFoundException, for the other app */
    if (t) J(Throw, t);
    return NULL;
}

void *capk__share_type(void *jnienv, void *uri)
{
    JNIEnv *env = jnienv;
    if (J(PushLocalFrame, 16) < 0) return NULL;
    jrun r = run(env);
    char *path = shared_path(&r, uri);
    jstring type = path ? type_of(&r, path) : NULL;
    free(path);
    return J(PopLocalFrame, r.ok ? type : NULL);
}

/* a table with one row: the file's name and size, in the columns asked for */
void *capk__share_about(void *jnienv, void *uri, void *columns)
{
    JNIEnv *env = jnienv;
    if (J(PushLocalFrame, 24) < 0) return NULL;
    jrun r = run(env);
    char *path = shared_path(&r, uri);
    if (!columns) columns = jstrings(&r, jtext(&r, "_display_name"), jtext(&r, "_size"));
    jobject table = jnew(&r, "android/database/MatrixCursor", "([Ljava/lang/String;)V", columns);
    jsize n = r.ok ? J(GetArrayLength, columns) : 0;
    jclass c = J(FindClass, "java/lang/Object");
    jobjectArray row = failed(&r, "Object") ? NULL : J(NewObjectArray, n, c, NULL);
    if (failed(&r, "NewObjectArray")) row = NULL;
    for (jsize i = 0; i < n && r.ok; i++) {
        jstring column = J(GetObjectArrayElement, columns, i);
        char *name = column ? cstr(env, column) : NULL;
        struct statx st;
        jobject value = NULL;
        if (name && !strcmp(name, "_display_name")) value = jtext(&r, strrchr(path, '/') ? strrchr(path, '/') + 1 : path);
        else if (name && !strcmp(name, "_size") && !statx(AT_FDCWD, path, 0, STATX_SIZE, &st))
            value = jstatic(&r, "java/lang/Long", "valueOf", "(J)Ljava/lang/Long;", (jlong)st.stx_size).l;
        free(name);
        if (value) J(SetObjectArrayElement, row, i, value);
        J(DeleteLocalRef, value);
        J(DeleteLocalRef, column);
    }
    jcall(&r, table, "addRow", "([Ljava/lang/Object;)V", row);
    free(path);
    return J(PopLocalFrame, r.ok ? table : NULL);
}

/* ------------------------------------------------------------------ screen readers */

/* runtime/access.c has the nodes. The activity's view, on which nothing is drawn, hands Android a
   capk.Nodes, which it asks about each node and tells what to do with it. */
static struct {
    capk_app *app;
    ANativeActivity *owner;
    jobject view, nodes, manager;           /* nodes: once it was asked for */
    int id;                                 /* the node the reader is at */
    int hover, touch;                       /* the node under the finger; touches explore the screen */
    uint32_t color;                         /* the frame around the node */
    int thick, left, top;                   /* where the window is on the screen */
    int pending;
    int64_t last;                           /* when Android was last told of a change */
    capk_timer tell, lift;
    float x, y;                             /* a finger held down for the reader */
    int64_t down;
} reader;

enum { HOST = -1 };                         /* the view itself: AccessibilityNodeProvider.HOST_VIEW_ID */
enum { EV_CLICKED = 1, EV_LONG = 2, EV_TEXT = 0x10, EV_SELECT = 0x2000, EV_ENTER = 0x80, EV_EXIT = 0x100, EV_CONTENT = 0x800, EV_SCROLLED = 0x1000,
       EV_FOCUSED = 0x8000, EV_CLEARED = 0x10000 };
enum { DO_FOCUS = 1, DO_CLICK = 0x10, DO_LONG = 0x20, DO_READ = 0x40, DO_LEAVE = 0x80, DO_FORWARD = 0x1000,
       DO_BACK = 0x2000, DO_SELECT = 0x20000, DO_TEXT = 0x200000 };

static const capk__node *node_of(int id)
{
    int n;
    const capk__node *all = capk__access_nodes(&n);
    for (int i = 0; i < n; i++) if (all[i].id == id) return &all[i];
    return NULL;
}
static const char *node_class(const capk__node *n)
{
    static const char *const names[] = { "android.view.View", "android.widget.TextView", "android.widget.Button",
        "android.widget.ImageView", "android.widget.EditText", "android.widget.ScrollView", "android.widget.SeekBar" };
    return n->kind & (CAPK_ON | CAPK_OFF) ? "android.widget.Switch" : names[(n->kind & 15) <= CAPK_SLIDER ? n->kind & 15 : 0];
}

static jobject new_event(jrun *r, int type, const capk__node *n, int id)
{
    jobject e = jstatic(r, "android/view/accessibility/AccessibilityEvent", "obtain",
                        "(I)Landroid/view/accessibility/AccessibilityEvent;", (jint)type).l;
    jcall(r, e, "setPackageName", "(Ljava/lang/CharSequence;)V",
          jcall(r, app_ctx, "getPackageName", "()Ljava/lang/String;").l);
    jcall(r, e, "setClassName", "(Ljava/lang/CharSequence;)V", jtext(r, n ? node_class(n) : "android.view.View"));
    jcall(r, e, "setSource", "(Landroid/view/View;I)V", reader.view, (jint)id);
    if (n && type != EV_SCROLLED)
        jcall(r, jcall(r, e, "getText", "()Ljava/util/List;").l, "add", "(Ljava/lang/Object;)Z", jtext(r, n->label));
    return e;
}
static void send_event(jrun *r, jobject e)
{
    jobject up = jcall(r, reader.view, "getParent", "()Landroid/view/ViewParent;").l;
    if (up) jcall(r, up, "requestSendAccessibilityEvent",
                  "(Landroid/view/View;Landroid/view/accessibility/AccessibilityEvent;)Z", reader.view, e);
}

/* the reader hears that something happened to node id, or HOST */
static void tell_reader(JNIEnv *env, int type, int id, int change)
{
    if (!reader.view || J(PushLocalFrame, 16) < 0) return;
    jrun r = run(env);
    if (jcall(&r, reader.manager, "isEnabled", "()Z").z) {
        const capk__node *n = node_of(id);
        jobject e = new_event(&r, type, n, id);
        if (change) jcall(&r, e, "setContentChangeTypes", "(I)V", (jint)change);
        if (n && type == EV_SCROLLED) {
            jcall(&r, e, "setScrollable", "(Z)V", (jint)1);
            jcall(&r, e, "setScrollY", "(I)V", (jint)n->at);
            jcall(&r, e, "setMaxScrollY", "(I)V", (jint)n->most);
        }
        send_event(&r, e);
    }
    J(PopLocalFrame, NULL);
}

/* the user typed, or moved the cursor: with an old text, that became the field's label */
void capk__access_typed(const capk__node *n, const char *old)
{
    JNIEnv *env = reader.app && reader.app->keyboard_up ? begin(reader.app) : NULL;
    if (!env) return;
    jrun r = run(env);
    if (jcall(&r, reader.manager, "isEnabled", "()Z").z) {
        jobject e = new_event(&r, old ? EV_TEXT : EV_SELECT, n, n->id);
        int all = units(n->label, (int)strlen(n->label));
        if (old) {
            int from = 0, a = (int)strlen(old), b = (int)strlen(n->label);
            while (old[from] && old[from] == n->label[from]) from++;
            while (from && (old[from] & 0xc0) == 0x80) from--;
            while (a > from && b > from && old[a - 1] == n->label[b - 1]) { a--; b--; }
            while ((old[a] & 0xc0) == 0x80 || (n->label[b] & 0xc0) == 0x80) { a++; b++; }
            int first = units(old, from);
            jcall(&r, e, "setBeforeText", "(Ljava/lang/CharSequence;)V", jtext(&r, old));
            jcall(&r, e, "setFromIndex", "(I)V", (jint)first);
            jcall(&r, e, "setRemovedCount", "(I)V", (jint)(units(old, a) - first));
            jcall(&r, e, "setAddedCount", "(I)V", (jint)(units(n->label, b) - first));
        } else {
            jcall(&r, e, "setFromIndex", "(I)V", (jint)units(n->label, n->edit->sel));
            jcall(&r, e, "setToIndex", "(I)V", (jint)units(n->label, n->edit->cur));
            jcall(&r, e, "setItemCount", "(I)V", (jint)all);
        }
        send_event(&r, e);
    }
    end(env);
}

/* what changed on the screen, a few times a second at most: an app may draw 60 frames in one */
static void tell_changes(void *data)
{
    (void)data;
    JNIEnv *env = begin(reader.app);
    if (!env) return;
    int n, all = reader.pending;
    capk__node *nodes = capk__access_nodes(&n);
    for (int i = 0; i < n; i++) {
        int was = nodes[i].was;
        nodes[i].was = 0;
        if (was & CAPK__MOVED && (nodes[i].kind & 15) == CAPK_SLIDER) was |= CAPK__SAYS;
        else if (was & CAPK__MOVED) tell_reader(env, EV_SCROLLED, nodes[i].id, 0);
        /* CONTENT_CHANGE_TYPE_TEXT, _CONTENT_DESCRIPTION */
        if (was & CAPK__SAYS && (nodes[i].id == reader.id || nodes[i].kind & CAPK_LIVE))
            tell_reader(env, EV_CONTENT, nodes[i].id, 2 | 4 | 64);              /* _STATE_DESCRIPTION */
    }
    if (all) tell_reader(env, EV_CONTENT, HOST, 1);             /* CONTENT_CHANGE_TYPE_SUBTREE */
    reader.pending = 0;
    reader.last = capk_now_ns();
    end(env);
}

void capk__access_changed(capk_app *a, int changed)
{
    int n;
    const capk__node *nodes = capk__access_nodes(&n);
    reader.app = a;
    reader.pending |= changed;
    for (int i = 0; i < n && !changed; i++) changed = nodes[i].was;
    if (!changed || reader.tell.on) return;
    int64_t ms = 150 - (capk_now_ns() - reader.last) / 1000000;
    capk_timer_start(&reader.tell, ms > 1 ? (int)ms : 1, tell_changes, NULL);
}

void capk__access_ring(int *id, uint32_t *color, int *thick)
{
    *id = reader.id;
    *color = reader.color;
    *thick = reader.thick;
}

int capk_access_touch(const capk_app *a)
{
    (void)a;
    return reader.nodes && reader.touch;
}

void capk__access_open(capk_app *a)
{
    JNIEnv *env = begin(a);
    if (!env) return;
    jrun r = run(env);
    if (reader.view && reader.owner != a->activity) {
        J(DeleteGlobalRef, reader.view);
        J(DeleteGlobalRef, reader.nodes);
        reader.view = reader.nodes = NULL;
        reader.id = reader.hover = 0;
        capk__access = NULL;                /* until Android asks again */
    }
    if (!reader.view) {
        jobject content = jcall(&r, a->activity->clazz, "findViewById", "(I)Landroid/view/View;", (jint)0x01020002).l;
        jobject view = jcall(&r, content, "getChildAt", "(I)Landroid/view/View;", (jint)0).l;
        if (!reader.manager) reader.manager = keep(&r, service(&r, app_ctx, "accessibility"));
        jobject access = own_object(&r, a->activity->clazz, "capk.Access");
        jcall(&r, view, "setAccessibilityDelegate", "(Landroid/view/View$AccessibilityDelegate;)V", access);
        /* the window's title bar is there too, under what the app draws: nobody is to find it */
        jobject around = jcall(&r, content, "getParent", "()Landroid/view/ViewParent;").l;
        jint n = jcall(&r, around, "getChildCount", "()I").i;
        for (jint i = 0; i < n && r.ok; i++) {
            jobject v = jcall(&r, around, "getChildAt", "(I)Landroid/view/View;", i).l;
            if (!J(IsSameObject, v, content)) jcall(&r, v, "setVisibility", "(I)V", (jint)4);       /* INVISIBLE */
        }
        if (r.ok) { reader.view = keep(&r, view); reader.owner = a->activity; reader.app = a; }
    }
    if (reader.view) reader.touch = jcall(&r, reader.manager, "isTouchExplorationEnabled", "()Z").z;
    end(env);
}

/* From here on Android calls, on the main thread. The first time, a frame is drawn at once, for the
   nodes to be there. */
jobject capk__access_provider(JNIEnv *env, jobject view)
{
    if (!reader.view || !J(IsSameObject, view, reader.view)) return NULL;
    if (!reader.nodes) {
        jrun r = run(env);
        reader.nodes = keep(&r, own_object(&r, app_ctx, "capk.Nodes"));
        reader.color = 0xff000000u | (uint32_t)jcall(&r, reader.manager, "getAccessibilityFocusColor", "()I").i;
        reader.color = RGB(reader.color >> 16 & 255, reader.color >> 8 & 255, reader.color & 255);
        reader.thick = jcall(&r, reader.manager, "getAccessibilityFocusStrokeWidth", "()I").i;
        reader.touch = jcall(&r, reader.manager, "isTouchExplorationEnabled", "()Z").z;
        LOGI("access: a screen reader or the like asks what is on the screen");
        capk__access_begin();
        capk__draw();
    }
    return J(NewLocalRef, reader.nodes);
}

#define INFO "android/view/accessibility/AccessibilityNodeInfo"
static void add_action(jrun *r, jobject info, int action) { jcall(r, info, "addAction", "(I)V", (jint)action); }
static void set_flag(jrun *r, jobject info, const char *name, int on) { jcall(r, info, name, "(Z)V", (jint)!!on); }

static jobject host_info(jrun *r)
{
    JNIEnv *env = r->env;
    jobject info = jstatic(r, INFO, "obtain", "(Landroid/view/View;)L" INFO ";", reader.view).l;
    jcall(r, reader.view, "onInitializeAccessibilityNodeInfo", "(L" INFO ";)V", info);
    jintArray at = J(NewIntArray, 2);
    jint xy[2] = { 0, 0 };
    jcall(r, decor_view(r, reader.app), "getLocationOnScreen", "([I)V", at);
    if (r->ok) J(GetIntArrayRegion, at, 0, 2, xy);
    reader.left = xy[0];
    reader.top = xy[1];
    int n;
    const capk__node *all = capk__access_nodes(&n);
    for (int i = 0; i < n; i++)
        if (!all[i].parent) jcall(r, info, "addChild", "(Landroid/view/View;I)V", reader.view, (jint)all[i].id);
    return info;
}

jobject capk__access_info(JNIEnv *env, int id)
{
    if (!reader.view || !reader.app->activity || J(PushLocalFrame, 32) < 0) return NULL;
    jrun r = run(env);
    if (id == HOST) {
        jobject host = host_info(&r);
        return J(PopLocalFrame, r.ok ? host : NULL);
    }
    const capk__node *n = node_of(id);
    if (!n) return J(PopLocalFrame, NULL);
    int kind = n->kind & 15, taps = kind == CAPK_BUTTON || kind == CAPK_FIELD;
    jobject info = jstatic(&r, INFO, "obtain", "(Landroid/view/View;I)L" INFO ";", reader.view, (jint)id).l;
    jobject box = jnew(&r, "android/graphics/Rect", "(IIII)V", (jint)n->box.x + reader.left, (jint)n->box.y + reader.top,
                       (jint)n->box.x + n->box.w + reader.left, (jint)n->box.y + n->box.h + reader.top);
    jcall(&r, info, "setBoundsInScreen", "(Landroid/graphics/Rect;)V", box);
    if (n->parent) jcall(&r, info, "setParent", "(Landroid/view/View;I)V", reader.view, (jint)n->parent);
    else jcall(&r, info, "setParent", "(Landroid/view/View;)V", reader.view);
    jcall(&r, info, "setPackageName", "(Ljava/lang/CharSequence;)V", jcall(&r, app_ctx, "getPackageName", "()Ljava/lang/String;").l);
    jcall(&r, info, "setClassName", "(Ljava/lang/CharSequence;)V", jtext(&r, node_class(n)));
    if (*n->label) {
        const char *set = kind == CAPK_PICTURE ? "setContentDescription" : "setText";
        jcall(&r, info, set, "(Ljava/lang/CharSequence;)V", jtext(&r, n->label));
    }
    set_flag(&r, info, "setEnabled", 1);
    set_flag(&r, info, "setVisibleToUser", 1);
    set_flag(&r, info, "setImportantForAccessibility", 1);
    set_flag(&r, info, "setAccessibilityFocused", id == reader.id);
    set_flag(&r, info, "setClickable", taps);
    set_flag(&r, info, "setSelected", n->kind & CAPK_CHOSEN);
    if (n->kind & (CAPK_ON | CAPK_OFF)) {
        set_flag(&r, info, "setCheckable", 1);
        set_flag(&r, info, "setChecked", n->kind & CAPK_ON);
    }
    if (n->kind & CAPK_LIVE) jcall(&r, info, "setLiveRegion", "(I)V", (jint)1);         /* polite */
    add_action(&r, info, id == reader.id ? DO_LEAVE : DO_READ);
    if (taps) add_action(&r, info, DO_CLICK);
    if (n->kind & CAPK_HOLD) { set_flag(&r, info, "setLongClickable", 1); add_action(&r, info, DO_LONG); }
    if (kind == CAPK_FIELD) {
        int at = units(n->label, n->edit->cur), from = units(n->label, n->edit->sel);
        set_flag(&r, info, "setEditable", 1);
        set_flag(&r, info, "setFocusable", 1);
        set_flag(&r, info, "setFocused", reader.app->keyboard_up);
        set_flag(&r, info, "setMultiLine", !n->edit->enter);
        jcall(&r, info, "setTextSelection", "(II)V", (jint)from, (jint)at);
        add_action(&r, info, DO_FOCUS);
        add_action(&r, info, DO_TEXT);
        add_action(&r, info, DO_SELECT);
    }
    if (kind == CAPK_SLIDER) {
        jobject range = jnew(&r, INFO "$RangeInfo", "(IFFF)V", (jint)2, 0.0, 100.0, n->at / 10.0);     /* percent */
        jcall(&r, info, "setRangeInfo", "(L" INFO "$RangeInfo;)V", range);
        if (n->value) jcall(&r, info, "setStateDescription", "(Ljava/lang/CharSequence;)V", jtext(&r, n->value));
        if (n->at < n->most) add_action(&r, info, DO_FORWARD);
        if (n->at > 0) add_action(&r, info, DO_BACK);
    }
    if (kind == CAPK_LIST) {
        set_flag(&r, info, "setScrollable", 1);
        if (n->at < n->most) add_action(&r, info, DO_FORWARD);
        if (n->at > 0) add_action(&r, info, DO_BACK);
        int count;
        const capk__node *all = capk__access_nodes(&count);
        for (int i = 0; i < count; i++)
            if (all[i].parent == id) jcall(&r, info, "addChild", "(Landroid/view/View;I)V", reader.view, (jint)all[i].id);
    }
    return J(PopLocalFrame, r.ok ? info : NULL);
}

jobject capk__access_focus(JNIEnv *env, int which)
{
    int n;
    const capk__node *all = capk__access_nodes(&n);
    if (which == 2) return node_of(reader.id) ? capk__access_info(env, reader.id) : NULL;       /* FOCUS_ACCESSIBILITY */
    for (int i = 0; i < n; i++)
        if ((all[i].kind & 15) == CAPK_FIELD && reader.app->keyboard_up) return capk__access_info(env, all[i].id);
    return NULL;
}

/* a touch, for the app's own app_input: t in ms, as Android's events have it */
static void touch(JNIEnv *env, int action, int64_t t, float x, float y)
{
    if (J(PushLocalFrame, 16) < 0) return;
    jrun r = run(env);
    jobject e = jstatic(&r, "android/view/MotionEvent", "obtain", "(JJIFFI)Landroid/view/MotionEvent;", (jlong)reader.down,
                        (jlong)t, (jint)action, (jdouble)x, (jdouble)y, (jint)0).l;
    jcall(&r, e, "setSource", "(I)V", (jint)AINPUT_SOURCE_TOUCHSCREEN);
    const AInputEvent *own = r.ok ? AMotionEvent_fromJava(env, e) : NULL;
    if (own) {
        capk__input(own);
        AInputEvent_release(own);
    }
    J(PopLocalFrame, NULL);
}
static int64_t start_touch(void) { return reader.down = capk_now_ns() / 1000000; }

static void lift(void *data)
{
    (void)data;
    JNIEnv *env = begin(reader.app);
    if (!env) return;
    touch(env, AMOTION_EVENT_ACTION_UP, capk_now_ns() / 1000000, reader.x, reader.y);
    end(env);
}

/* a finger moves the list by most of its height; it holds still at the end, for the list to stop there */
static void drag(JNIEnv *env, const capk__node *n, int forward)
{
    float x = (float)n->box.x + (float)n->box.w / 2, y = (float)n->box.y + (float)n->box.h / 2;
    float by = (float)(forward ? -1 : 1), slop = by * (float)capk_dp(reader.app, 24), far = by * (float)n->box.h * 0.85f;
    int64_t t = start_touch();
    touch(env, AMOTION_EVENT_ACTION_DOWN, t, x, y);
    touch(env, AMOTION_EVENT_ACTION_MOVE, t + 10, x, y + slop);
    touch(env, AMOTION_EVENT_ACTION_MOVE, t + 20, x, y + slop + far);
    touch(env, AMOTION_EVENT_ACTION_MOVE, t + 300, x, y + slop + far);
    touch(env, AMOTION_EVENT_ACTION_UP, t + 600, x, y + slop + far);
}

/* a tap on the slider's bar, a tenth further along */
static void slide(JNIEnv *env, const capk__node *n, int up)
{
    int at = n->at + (up ? 100 : -100);
    float x = (float)n->box.x + (float)(n->box.w - 1) * (float)(at < 0 ? 0 : at > 1000 ? 1000 : at) / 1000, y = (float)n->box.y + (float)n->box.h / 2;
    touch(env, AMOTION_EVENT_ACTION_DOWN, start_touch(), x, y);
    touch(env, AMOTION_EVENT_ACTION_UP, reader.down + 30, x, y);
}

static int argument(jrun *r, jobject args, const char *name, int otherwise)
{
    return args ? jcall(r, args, "getInt", "(Ljava/lang/String;I)I", jtext(r, name), (jint)otherwise).i : otherwise;
}

int capk__access_do(JNIEnv *env, int id, int action, jobject args)
{
    if (!reader.view || !reader.app->activity) return 0;
    if (id == HOST) {
        jrun r = run(env);
        return jcall(&r, reader.view, "performAccessibilityAction", "(ILandroid/os/Bundle;)Z", (jint)action, args).z;
    }
    const capk__node *n = node_of(id);
    if (!n) return 0;
    int kind = n->kind & 15, old = reader.id;
    capk_edit *e = n->edit;
    jrun r = run(env);
    switch (action) {
    case DO_READ:
        if (id == old) return 0;
        reader.id = id;
        if (node_of(old)) tell_reader(env, EV_CLEARED, old, 0);
        tell_reader(env, EV_FOCUSED, id, 0);
        capk_redraw(reader.app);
        return 1;
    case DO_LEAVE:
        if (id != old) return 0;
        reader.id = 0;
        tell_reader(env, EV_CLEARED, id, 0);
        capk_redraw(reader.app);
        return 1;
    case DO_FOCUS:
        if (kind != CAPK_FIELD || reader.app->keyboard_up) return 0;
        /* fall through */
    case DO_CLICK:
    case DO_LONG:
        if (kind != CAPK_BUTTON && kind != CAPK_FIELD && action != DO_LONG) return 0;
        if (action == DO_LONG && !(n->kind & CAPK_HOLD)) return 0;
        if (reader.lift.on) { capk_timer_stop(&reader.lift); lift(NULL); }      /* the last tap */
        if (!(n = node_of(id))) return 0;
        reader.x = (float)n->box.x + (float)n->box.w / 2;
        reader.y = (float)n->box.y + (float)n->box.h / 2;
        if (kind == CAPK_FIELD) {                       /* its end: the cursor goes there */
            reader.x = (float)(n->box.x + n->box.w - 2);
            reader.y = (float)(n->box.y + n->box.h - 2);
        }
        touch(env, AMOTION_EVENT_ACTION_DOWN, start_touch(), reader.x, reader.y);
        capk_timer_start(&reader.lift, action == DO_LONG ? 800 : 80, lift, NULL);
        tell_reader(env, action == DO_LONG ? EV_LONG : EV_CLICKED, id, 0);
        return 1;
    case DO_FORWARD:
    case DO_BACK:
        if ((kind != CAPK_LIST && kind != CAPK_SLIDER) || (action == DO_FORWARD ? n->at >= n->most : n->at <= 0)) return 0;
        if (kind == CAPK_LIST) drag(env, n, action == DO_FORWARD);
        else slide(env, n, action == DO_FORWARD);
        return 1;
    case DO_TEXT: {
        if (!e) return 0;
        jobject text = args ? jcall(&r, args, "getCharSequence", "(Ljava/lang/String;)Ljava/lang/CharSequence;",
                                    jtext(&r, "ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE")).l : NULL;
        jobject plain = text ? jcall(&r, text, "toString", "()Ljava/lang/String;").l : NULL;
        char *s = plain && r.ok ? cstr(env, plain) : strdup("");
        if (!s) return 0;
        capk_edit_select(reader.app, e, 0, (int)strlen(e->text));
        capk_edit_insert(reader.app, e, s);
        free(s);
        capk_redraw(reader.app);
        return r.ok;
    }
    case DO_SELECT: {
        if (!e) return 0;
        int all = units(e->text, (int)strlen(e->text));
        int from = argument(&r, args, "ACTION_ARGUMENT_SELECTION_START_INT", all);
        int to = argument(&r, args, "ACTION_ARGUMENT_SELECTION_END_INT", all);
        if (from < 0 || to < 0 || from > all || to > all || !r.ok) return 0;
        capk_edit_select(reader.app, e, bytes(e->text, from), bytes(e->text, to));
        capk_redraw(reader.app);
        return 1;
    }
    }
    return 0;
}

/* test mode (tests/device_test.c): what a screen reader would do, through the same classes. what is
   ACTION|LABEL or ACTION|LABEL|TEXT: the first node whose label starts so, or without one the first list, gets
   that action. */
void capk__access_test(capk_app *a, const char *what)
{
    JNIEnv *env = begin(a);
    if (!env) return;
    jrun r = run(env);
    jcall(&r, reader.view, "getAccessibilityNodeProvider", "()Landroid/view/accessibility/AccessibilityNodeProvider;");
    char *label = NULL, *s = strdup(what);
    int action = s ? (int)strtol(s, &label, 0) : 0, n, id = 0;
    if (label && *label == '|') label++;
    char *text = label ? strchr(label, '|') : NULL;
    if (text) *text++ = 0;
    const capk__node *all = capk__access_nodes(&n);
    for (int i = 0; i < n && !id; i++)
        if (label && (*label ? !strncmp(all[i].label, label, strlen(label)) : (all[i].kind & 15) == CAPK_LIST)) id = all[i].id;
    jobject args = NULL;
    if (text) {
        args = jnew(&r, "android/os/Bundle", "()V");
        jcall(&r, args, "putCharSequence", "(Ljava/lang/String;Ljava/lang/CharSequence;)V",
              jtext(&r, "ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE"), jtext(&r, text));
    }
    int done = id ? jcall(&r, reader.nodes, "performAction", "(IILandroid/os/Bundle;)Z", (jint)id, (jint)action, args).z : -1;
    LOGI("test: did %d", r.ok ? done : -2);
    free(s);
    end(env);
}

/* A finger that explores the screen comes as a mouse that hovers. Views see to this themselves, but
   the app takes its window's events, and so has to tell the reader what the finger is on. */
int capk__access_hover(capk_app *a, const AInputEvent *e)
{
    int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    if (action != AMOTION_EVENT_ACTION_HOVER_ENTER && action != AMOTION_EVENT_ACTION_HOVER_MOVE
        && action != AMOTION_EVENT_ACTION_HOVER_EXIT) return 0;
    JNIEnv *env = reader.nodes ? begin(a) : NULL;
    if (!env) return 0;
    jrun r = run(env);
    if (action == AMOTION_EVENT_ACTION_HOVER_ENTER)
        reader.touch = jcall(&r, reader.manager, "isTouchExplorationEnabled", "()Z").z;
    if (reader.touch) {
        int old = reader.hover;
        reader.hover = action == AMOTION_EVENT_ACTION_HOVER_EXIT ? 0 : capk__access_at(AMotionEvent_getX(e, 0), AMotionEvent_getY(e, 0));
        if (old != reader.hover) {
            if (reader.hover) tell_reader(env, EV_ENTER, reader.hover, 0);
            if (old && node_of(old)) tell_reader(env, EV_EXIT, old, 0);
        }
    }
    end(env);
    return reader.touch;
}
