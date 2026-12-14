/* capk JNI helpers: Android features that only have Java APIs, called through JNI. Every capk
 * callback runs on the activity's main thread, whose JNIEnv is activity->env, so no thread
 * is attached. Each helper works inside its own local reference frame, and a Java exception
 * is logged (with its stack trace) and cleared, so a failed call returns an error instead of
 * killing the app. */
#include "capk.h"
#include <android/choreographer.h>
#include <jni.h>
#include <stdlib.h>
#include <string.h>

#define J(f, ...) (*env)->f(env, __VA_ARGS__)

/* ------------------------------------------------------------------ plumbing */

static JNIEnv *begin(capk_app *a)
{
    JNIEnv *env = a && a->activity ? a->activity->env : NULL;
    if (env && J(PushLocalFrame, 16) < 0) {
        (*env)->ExceptionClear(env);
        return NULL;
    }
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

/* activity.getSystemService(name) */
static jobject service(JNIEnv *env, capk_app *a, const char *name)
{
    jobject act = a->activity->clazz;
    jmethodID get = method_of(env, act, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
    jstring n = get ? jstr(env, name) : NULL;
    if (!n) return NULL;
    jobject s = J(CallObjectMethod, act, get, n);
    return threw(env, "getSystemService") ? NULL : s;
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
    if (a->activity->sdkVersion >= 30) {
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
    /* Android 10: the system window insets include the keyboard, the stable ones do not */
    jmethodID sys = method_of(env, ins, "getSystemWindowInsetBottom", "()I");
    jmethodID stable = method_of(env, ins, "getStableInsetBottom", "()I");
    if (!sys || !stable) return -1;
    jint h = J(CallIntMethod, ins, sys);
    if (threw(env, "getSystemWindowInsetBottom")) return -1;
    jint base = J(CallIntMethod, ins, stable);
    if (threw(env, "getStableInsetBottom")) return -1;
    return h > base ? h : 0;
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
    capk__on_lifecycle(on_lifecycle);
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
        if (a->activity->sdkVersion >= 30) {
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
        } else {
            /* Android 10: the system window insets, and the cutout's where they are larger */
            static const char *sys[4] = { "getSystemWindowInsetLeft", "getSystemWindowInsetTop",
                                          "getSystemWindowInsetRight", "getSystemWindowInsetBottom" };
            static const char *safe[4] = { "getSafeInsetLeft", "getSafeInsetTop",
                                           "getSafeInsetRight", "getSafeInsetBottom" };
            ret = 0;
            for (int i = 0; i < 4 && !ret; i++) {
                jmethodID m = method_of(env, ins, sys[i], "()I");
                if (!m) { ret = -1; break; }
                v[i] = J(CallIntMethod, ins, m);
                if (threw(env, sys[i])) ret = -1;
            }
            jmethodID gc = ret ? NULL : method_of(env, ins, "getDisplayCutout", "()Landroid/view/DisplayCutout;");
            jobject cut = gc ? J(CallObjectMethod, ins, gc) : NULL;
            if (gc && !threw(env, "getDisplayCutout") && cut)
                for (int i = 0; i < 4; i++) {
                    jmethodID m = method_of(env, cut, safe[i], "()I");
                    jint s = m ? J(CallIntMethod, cut, m) : 0;
                    if (m && !threw(env, safe[i]) && s > v[i]) v[i] = s;
                }
        }
    }
    end(env);
    if (ret) return -1;
    a->safe_left = v[0]; a->safe_top = v[1]; a->safe_right = v[2]; a->safe_bottom = v[3];
    return 0;
}
