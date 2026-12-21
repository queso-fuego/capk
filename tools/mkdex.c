/*
 * mkdex: write the classes.dex of an app, with the classes through which Android itself calls it:
 * those that tell a screen reader what is on the screen, which every app has, and those of one that an alarm can
 * start (WAKE := 1), that plays on in the background (PLAY := 1), that has a home screen widget
 * (WIDGET := 1), that asks where the phone is (LOCATION := 1), that gives other apps files
 * (SHARE := 1), that records on in the background (RECORD := 1), or does something else there (STAY := 1), that uses Bluetooth LE (BLE := 1),
 * or that Android runs every so often (JOB := 1).
 *
 *   mkdex classes.dex access|wake|play|widget|place|location|share|record|stay|ble|job ...
 *
 * Android loads an app's native code by itself only for a NativeActivity, and tells a service,
 * a receiver, a provider or a listener things only through a class of the app's own. So this writes the
 * bytecode of a few small classes, with no Java compiler. Each is like this one in Java, its
 * other methods all native:
 *
 *   package capk;
 *   public final class Wake extends android.content.BroadcastReceiver {
 *       static { System.loadLibrary("main"); }
 *       public Wake() { super(); }
 *       public native void onReceive(android.content.Context c, android.content.Intent i);
 *   }
 *
 * onReceive is Java_capk_Wake_onReceive in runtime/wake.c; those of the others are in runtime/access.c,
 * play.c, widget.c, place.c, location.c, share.c, record.c, stay.c, ble.c and job.c.
 * Format: https://source.android.com/docs/core/runtime/dex-format (version 035).
 */
#define TOOL "mkdex"
#include "util.h"

/* ------------------------------------------------------------------ the classes */

#define CONTEXT "Landroid/content/Context;"
#define INTENT "Landroid/content/Intent;"
#define URI "Landroid/net/Uri;"
#define STRING "Ljava/lang/String;"
#define VALUES "Landroid/content/ContentValues;"
#define GATT "Landroid/bluetooth/BluetoothGatt;"
#define VALUE "Landroid/bluetooth/BluetoothGattCharacteristic;"

typedef struct { const char *name, *sig; } method;      /* sig as in JNI */
typedef struct {
    const char *option, *name, *super, *interface;      /* interface may be NULL */
    method native[9];
} class;
static const class classes[] = {
    /* the view of every app hands a screen reader the second one, which says what is on the screen */
    { "access", "Lcapk/Access;", "Landroid/view/View$AccessibilityDelegate;", NULL,
      { { "getAccessibilityNodeProvider", "(Landroid/view/View;)Landroid/view/accessibility/AccessibilityNodeProvider;" },
        { "sendAccessibilityEventUnchecked", "(Landroid/view/View;Landroid/view/accessibility/AccessibilityEvent;)V" } } },
    { "access", "Lcapk/Nodes;", "Landroid/view/accessibility/AccessibilityNodeProvider;", NULL,
      { { "createAccessibilityNodeInfo", "(I)Landroid/view/accessibility/AccessibilityNodeInfo;" },
        { "findFocus", "(I)Landroid/view/accessibility/AccessibilityNodeInfo;" },
        { "performAction", "(IILandroid/os/Bundle;)Z" } } },
    { "wake", "Lcapk/Wake;", "Landroid/content/BroadcastReceiver;", NULL,
      { { "onReceive", "(" CONTEXT INTENT ")V" } } },
    /* the service that keeps the process going */
    { "play", "Lcapk/Play;", "Landroid/app/Service;", NULL,
      { { "onBind", "(" INTENT ")Landroid/os/IBinder;" }, { "onStartCommand", "(" INTENT "II)I" },
        { "onTaskRemoved", "(" INTENT ")V" } } },
    /* the buttons of the notification, the lock screen and a headset; and other players */
    { "play", "Lcapk/Keys;", "Landroid/media/session/MediaSession$Callback;",
      "Landroid/media/AudioManager$OnAudioFocusChangeListener;",
      { { "onAudioFocusChange", "(I)V" }, { "onPause", "()V" }, { "onPlay", "()V" }, { "onSeekTo", "(J)V" },
        { "onSkipToNext", "()V" }, { "onSkipToPrevious", "()V" }, { "onStop", "()V" },
        { "toString", "()Ljava/lang/String;" } } },
    /* headphones unplugged */
    { "play", "Lcapk/Noisy;", "Landroid/content/BroadcastReceiver;", NULL,
      { { "onReceive", "(" CONTEXT INTENT ")V" } } },
    /* the widget is wanted, or was tapped. Java has AppWidgetProvider for this, which only sorts
       the intents out */
    { "widget", "Lcapk/Widget;", "Landroid/content/BroadcastReceiver;", NULL,
      { { "onReceive", "(" CONTEXT INTENT ")V" } } },
    /* where the phone is; the interface's other methods have a body of their own */
    { "place", "Lcapk/Place;", "Ljava/lang/Object;", "Landroid/location/LocationListener;",
      { { "onLocationChanged", "(Landroid/location/Location;)V" }, { "onProviderDisabled", "(Ljava/lang/String;)V" },
        { "onProviderEnabled", "(Ljava/lang/String;)V" } } },
    { "place", "Lcapk/Sky;", "Landroid/location/GnssStatus$Callback;", NULL,
      { { "onSatelliteStatusChanged", "(Landroid/location/GnssStatus;)V" } } },
    /* the service that keeps that going */
    { "location", "Lcapk/Follow;", "Landroid/app/Service;", NULL,
      { { "onBind", "(" INTENT ")Landroid/os/IBinder;" }, { "onStartCommand", "(" INTENT "II)I" } } },
    /* what Android runs every so often */
    { "job", "Lcapk/Job;", "Landroid/app/job/JobService;", NULL,
      { { "onStartJob", "(Landroid/app/job/JobParameters;)Z" }, { "onStopJob", "(Landroid/app/job/JobParameters;)Z" } } },
    /* the service that keeps a recording going */
    { "record", "Lcapk/Record;", "Landroid/app/Service;", NULL,
      { { "onBind", "(" INTENT ")Landroid/os/IBinder;" }, { "onStartCommand", "(" INTENT "II)I" } } },
    /* the service that keeps the app going */
    { "stay", "Lcapk/Stay;", "Landroid/app/Service;", NULL,
      { { "onBind", "(" INTENT ")Landroid/os/IBinder;" }, { "onStartCommand", "(" INTENT "II)I" } } },
    /* other apps read a shared file through this one; insert, delete and update have to be there */
    { "share", "Lcapk/Share;", "Landroid/content/ContentProvider;", NULL,
      { { "delete", "(" URI STRING "[" STRING ")I" }, { "getType", "(" URI ")" STRING },
        { "insert", "(" URI VALUES ")" URI }, { "onCreate", "()Z" },
        { "openFile", "(" URI STRING ")Landroid/os/ParcelFileDescriptor;" },
        { "query", "(" URI "[" STRING STRING "[" STRING STRING ")Landroid/database/Cursor;" },
        { "update", "(" URI VALUES STRING "[" STRING ")I" } } },
    /* the Bluetooth devices around, */
    { "ble", "Lcapk/Near;", "Landroid/bluetooth/le/ScanCallback;", NULL,
      { { "onScanFailed", "(I)V" }, { "onScanResult", "(ILandroid/bluetooth/le/ScanResult;)V" } } },
    /* the one that is connected: Android 13 has the methods with the bytes, those before it the others */
    { "ble", "Lcapk/Link;", "Landroid/bluetooth/BluetoothGattCallback;", NULL,
      { { "onCharacteristicChanged", "(" GATT VALUE ")V" }, { "onCharacteristicChanged", "(" GATT VALUE "[B)V" },
        { "onCharacteristicRead", "(" GATT VALUE "I)V" }, { "onCharacteristicRead", "(" GATT VALUE "[BI)V" },
        { "onConnectionStateChange", "(" GATT "II)V" },
        { "onDescriptorWrite", "(" GATT "Landroid/bluetooth/BluetoothGattDescriptor;I)V" },
        { "onServicesDiscovered", "(" GATT "I)V" } } },
    /* and Bluetooth itself, switched on or off */
    { "ble", "Lcapk/Radio;", "Landroid/content/BroadcastReceiver;", NULL,
      { { "onReceive", "(" CONTEXT INTENT ")V" } } },
};
#define NCLASSES (sizeof classes / sizeof *classes)

/* ------------------------------------------------------------------ the tables */

/* Every table is sorted, as the format asks: strings by their characters, types by string,
   prototypes by return type and parameters, methods by class, name and prototype. So each is
   filled first, then sorted, and only then are places in it looked up. */
enum { MAX = 192, PARTS = 6 };                          /* a signature's: what it returns, 5 parameters */
static const char *strings[MAX];
typedef struct { uint32_t shorty, ret, n, param[PARTS - 1]; } proto;
typedef struct { uint32_t type, proto, name; } member;
static uint32_t types[MAX];                             /* places in strings */
static proto protos[MAX];
static member methods[MAX];
static uint32_t nstrings, ntypes, nprotos, nmethods;

static uint32_t string(const char *s)                   /* its place, where it is already */
{
    for (uint32_t i = 0; i < nstrings; i++) if (!strcmp(strings[i], s)) return i;
    die("a string is missing", NULL);
    return 0;
}
static void add_string(const char *s)
{
    for (uint32_t i = 0; i < nstrings; i++) if (!strcmp(strings[i], s)) return;
    if (nstrings == MAX) die("too many strings", NULL);
    char *copy = malloc(strlen(s) + 1);
    if (!copy) die("no memory", NULL);
    strings[nstrings++] = strcpy(copy, s);
}
static int by_string(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }
static int by_number(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

/* cut a signature up: the types in it, the returned one first; how many */
static int cut(const char *sig, char out[PARTS][80])
{
    int n = 1;
    for (const char *s = sig + 1, *e; *s; s = e) {
        if (*s == ')') { e = s + 1; continue; }
        for (e = s; *e == '['; e++) ;                   /* an array */
        e = *e == 'L' ? strchr(e, ';') + 1 : e + 1;
        int k = s > sig + 1 && s[-1] == ')' ? 0 : n++;
        if (n > PARTS || e - s >= 80) die("a signature is too long", NULL);
        memcpy(out[k], s, (size_t)(e - s));
        out[k][e - s] = 0;
    }
    return n;
}

/* "VLI": the returned type and the parameters, a letter each, an array's L */
static const char *shorty(char t[PARTS][80], int n)
{
    static char s[PARTS + 1];
    for (int i = 0; i < n; i++) s[i] = t[i][0] == '[' ? 'L' : t[i][0];
    s[n] = 0;
    return s;
}

static uint32_t type(const char *s)
{
    for (uint32_t i = 0, k = string(s); i < ntypes; i++) if (types[i] == k) return i;
    die("a type is missing", NULL);
    return 0;
}

static proto proto_of(const char *sig)
{
    char t[PARTS][80];
    int n = cut(sig, t);
    proto p = { .shorty = string(shorty(t, n)), .ret = type(t[0]), .n = (uint32_t)n - 1 };
    for (int i = 1; i < n; i++) p.param[i - 1] = type(t[i]);
    return p;
}
static int by_proto(const void *a, const void *b)
{
    const proto *x = a, *y = b;
    if (x->ret != y->ret) return x->ret < y->ret ? -1 : 1;
    for (uint32_t i = 0; i < x->n && i < y->n; i++)
        if (x->param[i] != y->param[i]) return x->param[i] < y->param[i] ? -1 : 1;
    return (x->n > y->n) - (x->n < y->n);
}

static member member_of(const char *cls, const char *name, const char *sig)
{
    proto p = proto_of(sig);
    for (uint32_t i = 0; i < nprotos; i++) if (!by_proto(&protos[i], &p)) return (member){ type(cls), i, string(name) };
    die("a prototype is missing", NULL);
    return (member){ 0, 0, 0 };
}
static int by_member(const void *a, const void *b)
{
    const member *x = a, *y = b;
    if (x->type != y->type) return x->type < y->type ? -1 : 1;
    if (x->name != y->name) return x->name < y->name ? -1 : 1;
    return (x->proto > y->proto) - (x->proto < y->proto);
}
static uint32_t place(const char *cls, const char *name, const char *sig)
{
    member m = member_of(cls, name, sig);
    for (uint32_t i = 0; i < nmethods; i++) if (!by_member(&methods[i], &m)) return i;
    die("a method is missing", NULL);
    return 0;
}

static const class *chosen[NCLASSES];
static uint32_t nchosen;

/* fn for each method that the classes define or call */
static void each_method(void (*fn)(const char *cls, const char *name, const char *sig))
{
    fn("Ljava/lang/System;", "loadLibrary", "(Ljava/lang/String;)V");
    for (uint32_t i = 0; i < nchosen; i++) {
        const class *c = chosen[i];
        fn(c->super, "<init>", "()V");
        fn(c->name, "<clinit>", "()V");
        fn(c->name, "<init>", "()V");
        for (const method *m = c->native; m->name; m++) fn(c->name, m->name, m->sig);
    }
}
static void take_strings(const char *cls, const char *name, const char *sig)
{
    char t[PARTS][80];
    int n = cut(sig, t);
    add_string(cls);
    add_string(name);
    add_string(shorty(t, n));
    for (int i = 0; i < n; i++) add_string(t[i]);
}
static void add_type(const char *s)
{
    uint32_t k = string(s);
    for (uint32_t i = 0; i < ntypes; i++) if (types[i] == k) return;
    types[ntypes++] = k;
}
static void take_types(const char *cls, const char *name, const char *sig)
{
    char t[PARTS][80];
    int n = cut(sig, t);
    (void)name;
    add_type(cls);
    for (int i = 0; i < n; i++) add_type(t[i]);
}
static void take_proto(const char *cls, const char *name, const char *sig)
{
    proto p = proto_of(sig);
    (void)cls; (void)name;
    for (uint32_t i = 0; i < nprotos; i++) if (!by_proto(&protos[i], &p)) return;
    protos[nprotos++] = p;
}
static void take_method(const char *cls, const char *name, const char *sig)
{
    member m = member_of(cls, name, sig);
    for (uint32_t i = 0; i < nmethods; i++) if (!by_member(&methods[i], &m)) return;
    if (nmethods == MAX) die("too many methods", NULL);
    methods[nmethods++] = m;
}

static void fill_tables(void)
{
    add_string("main");
    for (uint32_t i = 0; i < nchosen; i++) if (chosen[i]->interface) add_string(chosen[i]->interface);
    each_method(take_strings);
    qsort(strings, nstrings, sizeof *strings, by_string);
    for (uint32_t i = 0; i < nchosen; i++) if (chosen[i]->interface) add_type(chosen[i]->interface);
    each_method(take_types);
    qsort(types, ntypes, sizeof *types, by_number);
    each_method(take_proto);
    qsort(protos, nprotos, sizeof *protos, by_proto);
    each_method(take_method);
    qsort(methods, nmethods, sizeof *methods, by_member);
}

/* ------------------------------------------------------------------ the file */

static uint8_t dex[8192];              /* with every class it is under 4 KiB */
static uint32_t pos;

static void p8(uint32_t v) { if (pos == sizeof dex) die("the file is too large", NULL); dex[pos++] = (uint8_t)v; }
static void p16(uint32_t v) { p8(v); p8(v >> 8); }
static void p32(uint32_t v) { p16(v); p16(v >> 16); }
static void uleb(uint32_t v) { for (; v > 0x7f; v >>= 7) p8(v | 0x80); p8(v); }
static void align4(void) { while (pos & 3) p8(0); }

enum { ACC_PUBLIC = 1, ACC_STATIC = 8, ACC_FINAL = 0x10, ACC_NATIVE = 0x100, ACC_CONSTRUCTOR = 0x10000 };
#define NO_INDEX 0xffffffffu

/* a code item; its offset */
static uint32_t code(uint32_t ins, const uint16_t *insns, uint32_t n)
{
    align4();
    uint32_t at = pos;
    p16(1); p16(ins); p16(1); p16(0);       /* registers, of them arguments, outgoing, tries */
    p32(0); p32(n);                         /* no debug info */
    for (uint32_t i = 0; i < n; i++) p16(insns[i]);
    return at;
}

static uint32_t rol(uint32_t v, int n) { return v << n | v >> (32 - n); }

/* SHA-1 (FIPS 180-4), for the header's signature field */
static void sha1(const uint8_t *p, uint32_t n, uint8_t out[20])
{
    uint32_t h[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
    uint32_t total = (n + 9 + 63) / 64 * 64;
    for (uint32_t at = 0; at < total; at += 64) {
        uint32_t w[80] = { 0 };
        for (uint32_t i = 0; i < 64; i++) {
            uint32_t k = at + i, b = k < n ? p[k] : k == n ? 0x80 : 0;
            if (k >= total - 4) b = n * 8 >> 8 * (total - 1 - k) & 0xff;      /* the length, in bits */
            w[i / 4] = w[i / 4] << 8 | b;
        }
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f = i < 20 ? ((b & c) | (~b & d)) + 0x5a827999 : i < 40 ? (b ^ c ^ d) + 0x6ed9eba1
                       : i < 60 ? ((b & c) | (b & d) | (c & d)) + 0x8f1bbcdc : (b ^ c ^ d) + 0xca62c1d6;
            uint32_t t = rol(a, 5) + f + e + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    for (int i = 0; i < 20; i++) out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}

static uint32_t adler32(const uint8_t *p, uint32_t n)
{
    uint32_t a = 1, b = 0;
    while (n--) { a = (a + *p++) % 65521; b = (b + a) % 65521; }
    return b << 16 | a;
}

int main(int argc, char **argv)
{
    for (int i = 2; i < argc; i++) {
        uint32_t had = nchosen;
        for (size_t k = 0; k < NCLASSES && nchosen < NCLASSES; k++)
            if (!strcmp(classes[k].option, argv[i])) chosen[nchosen++] = &classes[k];
        if (nchosen == had) argc = 0;
    }
    if (argc < 3) { fprintf(stderr, "usage: mkdex classes.dex access|wake|play|widget|place|location|share|record|stay|ble|job ...\n"); return 2; }
    fill_tables();

    /* the header and the tables come first; the data they point to follows them */
    const uint32_t string_ids = 0x70, type_ids = string_ids + 4 * nstrings, proto_ids = type_ids + 4 * ntypes,
                   method_ids = proto_ids + 12 * nprotos, class_defs = method_ids + 8 * nmethods,
                   data = class_defs + 32 * nchosen;
    pos = data;

    uint32_t clinit_at[NCLASSES], init_at[NCLASSES];
    for (uint32_t i = 0; i < nchosen; i++) {
        /* { const-string v0, "main"; invoke-static {v0}, System.loadLibrary; return-void } */
        const uint16_t clinit[] = { 0x001a, (uint16_t)string("main"), 0x1071,
            (uint16_t)place("Ljava/lang/System;", "loadLibrary", "(Ljava/lang/String;)V"), 0x0000, 0x000e };
        /* { invoke-direct {v0 = this}, super.<init>; return-void } */
        const uint16_t init[] = { 0x1070, (uint16_t)place(chosen[i]->super, "<init>", "()V"), 0x0000, 0x000e };
        clinit_at[i] = code(0, clinit, sizeof clinit / sizeof *clinit);
        init_at[i] = code(1, init, sizeof init / sizeof *init);
    }

    /* lists of types: the prototypes' parameters, and the classes' interfaces */
    uint32_t params[MAX] = { 0 }, interfaces[NCLASSES] = { 0 }, first_list = 0, nlists = 0;
    for (uint32_t i = 0; i < nprotos; i++) {
        if (!protos[i].n) continue;
        align4();
        params[i] = pos;
        if (!nlists++) first_list = pos;
        p32(protos[i].n);
        for (uint32_t k = 0; k < protos[i].n; k++) p16(protos[i].param[k]);
    }
    for (uint32_t i = 0; i < nchosen; i++) {
        if (!chosen[i]->interface) continue;
        align4();
        interfaces[i] = pos;
        nlists++;
        p32(1);
        p16(type(chosen[i]->interface));
    }

    uint32_t string_at[MAX];
    for (uint32_t i = 0; i < nstrings; i++) {
        string_at[i] = pos;
        uleb((uint32_t)strlen(strings[i]));
        for (const char *s = strings[i]; ; s++) { p8((uint8_t)*s); if (!*s) break; }
    }

    /* the classes: no fields, two direct methods, the native ones virtual; a method's index is
       given as the difference from the one before it in its list */
    uint32_t class_data[NCLASSES];
    for (uint32_t i = 0; i < nchosen; i++) {
        const class *c = chosen[i];
        uint32_t clinit = place(c->name, "<clinit>", "()V"), init = place(c->name, "<init>", "()V");
        uint32_t at[8], n = 0, before = 0;
        for (const method *m = c->native; m->name; m++) at[n++] = place(c->name, m->name, m->sig);
        qsort(at, n, sizeof *at, by_number);
        class_data[i] = pos;
        uleb(0); uleb(0); uleb(2); uleb(n);
        uleb(clinit); uleb(ACC_STATIC | ACC_CONSTRUCTOR); uleb(clinit_at[i]);
        uleb(init - clinit); uleb(ACC_PUBLIC | ACC_CONSTRUCTOR); uleb(init_at[i]);
        for (uint32_t k = 0; k < n; before = at[k++]) { uleb(at[k] - before); uleb(ACC_PUBLIC | ACC_NATIVE); uleb(0); }
    }

    align4();
    uint32_t map = pos;
    const struct { uint32_t type, n, at; } items[] = {
        { 0x0000, 1, 0 }, { 0x0001, nstrings, string_ids }, { 0x0002, ntypes, type_ids },
        { 0x0003, nprotos, proto_ids }, { 0x0005, nmethods, method_ids }, { 0x0006, nchosen, class_defs },
        { 0x2001, 2 * nchosen, clinit_at[0] }, { 0x1001, nlists, first_list }, { 0x2002, nstrings, string_at[0] },
        { 0x2000, nchosen, class_data[0] }, { 0x1000, 1, map } };
    p32(sizeof items / sizeof *items);
    for (size_t i = 0; i < sizeof items / sizeof *items; i++) {
        p16(items[i].type); p16(0); p32(items[i].n); p32(items[i].at);
    }
    uint32_t size = pos;

    /* the tables */
    pos = string_ids;
    for (uint32_t i = 0; i < nstrings; i++) p32(string_at[i]);
    for (uint32_t i = 0; i < ntypes; i++) p32(types[i]);
    for (uint32_t i = 0; i < nprotos; i++) { p32(protos[i].shorty); p32(protos[i].ret); p32(params[i]); }
    for (uint32_t i = 0; i < nmethods; i++) { p16(methods[i].type); p16(methods[i].proto); p32(methods[i].name); }
    for (uint32_t i = 0; i < nchosen; i++) {
        p32(type(chosen[i]->name)); p32(ACC_PUBLIC | ACC_FINAL); p32(type(chosen[i]->super));
        p32(interfaces[i]); p32(NO_INDEX); p32(0); p32(class_data[i]); p32(0);   /* no source, annotations, values */
    }

    /* the header; its checksum and signature come last, each over what follows it */
    memcpy(dex, "dex\n035", 8);
    pos = 32;
    p32(size); p32(0x70); p32(0x12345678);
    p32(0); p32(0); p32(map);                                 /* no link section */
    p32(nstrings); p32(string_ids); p32(ntypes); p32(type_ids); p32(nprotos); p32(proto_ids);
    p32(0); p32(0);                                           /* no fields */
    p32(nmethods); p32(method_ids); p32(nchosen); p32(class_defs); p32(size - data); p32(data);
    sha1(dex + 32, size - 32, dex + 12);
    pos = 8;
    p32(adler32(dex + 12, size - 12));

    write_file(argv[1], dex, size);
    return 0;
}
