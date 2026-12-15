/* capk JNI helpers: Android features that only have Java APIs, called through JNI. Every capk
 * callback runs on the activity's main thread, whose JNIEnv is activity->env, so no thread
 * is attached. Each helper works inside its own local reference frame, and a Java exception
 * is logged (with its stack trace) and cleared, so a failed call returns an error instead of
 * killing the app. */
#include "capk.h"
#include <android/asset_manager_jni.h>
#include <android/choreographer.h>
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

/* lookups pass NULL along, so a chain of them needs one check at the end */
static jclass cls(JNIEnv *env, const char *name)
{
    jclass c = J(FindClass, name);
    return threw(env, name) ? NULL : c;
}
static jmethodID method(JNIEnv *env, jclass c, const char *name, const char *sig)
{
    if (!c) return NULL;
    jmethodID m = J(GetMethodID, c, name, sig);
    return threw(env, name) ? NULL : m;
}
static jmethodID static_method(JNIEnv *env, jclass c, const char *name, const char *sig)
{
    if (!c) return NULL;
    jmethodID m = J(GetStaticMethodID, c, name, sig);
    return threw(env, name) ? NULL : m;
}
/* an object's method, by the object's own class */
static jmethodID method_of(JNIEnv *env, jobject o, const char *name, const char *sig)
{
    return o ? method(env, J(GetObjectClass, o), name, sig) : NULL;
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
    for (size_t i = 0; i < n;) {
        unsigned c = (unsigned char)s[i], len = c < 0x80 ? 1 : c >> 5 == 6 ? 2 : c >> 4 == 14 ? 3
                                                       : c >> 3 == 30 ? 4 : 0;
        unsigned cp = len == 1 ? c : len == 2 ? c & 0x1f : len == 3 ? c & 0x0f : c & 0x07;
        unsigned j = 1;
        for (; len && j < len && i + j < n && ((unsigned char)s[i + j] & 0xc0) == 0x80; j++)
            cp = cp << 6 | ((unsigned char)s[i + j] & 0x3f);
        static const unsigned min[5] = { 0, 0, 0x80, 0x800, 0x10000 };
        if (!len || j < len || cp < min[len] || cp > 0x10ffff || (cp >= 0xd800 && cp < 0xe000)) {
            u[k++] = 0xfffd;
            i += j > 1 ? j : 1;
            continue;
        }
        if (cp >= 0x10000) {
            u[k++] = (jchar)(0xd800 | (cp - 0x10000) >> 10);
            u[k++] = (jchar)(0xdc00 | (cp & 0x3ff));
        } else {
            u[k++] = (jchar)cp;
        }
        i += len;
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
        if (cp < 0x80) s[k++] = (char)cp;
        else if (cp < 0x800) { s[k++] = (char)(0xc0 | cp >> 6); s[k++] = (char)(0x80 | (cp & 0x3f)); }
        else if (cp < 0x10000) {
            s[k++] = (char)(0xe0 | cp >> 12); s[k++] = (char)(0x80 | (cp >> 6 & 0x3f));
            s[k++] = (char)(0x80 | (cp & 0x3f));
        } else {                                   /* 2 UTF-16 units -> 4 bytes: fits */
            s[k++] = (char)(0xf0 | cp >> 18); s[k++] = (char)(0x80 | (cp >> 12 & 0x3f));
            s[k++] = (char)(0x80 | (cp >> 6 & 0x3f)); s[k++] = (char)(0x80 | (cp & 0x3f));
        }
    }
    s[k] = 0;
    free(u);
    return s;
}

/* context.getSystemService(name) */
static jobject service_of(JNIEnv *env, jobject ctx, const char *name)
{
    jmethodID get = method_of(env, ctx, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
    jstring n = get ? jstr(env, name) : NULL;
    if (!n) return NULL;
    jobject s = J(CallObjectMethod, ctx, get, n);
    return threw(env, "getSystemService") ? NULL : s;
}

static jobject service(JNIEnv *env, capk_app *a, const char *name)
{
    return service_of(env, a->activity->clazz, name);
}

/* activity.getWindow().getDecorView() */
static jobject decor_view(JNIEnv *env, capk_app *a)
{
    jobject act = a->activity->clazz;
    jmethodID gw = method_of(env, act, "getWindow", "()Landroid/view/Window;");
    jobject w = gw ? J(CallObjectMethod, act, gw) : NULL;
    if (!gw || threw(env, "getWindow") || !w) return NULL;
    jmethodID gd = method_of(env, w, "getDecorView", "()Landroid/view/View;");
    jobject v = gd ? J(CallObjectMethod, w, gd) : NULL;
    return !gd || threw(env, "getDecorView") ? NULL : v;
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
    jobject act = a->activity->clazz;
    jmethodID gr = method_of(env, act, "getResources", "()Landroid/content/res/Resources;");
    jobject res = gr ? J(CallObjectMethod, act, gr) : NULL;
    if (gr && threw(env, "getResources")) res = NULL;
    jmethodID ga = res ? method_of(env, res, "getAssets",
                                   "()Landroid/content/res/AssetManager;") : NULL;
    jobject am = ga ? J(CallObjectMethod, res, ga) : NULL;
    if (ga && threw(env, "getAssets")) am = NULL;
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
    jobject act = a->activity->clazz;
    jmethodID gw = method_of(env, act, "getWindow", "()Landroid/view/Window;");
    jobject w = gw ? J(CallObjectMethod, act, gw) : NULL;
    if (gw && threw(env, "getWindow")) w = NULL;
    jmethodID gc = w ? method_of(env, w, "getInsetsController",
                                 "()Landroid/view/WindowInsetsController;") : NULL;
    jobject ic = gc ? J(CallObjectMethod, w, gc) : NULL;
    if (gc && threw(env, "getInsetsController")) ic = NULL;
    jmethodID set = ic ? method_of(env, ic, "setSystemBarsAppearance", "(II)V") : NULL;
    int ret = -1;
    if (set) {
        jint mask = LIGHT_STATUS_BARS | LIGHT_NAVIGATION_BARS;
        J(CallVoidMethod, ic, set, light ? mask : 0, mask);
        ret = threw(env, "setSystemBarsAppearance") ? -1 : 0;
    }
    end(env);
    return ret;
}

/* ------------------------------------------------------------------ the helpers */

void capk_toast(capk_app *a, const char *text)
{
    JNIEnv *env = begin(a);
    if (!env) return;
    jclass toast = cls(env, "android/widget/Toast");
    jmethodID make = static_method(env, toast, "makeText",
        "(Landroid/content/Context;Ljava/lang/CharSequence;I)Landroid/widget/Toast;");
    jmethodID show = method(env, toast, "show", "()V");
    jstring s = make && show ? jstr(env, text) : NULL;
    if (s) {
        jint duration = strlen(text) > 40;            /* LENGTH_SHORT, or LENGTH_LONG */
        jobject t = J(CallStaticObjectMethod, toast, make, a->activity->clazz, s, duration);
        if (!threw(env, "Toast.makeText")) {
            J(CallVoidMethod, t, show);
            threw(env, "Toast.show");
        }
    }
    end(env);
}

int capk_vibrate(capk_app *a, int ms)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    int ret = -1;
    jobject vib = service(env, a, "vibrator");
    jclass fx = cls(env, "android/os/VibrationEffect");
    jmethodID one = static_method(env, fx, "createOneShot", "(JI)Landroid/os/VibrationEffect;");
    jmethodID vibrate = method_of(env, vib, "vibrate", "(Landroid/os/VibrationEffect;)V");
    /* Android 13+: say it is media vibration. With no usage it counts as touch feedback, which
       the phone's settings may turn off (and do on the Pixel 8 this was tested on) */
    jclass va = a->activity->sdkVersion >= 33 ? cls(env, "android/os/VibrationAttributes") : NULL;
    jmethodID for_usage = static_method(env, va, "createForUsage", "(I)Landroid/os/VibrationAttributes;");
    jmethodID vibrate_as = for_usage ? method_of(env, vib, "vibrate",
        "(Landroid/os/VibrationEffect;Landroid/os/VibrationAttributes;)V") : NULL;
    jfieldID media = vibrate_as ? J(GetStaticFieldID, va, "USAGE_MEDIA", "I") : NULL;
    if (vibrate_as && threw(env, "USAGE_MEDIA")) media = NULL;
    if (one && vibrate) {
        jobject e = J(CallStaticObjectMethod, fx, one, (jlong)ms, (jint)-1);   /* default strength */
        jobject attr = NULL;
        int ok = !threw(env, "VibrationEffect.createOneShot");
        if (ok && media) {
            attr = J(CallStaticObjectMethod, va, for_usage, J(GetStaticIntField, va, media));
            if (threw(env, "createForUsage")) attr = NULL;
        }
        if (ok) {
            if (attr) J(CallVoidMethod, vib, vibrate_as, e, attr);
            else J(CallVoidMethod, vib, vibrate, e);
            if (threw(env, "Vibrator.vibrate"))
                LOGE("vibrating needs <uses-permission android:name=\"android.permission.VIBRATE\"/>");
            else
                ret = 0;
        }
    }
    end(env);
    return ret;
}

int capk_clipboard_set(capk_app *a, const char *text)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    int ret = -1;
    jobject cm = service(env, a, "clipboard");
    jclass clip = cls(env, "android/content/ClipData");
    jmethodID plain = static_method(env, clip, "newPlainText",
        "(Ljava/lang/CharSequence;Ljava/lang/CharSequence;)Landroid/content/ClipData;");
    jmethodID set = method_of(env, cm, "setPrimaryClip", "(Landroid/content/ClipData;)V");
    jstring label = plain && set ? jstr(env, "text") : NULL, s = label ? jstr(env, text) : NULL;
    if (s) {
        jobject c = J(CallStaticObjectMethod, clip, plain, label, s);
        if (!threw(env, "ClipData.newPlainText")) {
            J(CallVoidMethod, cm, set, c);
            ret = threw(env, "setPrimaryClip") ? -1 : 0;
        }
    }
    end(env);
    return ret;
}

char *capk_clipboard_get(capk_app *a)
{
    JNIEnv *env = begin(a);
    if (!env) return NULL;
    char *ret = NULL;
    jobject clip, item, cs;
    jstring s;
    jint n;
    jmethodID count, item_at, coerce, str;
    jobject cm = service(env, a, "clipboard");
    jmethodID get = method_of(env, cm, "getPrimaryClip", "()Landroid/content/ClipData;");
    if (!get) goto out;
    clip = J(CallObjectMethod, cm, get);
    if (threw(env, "getPrimaryClip") || !clip) goto out;      /* an empty clipboard */
    count = method_of(env, clip, "getItemCount", "()I");
    item_at = method_of(env, clip, "getItemAt", "(I)Landroid/content/ClipData$Item;");
    if (!count || !item_at) goto out;
    n = J(CallIntMethod, clip, count);
    if (threw(env, "getItemCount") || n < 1) goto out;
    item = J(CallObjectMethod, clip, item_at, (jint)0);
    if (threw(env, "getItemAt") || !item) goto out;
    /* coerceToText: also turns a copied link or intent into text */
    coerce = method_of(env, item, "coerceToText", "(Landroid/content/Context;)Ljava/lang/CharSequence;");
    if (!coerce) goto out;
    cs = J(CallObjectMethod, item, coerce, a->activity->clazz);
    if (threw(env, "coerceToText") || !cs) goto out;
    str = method_of(env, cs, "toString", "()Ljava/lang/String;");
    if (!str) goto out;
    s = J(CallObjectMethod, cs, str);
    if (!threw(env, "toString") && s) ret = cstr(env, s);
out:
    end(env);
    return ret;
}

int capk_open_url(capk_app *a, const char *url)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    int ret = -1;
    jobject uri, intent;
    jstring u, view;
    jobject act = a->activity->clazz;
    jclass uri_c = cls(env, "android/net/Uri"), intent_c = cls(env, "android/content/Intent");
    jmethodID parse = static_method(env, uri_c, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
    jmethodID init = method(env, intent_c, "<init>", "(Ljava/lang/String;Landroid/net/Uri;)V");
    jmethodID start = method_of(env, act, "startActivity", "(Landroid/content/Intent;)V");
    if (!parse || !init || !start) goto out;
    if (!(u = jstr(env, url)) || !(view = jstr(env, "android.intent.action.VIEW"))) goto out;
    uri = J(CallStaticObjectMethod, uri_c, parse, u);
    if (threw(env, "Uri.parse")) goto out;
    intent = J(NewObject, intent_c, init, view, uri);
    if (threw(env, "new Intent")) goto out;
    J(CallVoidMethod, act, start, intent);         /* no app for it: ActivityNotFoundException */
    ret = threw(env, "startActivity") ? -1 : 0;
out:
    end(env);
    return ret;
}

int capk_media_scan(capk_app *a, const char *path)
{
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    int ret = -1;
    jclass scanner = cls(env, "android/media/MediaScannerConnection");
    jclass str = cls(env, "java/lang/String");
    jmethodID scan = static_method(env, scanner, "scanFile",
        "(Landroid/content/Context;[Ljava/lang/String;[Ljava/lang/String;"
        "Landroid/media/MediaScannerConnection$OnScanCompletedListener;)V");
    jstring p = scan && str ? jstr(env, path) : NULL;
    jobjectArray paths = p ? J(NewObjectArray, 1, str, p) : NULL;
    if (paths && !threw(env, "NewObjectArray")) {
        /* the scan runs on a thread of the framework's; no listener, no MIME types (guessed) */
        J(CallStaticVoidMethod, scanner, scan, ctx, paths, NULL, NULL);
        ret = threw(env, "MediaScannerConnection.scanFile") ? -1 : 0;
    }
    end(env);
    return ret;
}

int capk_key_char(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_KEY) return 0;
    JNIEnv *env = begin(a);
    if (!env) return 0;
    int ret = 0;
    /* KeyCharacterMap.load(deviceId).get(keyCode, metaState), as KeyEvent.getUnicodeChar does */
    jclass kcm = cls(env, "android/view/KeyCharacterMap");
    jmethodID load = static_method(env, kcm, "load", "(I)Landroid/view/KeyCharacterMap;");
    jmethodID get = method(env, kcm, "get", "(II)I");
    if (load && get) {
        jobject map = J(CallStaticObjectMethod, kcm, load, (jint)AInputEvent_getDeviceId(e));
        if (!threw(env, "KeyCharacterMap.load")) {
            jint c = J(CallIntMethod, map, get, (jint)AKeyEvent_getKeyCode(e),
                       (jint)AKeyEvent_getMetaState(e));
            if (!threw(env, "KeyCharacterMap.get")) ret = c & 0x7fffffff;   /* drop the dead-key bit */
        }
    }
    end(env);
    return ret;
}

/* ------------------------------------------------------------------ the on-screen keyboard */

/* A keyboard types into a text field. With none (NativeActivity has none) it falls back to a
   basic mode that sends key events, and what has no key (an accented letter, an emoji) is
   lost. So while the keyboard is up, a hidden EditText has the focus (it is never drawn:
   NativeActivity draws the whole window itself). Every frame, whatever was typed into it is
   taken out and given to the app; backspace on the empty field, and a hardware keyboard's keys,
   still come as key events. */
static jobject edit;                     /* global reference */
static ANativeActivity *edit_owner;      /* the activity it was added to */
static capk_app *text_app;
static capk_text_fn *text_fn;
static intptr_t text_gen;                /* bumped to cancel the per-frame check */
static int text_on;
static int kb_seen;                      /* the keyboard has been seen up since it was shown */

static jobject make_edit(JNIEnv *env, capk_app *a)
{
    jobject act = a->activity->clazz;
    jclass ec = cls(env, "android/widget/EditText");
    jclass lc = cls(env, "android/view/ViewGroup$LayoutParams");
    jmethodID init = method(env, ec, "<init>", "(Landroid/content/Context;)V");
    jmethodID type = method(env, ec, "setInputType", "(I)V");
    jmethodID lp_init = method(env, lc, "<init>", "(II)V");
    jmethodID add = method_of(env, act, "addContentView",
                              "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V");
    if (!init || !type || !lp_init || !add) return NULL;
    jobject e = J(NewObject, ec, init, act);
    if (threw(env, "new EditText")) return NULL;
    /* TYPE_CLASS_TEXT | TYPE_TEXT_FLAG_MULTI_LINE | TYPE_TEXT_FLAG_NO_SUGGESTIONS: enter types
       "\n", and keyboards commit each character rather than composing whole words */
    J(CallVoidMethod, e, type, (jint)(0x1 | 0x20000 | 0x80000));
    if (threw(env, "setInputType")) return NULL;
    jobject lp = J(NewObject, lc, lp_init, (jint)1, (jint)1);
    if (threw(env, "new LayoutParams")) return NULL;
    J(CallVoidMethod, act, add, e, lp);
    if (threw(env, "addContentView")) return NULL;
    return J(NewGlobalRef, e);
}

/* move what was typed into the field to the app, unless the keyboard is still composing */
static void take_text(void)
{
    JNIEnv *env = begin(text_app);
    if (!env) return;
    char *s = NULL;
    jobject ed, str;
    jint n, composing;
    jclass bic = cls(env, "android/view/inputmethod/BaseInputConnection");
    jmethodID comp = static_method(env, bic, "getComposingSpanStart", "(Landroid/text/Spannable;)I");
    jmethodID get = method_of(env, edit, "getText", "()Landroid/text/Editable;");
    if (!comp || !get) goto out;
    ed = J(CallObjectMethod, edit, get);
    if (threw(env, "getText") || !ed) goto out;
    composing = J(CallStaticIntMethod, bic, comp, ed);
    if (threw(env, "getComposingSpanStart") || composing >= 0) goto out;
    jmethodID len = method_of(env, ed, "length", "()I");
    jmethodID ts = method_of(env, ed, "toString", "()Ljava/lang/String;");
    jmethodID clear = method_of(env, ed, "clear", "()V");
    if (!len || !ts || !clear) goto out;
    n = J(CallIntMethod, ed, len);
    if (threw(env, "length") || n < 1) goto out;
    str = J(CallObjectMethod, ed, ts);
    if (threw(env, "toString") || !str) goto out;
    J(CallVoidMethod, ed, clear);
    if (!threw(env, "clear")) s = cstr(env, str);
out:
    end(env);
    if (s && text_fn) text_fn(text_app, s);
    free(s);
}

/* how far up from the window's bottom the on-screen keyboard reaches, in pixels: 0 while it
   is hidden, -1 if that cannot be read */
static int ime_height(JNIEnv *env, capk_app *a)
{
    jobject decor = decor_view(env, a);
    jmethodID root = method_of(env, decor, "getRootWindowInsets", "()Landroid/view/WindowInsets;");
    jobject ins = root ? J(CallObjectMethod, decor, root) : NULL;
    if (!root || threw(env, "getRootWindowInsets") || !ins) return -1;
    /* insets.getInsets(Type.ime()).bottom */
    jclass type = cls(env, "android/view/WindowInsets$Type");
    jmethodID ime = static_method(env, type, "ime", "()I");
    jmethodID get = method_of(env, ins, "getInsets", "(I)Landroid/graphics/Insets;");
    if (!ime || !get) return -1;
    jint mask = J(CallStaticIntMethod, type, ime);
    if (threw(env, "Type.ime")) return -1;
    jobject in = J(CallObjectMethod, ins, get, mask);
    if (threw(env, "WindowInsets.getInsets") || !in) return -1;
    jfieldID f = J(GetFieldID, J(GetObjectClass, in), "bottom", "I");
    if (threw(env, "bottom")) return -1;
    return J(GetIntField, in, f);
}

/* Every frame while the keyboard is up: hand over what was typed, and follow the keyboard's
   height. The user can close the keyboard without the app hearing of it (BACK goes to the
   keyboard, and so does its own hide button), so once it has been up and is gone, it is down. */
static void on_text_frame(int64_t t, void *gen)
{
    (void)t;
    if ((intptr_t)gen != text_gen) return;          /* cancelled */
    capk_app *a = text_app;
    if (edit && text_fn) take_text();
    if ((intptr_t)gen != text_gen) return;          /* text_fn hid the keyboard */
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

void capk_keyboard(capk_app *a, int show, capk_text_fn *fn)
{
    JNIEnv *env = begin(a);
    if (!env) return;
    int done = 0;
    capk_on_lifecycle(on_lifecycle);
    if (edit && edit_owner != a->activity) { J(DeleteGlobalRef, edit); edit = NULL; }
    if (show && fn && !edit) { edit = make_edit(env, a); edit_owner = a->activity; }
    text_app = a;
    text_fn = fn;
    text_on = show && fn && edit;
    a->keyboard_up = show;
    if (!show) a->keyboard_height = 0;
    kb_seen = 0;
    text_check(show);

    jobject imm = service(env, a, "input_method"), decor = imm ? decor_view(env, a) : NULL;
    if (imm && show) {
        /* the field takes the focus; without one, ask on the root view: newer Android (17 on a
           Pixel 8) serves input there and ignores ANativeActivity_showSoftInput's request */
        jobject target = text_on ? edit : decor;
        jmethodID focus = text_on ? method_of(env, edit, "requestFocus", "()Z") : NULL;
        if (focus) { J(CallBooleanMethod, edit, focus); threw(env, "requestFocus"); }
        jmethodID m = target ? method_of(env, imm, "showSoftInput", "(Landroid/view/View;I)Z") : NULL;
        if (m) {
            done = J(CallBooleanMethod, imm, m, target, (jint)0);
            if (threw(env, "showSoftInput")) done = 0;
        }
    } else if (decor) {
        jmethodID tok = method_of(env, decor, "getWindowToken", "()Landroid/os/IBinder;");
        jmethodID m = method_of(env, imm, "hideSoftInputFromWindow", "(Landroid/os/IBinder;I)Z");
        jobject t = tok && m ? J(CallObjectMethod, decor, tok) : NULL;
        if (tok && m && !threw(env, "getWindowToken") && t) {
            done = J(CallBooleanMethod, imm, m, t, (jint)0);
            if (threw(env, "hideSoftInputFromWindow")) done = 0;
        }
        jmethodID unfocus = edit ? method_of(env, edit, "clearFocus", "()V") : NULL;
        if (unfocus) { J(CallVoidMethod, edit, unfocus); threw(env, "clearFocus"); }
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
    int ret = -1, v[4] = { 0, 0, 0, 0 };         /* left, top, right, bottom */
    jobject decor = decor_view(env, a);
    jmethodID root = method_of(env, decor, "getRootWindowInsets", "()Landroid/view/WindowInsets;");
    jobject ins = root ? J(CallObjectMethod, decor, root) : NULL;
    if (root && !threw(env, "getRootWindowInsets") && ins) {
        /* insets.getInsets(Type.systemBars() | Type.displayCutout()) */
        jclass type = cls(env, "android/view/WindowInsets$Type");
        jmethodID bars = static_method(env, type, "systemBars", "()I");
        jmethodID cut = static_method(env, type, "displayCutout", "()I");
        jmethodID get = method_of(env, ins, "getInsets", "(I)Landroid/graphics/Insets;");
        jint mask = 0;
        if (bars && cut && get) {
            mask = J(CallStaticIntMethod, type, bars);
            if (threw(env, "systemBars")) mask = 0;
            else mask |= J(CallStaticIntMethod, type, cut);
            if (mask && threw(env, "displayCutout")) mask = 0;
        }
        jobject in = mask ? J(CallObjectMethod, ins, get, mask) : NULL;
        if (mask && !threw(env, "WindowInsets.getInsets") && in) {
            static const char *f[4] = { "left", "top", "right", "bottom" };
            jclass ic = J(GetObjectClass, in);
            ret = 0;
            for (int i = 0; i < 4 && !ret; i++) {
                jfieldID id = J(GetFieldID, ic, f[i], "I");
                if (threw(env, f[i])) ret = -1;
                else v[i] = J(GetIntField, in, id);
            }
        }
    }
    end(env);
    if (ret) return -1;
    a->safe_left = v[0]; a->safe_top = v[1]; a->safe_right = v[2]; a->safe_bottom = v[3];
    return 0;
}

/* how far the screen is turned from the device's natural orientation: getDisplay().
   getRotation(). Turning a phone straight from one landscape to the other changes neither the
   size nor the configuration, so ask each time. */
int capk__display_rotation(capk_app *a)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jobject act = a->activity->clazz;
    jmethodID gd = method_of(env, act, "getDisplay", "()Landroid/view/Display;");
    jobject d = gd ? J(CallObjectMethod, act, gd) : NULL;
    if (gd && threw(env, "getDisplay")) d = NULL;
    jmethodID gr = method_of(env, d, "getRotation", "()I");
    jint r = gr ? J(CallIntMethod, d, gr) : -1;
    if (gr && threw(env, "getRotation")) r = -1;
    end(env);
    return r >= 0 && r <= 3 ? r * 90 : -1;
}

/* ------------------------------------------------------------------ permissions */

int capk_permission(capk_app *a, const char *name, int ask)
{
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return 0;
    int granted = 0;
    jmethodID check = method_of(env, ctx, "checkSelfPermission", "(Ljava/lang/String;)I");
    jstring s = check ? jstr(env, name) : NULL;
    if (s) {
        jint r = J(CallIntMethod, ctx, check, s);
        granted = !threw(env, "checkSelfPermission") && r == 0;     /* PERMISSION_GRANTED */
    }
    if (s && !granted && ask && a->activity) {
        /* the answer comes to onRequestPermissionsResult, which NativeActivity ignores: ask
           again with ask 0 when it matters, as after the next onResume */
        jobject act = a->activity->clazz;
        jmethodID req = method_of(env, act, "requestPermissions", "([Ljava/lang/String;I)V");
        jclass sc = cls(env, "java/lang/String");
        jobjectArray names = req && sc ? J(NewObjectArray, 1, sc, s) : NULL;
        if (names && !threw(env, "NewObjectArray")) {
            J(CallVoidMethod, act, req, names, (jint)1);
            threw(env, "requestPermissions");
        }
    }
    end(env);
    return granted;
}

/* ------------------------------------------------------------------ notifications */

#define PI_FLAGS (0x04000000 | 0x08000000)          /* FLAG_IMMUTABLE | FLAG_UPDATE_CURRENT */

/* new Intent(action or NULL), for this app's class `name` */
static jobject intent_for(JNIEnv *env, jobject ctx, const char *action, const char *name)
{
    jclass ic = cls(env, "android/content/Intent");
    jmethodID init0 = method(env, ic, "<init>", "()V");
    jmethodID act = method(env, ic, "setAction", "(Ljava/lang/String;)Landroid/content/Intent;");
    jmethodID cname = method(env, ic, "setClassName",
                             "(Landroid/content/Context;Ljava/lang/String;)Landroid/content/Intent;");
    jstring n = init0 && act && cname ? jstr(env, name) : NULL;
    jstring ac = n && action ? jstr(env, action) : NULL;
    if (!n || (action && !ac)) return NULL;
    jobject in = J(NewObject, ic, init0);
    if (threw(env, "new Intent")) return NULL;
    if (ac) J(CallObjectMethod, in, act, ac);
    J(CallObjectMethod, in, cname, ctx, n);
    return threw(env, "Intent") ? NULL : in;
}

/* a PendingIntent that opens the app as its launcher icon does: its task comes to the front,
   or the app starts */
static jobject open_app(JNIEnv *env, jobject ctx)
{
    jobject in = intent_for(env, ctx, "android.intent.action.MAIN", "android.app.NativeActivity");
    jclass ic = cls(env, "android/content/Intent"), pic = cls(env, "android/app/PendingIntent");
    jmethodID cat = method(env, ic, "addCategory", "(Ljava/lang/String;)Landroid/content/Intent;");
    jmethodID flags = method(env, ic, "setFlags", "(I)Landroid/content/Intent;");
    jmethodID get = static_method(env, pic, "getActivity",
        "(Landroid/content/Context;ILandroid/content/Intent;I)Landroid/app/PendingIntent;");
    jstring launcher = in && cat ? jstr(env, "android.intent.category.LAUNCHER") : NULL;
    if (!launcher || !flags || !get) return NULL;
    J(CallObjectMethod, in, cat, launcher);
    /* NEW_TASK | CLEAR_TOP | SINGLE_TOP: the app's activity comes back, however its task began
       (from the launcher or not); only a closed app gets a new one */
    J(CallObjectMethod, in, flags, (jint)(0x10000000 | 0x04000000 | 0x20000000));
    if (threw(env, "Intent")) return NULL;
    jobject pi = J(CallStaticObjectMethod, pic, get, ctx, (jint)0, in, (jint)PI_FLAGS);
    return threw(env, "PendingIntent.getActivity") ? NULL : pi;
}

/* obj.name(args), for the methods whose result is not needed (the builders return themselves).
   The call matches the return type, which CheckJNI (on for debuggable apps) insists on. */
static void call(JNIEnv *env, jobject obj, const char *name, const char *sig, ...)
{
    jmethodID m = method_of(env, obj, name, sig);
    if (!m) return;
    va_list ap;
    va_start(ap, sig);
    if (sig[strlen(sig) - 1] == 'V') J(CallVoidMethodV, obj, m, ap);
    else J(CallObjectMethodV, obj, m, ap);
    va_end(ap);
    threw(env, name);
}

/* the two channels: one for what runs, and one that rings like an alarm. The first has the
   default importance but no sound or vibration: a low importance would make its notifications
   "silent", which the lock screen may hide. (A channel's importance is fixed when it is first
   made, hence the id capk.running, not the earlier capk.status.) */
static int channel(JNIEnv *env, jobject nm, int alert)
{
    jclass cc = cls(env, "android/app/NotificationChannel");
    jmethodID init = method(env, cc, "<init>", "(Ljava/lang/String;Ljava/lang/CharSequence;I)V");
    jmethodID create = method_of(env, nm, "createNotificationChannel",
                                 "(Landroid/app/NotificationChannel;)V");
    jstring id = init && create ? jstr(env, alert ? "capk.alert" : "capk.running") : NULL;
    jstring name = id ? jstr(env, alert ? "Alerts" : "Running") : NULL;
    if (!name) return -1;
    jobject ch = J(NewObject, cc, init, id, name, (jint)(alert ? 4 : 3));  /* IMPORTANCE_HIGH, _DEFAULT */
    if (threw(env, "new NotificationChannel")) return -1;
    if (alert) {
        /* the alarm sound (or the notification sound, where no alarm sound is set), played as
           an alarm: it sounds in Do Not Disturb's alarms-only mode, at the alarm volume */
        jclass rm = cls(env, "android/media/RingtoneManager");
        jmethodID uri_of = static_method(env, rm, "getDefaultUri", "(I)Landroid/net/Uri;");
        jobject uri = uri_of ? J(CallStaticObjectMethod, rm, uri_of, (jint)4) : NULL;    /* TYPE_ALARM */
        if (uri_of && !threw(env, "getDefaultUri") && !uri)
            uri = J(CallStaticObjectMethod, rm, uri_of, (jint)2);                       /* TYPE_NOTIFICATION */
        jclass ab = cls(env, "android/media/AudioAttributes$Builder");
        jmethodID ab_init = method(env, ab, "<init>", "()V");
        jobject b = ab_init ? J(NewObject, ab, ab_init) : NULL;
        if (b && !threw(env, "new AudioAttributes.Builder")) {
            call(env, b, "setUsage", "(I)Landroid/media/AudioAttributes$Builder;", (jint)4);  /* ALARM */
            call(env, b, "setContentType", "(I)Landroid/media/AudioAttributes$Builder;", (jint)4);
            jmethodID build = method_of(env, b, "build", "()Landroid/media/AudioAttributes;");
            jobject attr = build ? J(CallObjectMethod, b, build) : NULL;
            if (build && !threw(env, "AudioAttributes.build") && uri)
                call(env, ch, "setSound", "(Landroid/net/Uri;Landroid/media/AudioAttributes;)V", uri, attr);
        }
        call(env, ch, "enableVibration", "(Z)V", (jboolean)1);
        call(env, ch, "setBypassDnd", "(Z)V", (jboolean)1);  /* if the user allows it in settings */
    } else {
        call(env, ch, "setSound", "(Landroid/net/Uri;Landroid/media/AudioAttributes;)V", NULL, NULL);
        call(env, ch, "enableVibration", "(Z)V", (jboolean)0);
        call(env, ch, "setShowBadge", "(Z)V", (jboolean)0);
    }
    call(env, ch, "setLockscreenVisibility", "(I)V", (jint)1);    /* VISIBILITY_PUBLIC */
    J(CallVoidMethod, nm, create, ch);
    return threw(env, "createNotificationChannel") ? -1 : 0;
}

/* the small icon: the app's canvas (only its alpha counts), or the launcher icon */
static jobject small_icon(JNIEnv *env, jobject ctx, const capk_canvas *c)
{
    jclass ic = cls(env, "android/graphics/drawable/Icon");
    if (!ic) return NULL;
    if (!c) {
        jmethodID info = method_of(env, ctx, "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
        jobject ai = info ? J(CallObjectMethod, ctx, info) : NULL;
        if (!ai || threw(env, "getApplicationInfo")) return NULL;
        jfieldID f = J(GetFieldID, J(GetObjectClass, ai), "icon", "I");
        jmethodID res = static_method(env, ic, "createWithResource",
                                      "(Landroid/content/Context;I)Landroid/graphics/drawable/Icon;");
        if (threw(env, "ApplicationInfo.icon") || !f || !res) return NULL;
        jobject r = J(CallStaticObjectMethod, ic, res, ctx, J(GetIntField, ai, f));
        return threw(env, "Icon.createWithResource") ? NULL : r;
    }
    jint n = c->w * c->h;
    jint *argb = malloc((size_t)n * sizeof *argb);
    jintArray arr = argb ? J(NewIntArray, n) : NULL;
    if (!arr) { free(argb); threw(env, "NewIntArray"); return NULL; }
    for (int y = 0; y < c->h; y++)
        for (int x = 0; x < c->w; x++) {
            uint32_t p = c->px[y * c->stride + x];                    /* 0xAABBGGRR */
            argb[y * c->w + x] = (jint)((p & 0xff00ff00u) | (p & 0xff) << 16 | (p >> 16 & 0xff));
        }
    J(SetIntArrayRegion, arr, 0, n, argb);
    free(argb);
    jclass bc = cls(env, "android/graphics/Bitmap"), cc = cls(env, "android/graphics/Bitmap$Config");
    jfieldID f = cc ? J(GetStaticFieldID, cc, "ARGB_8888", "Landroid/graphics/Bitmap$Config;") : NULL;
    if (cc && threw(env, "ARGB_8888")) f = NULL;
    jmethodID make = static_method(env, bc, "createBitmap",
        "([IIILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
    jmethodID with = static_method(env, ic, "createWithBitmap",
                                   "(Landroid/graphics/Bitmap;)Landroid/graphics/drawable/Icon;");
    if (!f || !make || !with) return NULL;
    jobject bmp = J(CallStaticObjectMethod, bc, make, arr, (jint)c->w, (jint)c->h,
                    J(GetStaticObjectField, cc, f));
    if (threw(env, "Bitmap.createBitmap")) return NULL;
    jobject r = J(CallStaticObjectMethod, ic, with, bmp);
    return threw(env, "Icon.createWithBitmap") ? NULL : r;
}

/* a CLOCK_BOOTTIME time as wall-clock milliseconds, which notifications take */
static jlong wall_ms(int64_t boot)
{
    struct timespec b, w;
    clock_gettime(CLOCK_BOOTTIME, &b);
    clock_gettime(CLOCK_REALTIME, &w);
    int64_t now_boot = (int64_t)b.tv_sec * 1000000000 + b.tv_nsec;
    return (jlong)((int64_t)w.tv_sec * 1000 + w.tv_nsec / 1000000 + (boot - now_boot) / 1000000);
}

int capk_notify(capk_app *a, int id, const capk_notice *n)
{
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    int ret = -1;
    jobject nm = service_of(env, ctx, "notification");
    jclass bc = cls(env, "android/app/Notification$Builder");
    jmethodID init = method(env, bc, "<init>", "(Landroid/content/Context;Ljava/lang/String;)V");
    jmethodID build = method(env, bc, "build", "()Landroid/app/Notification;");
    jmethodID post = method_of(env, nm, "notify", "(ILandroid/app/Notification;)V");
    jstring chan = init && build && post ? jstr(env, n->alert ? "capk.alert" : "capk.running") : NULL;
    jstring title = chan ? jstr(env, n->title ? n->title : "") : NULL;
    jstring text = title && n->text ? jstr(env, n->text) : NULL;
    jobject icon = title ? small_icon(env, ctx, n->icon) : NULL, open = icon ? open_app(env, ctx) : NULL;
    if (!open || channel(env, nm, n->alert)) goto out;
    jobject b = J(NewObject, bc, init, ctx, chan);
    if (threw(env, "new Notification.Builder")) goto out;
#define B(name, sig, ...) call(env, b, name, "(" sig ")Landroid/app/Notification$Builder;", __VA_ARGS__)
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
        jstring cat = jstr(env, "alarm");
        if (cat) B("setCategory", "Ljava/lang/String;", cat);
        B("setFullScreenIntent", "Landroid/app/PendingIntent;Z", open, (jboolean)1);
        B("setAutoCancel", "Z", (jboolean)1);
    } else {
        B("setOngoing", "Z", (jboolean)1);
        B("setOnlyAlertOnce", "Z", (jboolean)1);
        /* Android 16+: ask for a status bar chip, as the Clock app's timers have (it needs
           <uses-permission android:name="android.permission.POST_PROMOTED_NOTIFICATIONS"/>) */
        if (sdk >= 36) B("setRequestPromotedOngoing", "Z", (jboolean)1);
    }
#undef B
    jobject note = J(CallObjectMethod, b, build);
    if (threw(env, "Notification.Builder.build")) goto out;
    if (n->alert) {                     /* FLAG_INSISTENT: the sound repeats until it is seen */
        jfieldID f = J(GetFieldID, J(GetObjectClass, note), "flags", "I");
        if (!threw(env, "Notification.flags") && f) J(SetIntField, note, f, J(GetIntField, note, f) | 4);
    }
    J(CallVoidMethod, nm, post, (jint)id, note);
    ret = threw(env, "NotificationManager.notify") ? -1 : 0;
out:
    end(env);
    return ret;
}

void capk_notify_cancel(capk_app *a, int id)
{
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return;
    jobject nm = service_of(env, ctx, "notification");
    jmethodID cancel = method_of(env, nm, "cancel", "(I)V");
    if (cancel) {
        J(CallVoidMethod, nm, cancel, (jint)id);
        threw(env, "NotificationManager.cancel");
    }
    end(env);
}

/* ------------------------------------------------------------------ waking up */

/* The receiver: a framework class that ignores what it gets, so the app needs no code of its
   own for it. The broadcast is what counts: it thaws the process, whose looper then runs. */
#define WAKE_RECEIVER "android.appwidget.AppWidgetProvider"

int capk_wake_at(capk_app *a, int64_t when)
{
    jobject ctx;
    JNIEnv *env = begin_ctx(a, &ctx);
    if (!env) return -1;
    int ret = -1;
    jobject am = service_of(env, ctx, "alarm");
    jobject in = am ? intent_for(env, ctx, NULL, WAKE_RECEIVER) : NULL;
    jclass pic = cls(env, "android/app/PendingIntent");
    jmethodID get = static_method(env, pic, "getBroadcast",
        "(Landroid/content/Context;ILandroid/content/Intent;I)Landroid/app/PendingIntent;");
    jobject pi = in && get ? J(CallStaticObjectMethod, pic, get, ctx, (jint)0, in, (jint)PI_FLAGS) : NULL;
    if (!pi || threw(env, "PendingIntent.getBroadcast")) goto out;
    if (!when) {
        jmethodID cancel = method_of(env, am, "cancel", "(Landroid/app/PendingIntent;)V");
        if (cancel) {
            J(CallVoidMethod, am, cancel, pi);
            ret = threw(env, "AlarmManager.cancel") ? -1 : 0;
        }
        goto out;
    }
    /* exact needs USE_EXACT_ALARM (or SCHEDULE_EXACT_ALARM granted); without it, an inexact
       alarm, which can come minutes late */
    int exact = 1;
    jmethodID can = method_of(env, am, "canScheduleExactAlarms", "()Z");
    if (can) {
        exact = J(CallBooleanMethod, am, can);
        if (threw(env, "canScheduleExactAlarms")) exact = 0;
        if (!exact) LOGE("wake: no exact alarms: add <uses-permission "
                         "android:name=\"android.permission.USE_EXACT_ALARM\"/>");
    }
    jmethodID set = method_of(env, am, exact ? "setExactAndAllowWhileIdle" : "setAndAllowWhileIdle",
                              "(IJLandroid/app/PendingIntent;)V");
    if (set) {   /* ELAPSED_REALTIME_WAKEUP: SystemClock.elapsedRealtime() is CLOCK_BOOTTIME */
        J(CallVoidMethod, am, set, (jint)2, (jlong)(when / 1000000), pi);
        ret = threw(env, "AlarmManager.set") ? -1 : 0;
    }
out:
    end(env);
    return ret;
}

int capk_lock_screen(capk_app *a, int show)
{
    JNIEnv *env = begin(a);
    if (!env) return -1;
    jobject act = a->activity->clazz;
    jmethodID shown = method_of(env, act, "setShowWhenLocked", "(Z)V");
    jmethodID wake = method_of(env, act, "setTurnScreenOn", "(Z)V");
    int ret = -1;
    if (shown && wake) {
        J(CallVoidMethod, act, shown, (jboolean)(show != 0));
        J(CallVoidMethod, act, wake, (jboolean)(show != 0));
        ret = threw(env, "setShowWhenLocked") ? -1 : 0;
    }
    end(env);
    return ret;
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
    jmethodID read, write, flush, close;
};
#define TLS_BUF 16384

int capk__tls_ready(capk_app *a)
{
    JNIEnv *env = begin(a);                          /* keeps the JavaVM for the worker */
    if (env) end(env);
    return vm ? 0 : -1;
}

/* the pending exception, cleared, as a message in err: what it was is found down its causes */
static void why_in(JNIEnv *env, jthrowable e, const char *host, char *err, size_t n);
static void why(JNIEnv *env, const char *host, char *err, size_t n)
{
    jthrowable e = (*env)->ExceptionOccurred(env);
    (*env)->ExceptionClear(env);
    snprintf(err, n, "TLS: failed with %s", host);
    if (!e || J(PushLocalFrame, 64) < 0) { (*env)->ExceptionClear(env); return; }
    why_in(env, e, host, err, n);
    J(PopLocalFrame, NULL);
}
static void why_in(JNIEnv *env, jthrowable e, const char *host, char *err, size_t n)
{
    static const struct { const char *cls, *say; } kinds[] = {
        { "java/net/UnknownHostException", "cannot look up %s" },
        { "java/net/SocketTimeoutException", "timed out with %s" },
        { "java/net/ConnectException", "cannot connect to %s" },
        { "java/net/NoRouteToHostException", "cannot connect to %s" },
        { "java/security/cert/CertificateException", "TLS: bad certificate from %s" },
        { "java/security/cert/CertPathValidatorException", "TLS: certificate of %s not trusted" },
    };                                    /* the last of these in the causes says it */
    jclass T = (*env)->FindClass(env, "java/lang/Throwable");
    jmethodID cause = T ? (*env)->GetMethodID(env, T, "getCause", "()Ljava/lang/Throwable;") : NULL;
    jmethodID str = T ? (*env)->GetMethodID(env, T, "toString", "()Ljava/lang/String;") : NULL;
    if ((*env)->ExceptionCheck(env) || !cause || !str) { (*env)->ExceptionClear(env); return; }
    int kind = -1;
    jthrowable root = e;
    for (int depth = 0; e && depth < 8; depth++) {
        for (int k = 0; k < (int)(sizeof kinds / sizeof *kinds); k++) {
            jclass c = (*env)->FindClass(env, kinds[k].cls);
            if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); continue; }
            if ((*env)->IsInstanceOf(env, e, c) && (kind < 0 || k > kind)) kind = k;
        }
        root = e;
        e = (*env)->CallObjectMethod(env, e, cause);
        if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); e = NULL; }
    }
    jstring s = (*env)->CallObjectMethod(env, root, str);
    char *msg = s && !(*env)->ExceptionCheck(env) ? cstr(env, s) : NULL;
    (*env)->ExceptionClear(env);
    int k = 0;
    if (kind >= 0) k = snprintf(err, n, kinds[kind].say, host);
    else k = snprintf(err, n, "TLS: failed with %s", host);
    if (msg && kind != 0 && kind != 1 && k > 0 && (size_t)k < n)   /* lookups, timeouts: clear */
        snprintf(err + k, n - (size_t)k, " (%s)", msg);
    free(msg);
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
    jobject plain = NULL, sock = NULL;
#define OK(x) ((x), !(*env)->ExceptionCheck(env))
    jclass Socket = J(FindClass, "java/net/Socket");
    jclass Addr = Socket ? J(FindClass, "java/net/InetSocketAddress") : NULL;
    jclass Factory = Addr ? J(FindClass, "javax/net/ssl/SSLSocketFactory") : NULL;
    jclass Https = Factory ? J(FindClass, "javax/net/ssl/HttpsURLConnection") : NULL;
    jclass Ssl = Https ? J(FindClass, "javax/net/ssl/SSLSocket") : NULL;
    jclass Session = Ssl ? J(FindClass, "javax/net/ssl/SSLSession") : NULL;
    jclass Verifier = Session ? J(FindClass, "javax/net/ssl/HostnameVerifier") : NULL;
    jclass In = Verifier ? J(FindClass, "java/io/InputStream") : NULL;
    jclass Out = In ? J(FindClass, "java/io/OutputStream") : NULL;
    if (!Out) goto failed;
    jmethodID close = J(GetMethodID, Socket, "close", "()V");
    if (!OK(plain = J(NewObject, Socket, J(GetMethodID, Socket, "<init>", "()V")))) goto failed;
    jstring jhost = jstr(env, host);
    jobject addr = jhost ? J(NewObject, Addr, J(GetMethodID, Addr, "<init>", "(Ljava/lang/String;I)V"),
                             jhost, (jint)port) : NULL;
    if ((*env)->ExceptionCheck(env) || !addr) goto failed;
    if (!OK(J(CallVoidMethod, plain, J(GetMethodID, Socket, "connect", "(Ljava/net/SocketAddress;I)V"),
              addr, (jint)timeout_ms)))
        goto failed;
    if (!OK(J(CallVoidMethod, plain, J(GetMethodID, Socket, "setSoTimeout", "(I)V"), (jint)timeout_ms)))
        goto failed;
    jobject factory;
    if (!OK(factory = J(CallStaticObjectMethod, Factory,
                        J(GetStaticMethodID, Factory, "getDefault", "()Ljavax/net/SocketFactory;"))))
        goto failed;
    if (!OK(sock = J(CallObjectMethod, factory,
                     J(GetMethodID, Factory, "createSocket",
                       "(Ljava/net/Socket;Ljava/lang/String;IZ)Ljava/net/Socket;"),
                     plain, jhost, (jint)port, JNI_TRUE)))
        goto failed;
    if (!OK(J(CallVoidMethod, sock, J(GetMethodID, Ssl, "startHandshake", "()V")))) goto failed;
    jobject session, verifier;
    if (!OK(session = J(CallObjectMethod, sock,
                        J(GetMethodID, Ssl, "getSession", "()Ljavax/net/ssl/SSLSession;"))))
        goto failed;
    if (!OK(verifier = J(CallStaticObjectMethod, Https,
                         J(GetStaticMethodID, Https, "getDefaultHostnameVerifier",
                           "()Ljavax/net/ssl/HostnameVerifier;"))))
        goto failed;
    jboolean match = J(CallBooleanMethod, verifier,
                       J(GetMethodID, Verifier, "verify",
                         "(Ljava/lang/String;Ljavax/net/ssl/SSLSession;)Z"), jhost, session);
    if ((*env)->ExceptionCheck(env)) goto failed;
    if (!match) {
        J(CallVoidMethod, sock, close);
        (*env)->ExceptionClear(env);
        snprintf(err, n, "TLS: the certificate is not for %s", host);
        goto out;
    }
    const char *getter[2] = { "getProtocol", "getCipherSuite" };
    proto[0] = 0;
    for (int i = 0; i < 2; i++) {
        jstring s = J(CallObjectMethod, session, J(GetMethodID, Session, getter[i], "()Ljava/lang/String;"));
        char *c = s && !(*env)->ExceptionCheck(env) ? cstr(env, s) : NULL;
        (*env)->ExceptionClear(env);
        size_t k = strlen(proto);
        snprintf(proto + k, pn - k, "%s%s", i ? " " : "", c ? c : "?");
        free(c);
    }
    jobject in, out;
    if (!OK(in = J(CallObjectMethod, sock, J(GetMethodID, Socket, "getInputStream", "()Ljava/io/InputStream;")))
        || !OK(out = J(CallObjectMethod, sock,
                       J(GetMethodID, Socket, "getOutputStream", "()Ljava/io/OutputStream;"))))
        goto failed;
    jbyteArray buf = J(NewByteArray, TLS_BUF);
    t->read = J(GetMethodID, In, "read", "([BII)I");
    t->write = J(GetMethodID, Out, "write", "([BII)V");
    t->flush = J(GetMethodID, Out, "flush", "()V");
    t->close = close;
    if ((*env)->ExceptionCheck(env) || !buf || !t->read || !t->write || !t->flush || !close)
        goto failed;
    t->sock = J(NewGlobalRef, sock);
    t->in = J(NewGlobalRef, in);
    t->out = J(NewGlobalRef, out);
    t->buf = J(NewGlobalRef, buf);
    J(PopLocalFrame, NULL);
    return t;
#undef OK

failed:
    why(env, host, err, n);
    {
        jobject s = sock ? sock : plain;   /* the SSLSocket closes the plain one with it */
        jclass c = s ? J(GetObjectClass, s) : NULL;
        jmethodID m = c ? J(GetMethodID, c, "close", "()V") : NULL;
        if (m) J(CallVoidMethod, s, m);
        (*env)->ExceptionClear(env);
    }
out:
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
        if ((*env)->ExceptionCheck(env)) { why(env, host, err, en); return -1; }
        done += (size_t)k;
    }
    J(CallVoidMethod, t->out, t->flush);
    if ((*env)->ExceptionCheck(env)) { why(env, host, err, en); return -1; }
    return 0;
}

long capk__tls_read(capk__tls *t, void *p, size_t n, const char *host, char *err, size_t en)
{
    JNIEnv *env = t->env;
    jint k = J(CallIntMethod, t->in, t->read, t->buf, 0, (jint)(n < TLS_BUF ? n : TLS_BUF));
    if ((*env)->ExceptionCheck(env)) { why(env, host, err, en); return -1; }
    if (k <= 0) return 0;
    J(GetByteArrayRegion, t->buf, 0, k, p);
    return k;
}

void capk__tls_close(capk__tls *t)
{
    if (!t) return;
    JNIEnv *env = t->env;
    J(CallVoidMethod, t->sock, t->close);
    (*env)->ExceptionClear(env);
    J(DeleteGlobalRef, t->sock);
    J(DeleteGlobalRef, t->in);
    J(DeleteGlobalRef, t->out);
    J(DeleteGlobalRef, t->buf);
    free(t);
    (*vm)->DetachCurrentThread(vm);
}
