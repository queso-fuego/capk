/* devinfo: what the device and the window are. The screen and configuration come from
 * AConfiguration and are read again at each draw, so turning the phone, dark mode or a
 * plugged-in keyboard shows at once (the manifest takes those changes without a restart).
 * The rest is read once: system properties, uname, /proc and /sys, the sensor list. Drag to scroll;
 * a hardware keyboard's arrows and page keys scroll too. */
#include "capk.h"
#include <android/configuration.h>
#include <android/sensor.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <sys/utsname.h>

#if defined(__aarch64__)
#define ABI "arm64-v8a"
#elif defined(__x86_64__)
#define ABI "x86_64"
#elif defined(__arm__)
#define ABI "armeabi-v7a"
#elif defined(__i386__)
#define ABI "x86"
#else
#define ABI "unknown"
#endif

/* ------------------------------------------------------------------ the rows */

enum { ROW, SECTION };
typedef struct { int kind; char label[24]; char value[160]; } row;
#define MAX_ROWS 128
static row rows[MAX_ROWS];
static int nrows;

static void section(const char *name)
{
    if (nrows == MAX_ROWS) return;
    row *r = &rows[nrows++];
    r->kind = SECTION;
    snprintf(r->label, sizeof r->label, "%s", name);
    r->value[0] = 0;
}

static void add(const char *label, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void add(const char *label, const char *fmt, ...)
{
    if (nrows == MAX_ROWS) return;
    row *r = &rows[nrows++];
    r->kind = ROW;
    snprintf(r->label, sizeof r->label, "%.10s", label);       /* the value starts 11 cells in */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->value, sizeof r->value, fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------ read once */

static struct {
    char model[96], maker[96], release[32], patch[32], abis[160];
    char kernel[96];
    int cpus;
    long mem_mb;
    int nsensors;
    struct { char name[96], vendor[24]; } sensors[48];
} dev;

static void prop(const char *name, char *out, size_t size)
{
    char v[92] = "";                    /* PROP_VALUE_MAX */
    if (__system_property_get(name, v) <= 0) snprintf(v, sizeof v, "?");
    snprintf(out, size, "%s", v);
}

/* the first line of a file, without its newline; "" if it cannot be read */
static void first_line(const char *path, char *out, size_t size)
{
    out[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (!fgets(out, (int)size, f)) out[0] = 0;
    fclose(f);
    out[strcspn(out, "\n")] = 0;
}

static void read_device(void)
{
    char line[256];
    prop("ro.product.model", dev.model, sizeof dev.model);
    prop("ro.product.manufacturer", dev.maker, sizeof dev.maker);
    prop("ro.build.version.release", dev.release, sizeof dev.release);
    prop("ro.build.version.security_patch", dev.patch, sizeof dev.patch);
    /* "arm64-v8a,armeabi-v7a" -> "arm64-v8a, armeabi-v7a", so it wraps */
    char list[92];
    prop("ro.product.cpu.abilist", list, sizeof list);
    size_t n = 0;
    for (const char *p = list; *p && n + 3 < sizeof dev.abis; p++) {
        dev.abis[n++] = *p;
        if (*p == ',') dev.abis[n++] = ' ';
    }
    dev.abis[n] = 0;

    /* the kernel release; apps on a phone may not read /proc/version, but uname answers */
    struct utsname u;
    if (uname(&u) == 0) snprintf(dev.kernel, sizeof dev.kernel, "%s", u.release);
    else {
        first_line("/proc/version", line, sizeof line);        /* "Linux version 6.1.99-..." */
        if (sscanf(line, "Linux version %95s", dev.kernel) != 1)
            snprintf(dev.kernel, sizeof dev.kernel, "?");
    }

    /* "0-7": CPUs 0 to 7 */
    first_line("/sys/devices/system/cpu/possible", line, sizeof line);
    const char *last = strrchr(line, '-');
    dev.cpus = *line ? (int)strtol(last ? last + 1 : line, NULL, 10) + 1 : 0;

    /* "MemTotal:        7843484 kB" */
    FILE *f = fopen("/proc/meminfo", "r");
    long kb = 0;
    while (f && fgets(line, sizeof line, f))
        if (sscanf(line, "MemTotal: %ld kB", &kb) == 1) break;
    if (f) fclose(f);
    dev.mem_mb = kb / 1024;

    ASensorManager *sm = ASensorManager_getInstanceForPackage("org.capk.devinfo");
    ASensorList list_s = NULL;
    int ns = sm ? ASensorManager_getSensorList(sm, &list_s) : 0;
    for (int i = 0; i < ns && dev.nsensors < 48; i++) {
        const char *name = ASensor_getName(list_s[i]), *vendor = ASensor_getVendor(list_s[i]);
        snprintf(dev.sensors[dev.nsensors].name, sizeof dev.sensors[0].name, "%s",
                 name ? name : "?");
        snprintf(dev.sensors[dev.nsensors].vendor, sizeof dev.sensors[0].vendor, "%s",
                 vendor ? vendor : "");
        dev.nsensors++;
    }
    LOGI("devinfo: %s %s, Android %s, %s, %d CPUs, %ld MB, %d sensors", dev.maker, dev.model,
         dev.release, ABI, dev.cpus, dev.mem_mb, ns);
}

/* ------------------------------------------------------------------ read at each draw */

static const char *name_of(int v, const char *const *names, int n)
{
    return v > 0 && v < n ? names[v] : "NOT SET";
}
#define NAME(v, names) name_of(v, names, (int)(sizeof names / sizeof names[0]))

static void build_rows(capk_app *a)
{
    static const char *const orient[] = { "", "PORTRAIT", "LANDSCAPE" };
    static const char *const touch[] = { "", "NONE", "STYLUS", "FINGER" };
    static const char *const keyboard[] = { "", "NONE", "QWERTY", "12 KEYS" };
    static const char *const hidden[] = { "", "SHOWN", "HIDDEN", "SOFT ONLY" };
    static const char *const nav[] = { "", "NONE", "D-PAD", "TRACKBALL", "WHEEL" };
    static const char *const size[] = { "", "SMALL", "NORMAL", "LARGE", "XLARGE" };
    static const char *const ui[] = { "", "NORMAL", "DESK", "CAR", "TELEVISION", "APPLIANCE",
                                      "WATCH", "VR HEADSET" };
    static const char *const night[] = { "", "NO", "YES" };
    static const char *const dir[] = { "", "LEFT TO RIGHT", "RIGHT TO LEFT" };

    AConfiguration *cfg = AConfiguration_new();
    AConfiguration_fromAssetManager(cfg, a->activity->assetManager);
    nrows = 0;

    section("DEVICE");
    add("MODEL", "%s", dev.model);
    add("MAKER", "%s", dev.maker);
    add("ANDROID", "%s (SDK %d)", dev.release, AConfiguration_getSdkVersion(cfg));
    add("PATCH", "%s", dev.patch);

    section("SCREEN");
    add("WINDOW", "%d X %d PX", a->width, a->height);
    add("SIZE", "%d X %d DP", AConfiguration_getScreenWidthDp(cfg),
        AConfiguration_getScreenHeightDp(cfg));
    add("SMALLEST", "%d DP", AConfiguration_getSmallestScreenWidthDp(cfg));
    int dpi = AConfiguration_getDensity(cfg);
    /* the resources Android picks: the smallest bucket at least as dense */
    const char *bucket = dpi <= 120 ? "LDPI" : dpi <= 160 ? "MDPI" : dpi <= 213 ? "TVDPI"
                       : dpi <= 240 ? "HDPI" : dpi <= 320 ? "XHDPI" : dpi <= 480 ? "XXHDPI"
                       : "XXXHDPI";
    add("DENSITY", "%d DPI, %d.%02dX (%s)", dpi, dpi / 160, dpi * 100 / 160 % 100, bucket);
    add("CLASS", "%s%s", NAME(AConfiguration_getScreenSize(cfg), size),
        AConfiguration_getScreenLong(cfg) == ACONFIGURATION_SCREENLONG_YES ? ", LONG" : "");
    add("TURNED", "%s", NAME(AConfiguration_getOrientation(cfg), orient));
    add("INSETS", "T %d, B %d, L %d, R %d", a->safe_top, a->safe_bottom,
        a->safe_left, a->safe_right);

    section("SETTINGS");
    char lang[3] = "", country[3] = "";
    AConfiguration_getLanguage(cfg, lang);
    AConfiguration_getCountry(cfg, country);
    lang[2] = country[2] = 0;
    add("LOCALE", "%s%s%s", *lang ? lang : "?", *country ? "-" : "", country);
    add("DARK MODE", "%s", NAME(AConfiguration_getUiModeNight(cfg), night));
    add("UI MODE", "%s", NAME(AConfiguration_getUiModeType(cfg), ui));
    add("LAYOUT", "%s", NAME(AConfiguration_getLayoutDirection(cfg), dir));

    section("INPUT");
    add("TOUCH", "%s", NAME(AConfiguration_getTouchscreen(cfg), touch));
    add("KEYBOARD", "%s, %s", NAME(AConfiguration_getKeyboard(cfg), keyboard),
        NAME(AConfiguration_getKeysHidden(cfg), hidden));
    add("NAVIGATION", "%s", NAME(AConfiguration_getNavigation(cfg), nav));

    section("HARDWARE");
    add("THIS BUILD", "%s", ABI);
    add("ABIS", "%s", dev.abis);
    if (dev.cpus > 0) add("CPUS", "%d", dev.cpus);
    if (dev.mem_mb > 0)
        add("MEMORY", "%ld.%ld GB", dev.mem_mb / 1024, dev.mem_mb % 1024 * 10 / 1024);
    add("KERNEL", "%s", dev.kernel);

    char title[32];
    snprintf(title, sizeof title, "SENSORS (%d)", dev.nsensors);
    section(title);
    if (!dev.nsensors) add("", "NONE");
    for (int i = 0; i < dev.nsensors; i++) add(dev.sensors[i].vendor, "%s", dev.sensors[i].name);

    AConfiguration_delete(cfg);
}

/* ------------------------------------------------------------------ drawing and scrolling */

static int scroll, content_h;          /* pixels */
static float drag_y;
static int drag_scroll;

static int scale(capk_app *a) { return capk_dp(a, 2.0f); }
static int bar_h(capk_app *a) { return a->safe_top + capk_dp(a, 48); }
static int view_h(capk_app *a) { return a->height - bar_h(a) - a->safe_bottom; }

void app_init(capk_app *a)
{
    (void)a;
    read_device();
}

static capk_box theme_box(capk_app *a)          /* in the bar, on the right */
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 6), w = CAPK_THEME_W * scale(a);
    capk_box b = { s.x + s.w - w - capk_dp(a, 12), s.y + m, w, capk_dp(a, 48) - 2 * m };
    return b;
}

/* the colors, light and dark */
typedef struct { uint32_t bg, bar, bar_key, rule, section, label, value; } palette;
static const palette light = {
    RGB(236, 234, 244), RGB(90, 70, 160), RGB(114, 94, 184), RGB(150, 130, 200),
    RGB(90, 70, 160), RGB(110, 110, 125), RGB(30, 30, 40),
};
static const palette dark = {
    RGB(22, 20, 30), RGB(62, 48, 120), RGB(84, 68, 146), RGB(96, 80, 150),
    RGB(170, 150, 230), RGB(140, 138, 156), RGB(228, 226, 238),
};

void app_draw(capk_app *a, capk_canvas *c)
{
    int s = scale(a), m = capk_dp(a, 12), lh = CAPK_LINE * s;
    capk_box safe = capk_inset(capk_safe(a), m);
    int left = safe.x, right = safe.x + safe.w;
    int label_w = 11 * 6 * s;          /* "NAVIGATION " */
    build_rows(a);

    /* the height of everything, then keep the scroll inside it */
    int h = m;
    for (int i = 0; i < nrows; i++) {
        if (rows[i].kind == SECTION) { h += (i ? lh : 0) + lh * 3 / 2; continue; }
        capk_box v = { left + label_w, 0, right - left - label_w, 1 << 28 };
        int cy;
        capk_text_wrap(NULL, v, s, 0, rows[i].value, NULL, &cy);
        h += cy + lh;
    }
    content_h = h + m;
    int max = content_h - view_h(a);
    static int said;                    /* for the device test: whether a drag can scroll */
    if (said != (max > 0 ? 1 : -1)) {
        said = max > 0 ? 1 : -1;
        LOGI("devinfo: %d rows, %s", nrows, max > 0 ? "taller than the window" : "all in view");
    }
    if (scroll > max) scroll = max;
    if (scroll < 0) scroll = 0;

    const palette *p = a->dark ? &dark : &light;
    capk_clear(c, p->bg);
    int y = bar_h(a) + m - scroll;
    for (int i = 0; i < nrows; i++) {
        row *r = &rows[i];
        if (r->kind == SECTION) {
            if (i) y += lh;
            capk_rect(c, left, y + lh - s, right - left, s, p->rule);
            capk_text(c, left, y, s, p->section, r->label);
            y += lh * 3 / 2;
            continue;
        }
        capk_box v = { left + label_w, y, right - left - label_w, 1 << 28 };
        int cy;
        capk_text(c, left, y, s, p->label, r->label);
        capk_text_wrap(c, v, s, p->value, r->value, NULL, &cy);
        y = cy + lh;
    }

    /* the title bar last, over the rows scrolled under it */
    int under = a->dark ? 0 : a->safe_top;    /* light: the status bar's dark icons on bg */
    capk_rect(c, 0, 0, c->w, under, p->bg);
    capk_rect(c, 0, under, c->w, bar_h(a) - under, p->bar);
    capk_text(c, left, a->safe_top + (capk_dp(a, 48) - 7 * s) / 2, s, RGB(255, 255, 255),
              "DEVICE INFO");
    capk_theme_button(c, a, theme_box(a), s, p->bar_key, RGB(255, 255, 255));
    if (a->safe_bottom)        /* and the strip under the navigation bar */
        capk_rect(c, 0, a->height - a->safe_bottom, c->w, a->safe_bottom, p->bg);
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        if (AKeyEvent_getAction(e) != AKEY_EVENT_ACTION_DOWN) return 0;
        int lh = CAPK_LINE * scale(a), page = view_h(a) - 2 * lh;
        switch (AKeyEvent_getKeyCode(e)) {
        case AKEYCODE_DPAD_UP:     scroll -= lh; break;
        case AKEYCODE_DPAD_DOWN:   scroll += lh; break;
        case AKEYCODE_PAGE_UP:     scroll -= page; break;
        case AKEYCODE_PAGE_DOWN:   scroll += page; break;
        case AKEYCODE_MOVE_HOME:   scroll = 0; break;
        case AKEYCODE_MOVE_END:    scroll = content_h; break;
        default: return 0;
        }
        capk_redraw(a);
        return 1;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    if (action == AMOTION_EVENT_ACTION_DOWN && capk_inside(theme_box(a), x, y)) {
        capk_set_theme(a, a->theme + 1);
        drag_y = -1;                                /* no drag from the button */
        return 1;
    }
    if (action == AMOTION_EVENT_ACTION_DOWN) { drag_y = y; drag_scroll = scroll; }
    else if (action == AMOTION_EVENT_ACTION_MOVE && drag_y >= 0) {
        scroll = drag_scroll + (int)(drag_y - y);
        capk_redraw(a);
    }
    return 1;
}
