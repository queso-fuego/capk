/* The apps on a device, through adb: Waydroid (or a phone, unlocked). Each app is installed,
 * started and used with `input tap` / `input swipe` / `input text`, and checked with
 * screenshots, compared before and after, and with its log. Nothing here knows an app's
 * colors: a check is "this part of the screen changed" or "did not change".
 *
 * The runtime's test mode (setprop debug.capk.test 1) makes F12 log the screen size, insets
 * and each button the last frame drew, with its label, so buttons are found by name.
 *
 *   device_test TOP [APP...]   TOP: the capk directory (apps/NAME/build/NAME.apk); the
 *                              apps named, or all of them. The screenshots are kept, a
 *                              quarter size, in TOP/tests/build/shots/NN-APP.ppm
 * Environment: ADB (default adb), ANDROID_SERIAL as for adb. */
#define TEST app_name
#include "check.h"
#include <arpa/inet.h>
#include <errno.h>
#include <glob.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "books.h"

static const char *adb = "adb", *top, *shots_dir;  /* every screenshot, a quarter size */
static const char *app_name = "";
/* the tests asked for (argv after CAPK_TOP); none: all of them */
static char **asked;
static int nasked;

/* Once a NEED has failed (stopped, in check.h), the rest of the app's test passes by quickly:
   no waits, no taps or typing, which could land anywhere, and no screen to list. Its other adb
   commands still run, so what it put on the device is removed. */
static void msleep(int ms)
{
    if (stopped) return;
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000 };
    nanosleep(&t, NULL);
}

/* ------------------------------------------------------------------ adb */

static void vcommand(char *cmd, size_t n, const char *fmt, va_list ap)
{
    int k = snprintf(cmd, n, "%s ", adb);
    vsnprintf(cmd + k, n - (size_t)k, fmt, ap);
}

/* run adb with these arguments, output thrown away; its exit status */
static int sh(const char *fmt, ...)
{
    static const char *const uses[] = { "shell input", "shell 'input", "shell am " };
    for (int i = 0; stopped && i < 3; i++) if (!strncmp(fmt, uses[i], strlen(uses[i]))) return -1;
    char cmd[4096];
    va_list ap;
    va_start(ap, fmt);
    vcommand(cmd, sizeof cmd - 32, fmt, ap);
    va_end(ap);
    strcat(cmd, " >/dev/null 2>&1");
    int r = system(cmd);
    return WIFEXITED(r) ? WEXITSTATUS(r) : -1;
}

/* run adb, return its output (malloc'd, 0-terminated, size in *size) */
static char *out(size_t *size, const char *fmt, ...)
{
    char cmd[4096];
    va_list ap;
    va_start(ap, fmt);
    vcommand(cmd, sizeof cmd - 16, fmt, ap);
    va_end(ap);
    strcat(cmd, " 2>/dev/null");
    FILE *p = popen(cmd, "r");
    size_t n = 0, cap = 1 << 16;
    char *d = malloc(cap);
    if (p && d) {
        size_t k;
        while ((k = fread(d + n, 1, cap - n - 1, p)) > 0) {
            n += k;
            if (cap - n < 2) {
                char *e = realloc(d, cap *= 2);
                if (!e) break;
                d = e;
            }
        }
    }
    if (p) pclose(p);
    if (!d) { fprintf(stderr, "out of memory\n"); exit(2); }
    d[n] = 0;
    if (size) *size = n;
    return d;
}

static int log_has(const char *text)
{
    if (stopped) return 0;
    char *log = out(NULL, "logcat -d -s capk:I");
    int r = strstr(log, text) != NULL;
    free(log);
    return r;
}

static int wait_log(const char *text, int ms)
{
    for (int t = 0; t < ms && !stopped; t += 200) {
        if (log_has(text)) return 1;
        msleep(200);
    }
    return 0;
}

/* ------------------------------------------------------------------ the screen */

typedef struct { int x, y, w, h; } box;
typedef struct {
    int w, h, dpi, top, bottom, left, right;
    unsigned frames;
    int n;
    box b[64];
    char label[64][32];
} screen;

static int count(const char *s, const char *what)
{
    int n = 0;
    for (; (s = strstr(s, what)); s++) n++;
    return n;
}

/* F12 in test mode: the app lists its screen in the log (which is left as it is: other
   checks read it). The new list is the one after those already there. */
static int list(screen *s)
{
    memset(s, 0, sizeof *s);
    if (stopped) return -1;
    char *log = out(NULL, "logcat -d -s capk:I");
    int before = count(log, "test: end");
    free(log);
    sh("shell input keyevent F12");
    for (int t = 0; t < 5000; t += 200) {
        log = out(NULL, "logcat -d -s capk:I");
        char *p = log;
        for (int i = 0; i < before && p; i++) if ((p = strstr(p, "test: end"))) p++;
        p = p ? strstr(p, "test: screen ") : NULL;
        if (p && strstr(p, "test: end")) {
            sscanf(p, "test: screen %d %d dpi %d insets %d %d %d %d frames %u", &s->w, &s->h,
                   &s->dpi, &s->top, &s->bottom, &s->left, &s->right, &s->frames);
            for (char *q = p; (q = strstr(q, "test: button ")) && s->n < 64; q++) {
                box *b = &s->b[s->n];
                int used = 0;
                if (sscanf(q, "test: button %d %d %d %d %n", &b->x, &b->y, &b->w, &b->h, &used) == 4) {
                    size_t k = strcspn(q + used, "\r\n");
                    snprintf(s->label[s->n], sizeof s->label[0], "%.*s", (int)k, q + used);
                    s->n++;
                }
            }
            free(log);
            return 0;
        }
        free(log);
        msleep(200);
    }
    return -1;
}

static int button(const screen *s, const char *label, box *b)
{
    for (int i = 0; i < s->n; i++)
        if (!strcmp(s->label[i], label)) { *b = s->b[i]; return 1; }
    return 0;
}

/* bytes into a file on the device, through adb's input; 0 if done */
static int put(const char *path, const void *data, size_t size)
{
    char cmd[1024];
    snprintf(cmd, sizeof cmd, "%s shell 'cat > %s'", adb, path);
    FILE *p = popen(cmd, "w");
    if (!p) return -1;
    size_t n = fwrite(data, 1, size, p);
    return pclose(p) == 0 && n == size ? 0 : -1;
}

static int button_now(const char *label)
{
    screen s;
    return !list(&s) && button(&s, label, &(box){0});
}
static int dp(const screen *s, int v) { return v * s->dpi / 160; }

static void tap(int x, int y) { sh("shell input tap %d %d", x, y); }
static void tap_box(box b) { tap(b.x + b.w / 2, b.y + b.h / 2); }

/* tap the button with this label; 0 if there is none */
static int press(const char *label)
{
    screen s;
    box b;
    if (list(&s) || !button(&s, label, &b)) return 0;
    tap_box(b);
    msleep(400);
    return 1;
}

typedef struct { int w, h; uint32_t *px; } shot;  /* 0xRRGGBB */

/* a screenshot. screencap writes a file: on Waydroid it also prints a driver warning on
   stdout, which would mix with the image if it went there */
static shot take(void)
{
    shot s = { 0, 0, NULL };
    if (stopped) return s;
    sh("shell screencap /data/local/tmp/capk-test.raw");
    size_t n;
    unsigned char *d = (unsigned char *)out(&n, "exec-out cat /data/local/tmp/capk-test.raw");
    if (n >= 16) {
        uint32_t w = d[0] | d[1] << 8 | d[2] << 16 | (uint32_t)d[3] << 24;
        uint32_t h = d[4] | d[5] << 8 | d[6] << 16 | (uint32_t)d[7] << 24;
        size_t header = n - (size_t)w * h * 4;
        if (w && h && w < 10000 && h < 10000 && (header == 12 || header == 16)) {
            s.px = malloc((size_t)w * h * sizeof *s.px);
            for (size_t i = 0; s.px && i < (size_t)w * h; i++) {
                const unsigned char *p = d + header + 4 * i;       /* R, G, B, A */
                s.px[i] = (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
            }
            if (s.px) { s.w = (int)w; s.h = (int)h; }
        }
    }
    free(d);
    if (!s.px) { printf("FAIL: no screenshot\n"); fails++; return s; }
    static int taken;
    char path[512];
    snprintf(path, sizeof path, "%s/%02d-%s.ppm", shots_dir, ++taken, app_name);
    FILE *f = fopen(path, "wb");
    if (f) {
        fprintf(f, "P6\n%d %d\n255\n", s.w / 4, s.h / 4);
        for (int y = 0; y < s.h / 4 * 4; y += 4)
            for (int x = 0; x < s.w / 4 * 4; x += 4) {
                uint32_t c = s.px[(size_t)y * s.w + x];
                unsigned char rgb[3] = { (unsigned char)(c >> 16), (unsigned char)(c >> 8), (unsigned char)c };
                fwrite(rgb, 1, 3, f);
            }
        fclose(f);
    }
    return s;
}

static uint32_t at(const shot *s, int x, int y)
{
    if (!s->px || x < 0 || y < 0 || x >= s->w || y >= s->h) return 0xff000000u;
    return s->px[(size_t)y * s->w + x];
}

/* how many pixels of r differ between a and b */
static long changed(const shot *a, const shot *b, box r)
{
    long n = 0;
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w; x++)
            n += at(a, x, y) != at(b, x, y);
    return n;
}

static box around(int x, int y, int r) { box b = { x - r, y - r, 2 * r, 2 * r }; return b; }

/* ------------------------------------------------------------------ apps */

static char pkg[64];

/* as the launcher starts the app under test, or brings it back */
static void launch(void)
{
    sh("shell am start -W -a android.intent.action.MAIN -c android.intent.category.LAUNCHER "
       "-n %s/android.app.NativeActivity", pkg);
}

/* install and start an app afresh; its screen once it has drawn */
static int start(const char *name, screen *s)
{
    stopped = 0;
    app_name = name;
    snprintf(pkg, sizeof pkg, "org.capk.%s", name);
    printf("%-7s ", name);
    fflush(stdout);
    /* an app that is open while it is installed is started again by Android, in its old task: if
       something else than the launcher opened that, restart would not come back to the same activity */
    sh("shell am force-stop %s", pkg);
    if (sh("install -r %s/apps/%s/build/%s.apk", top, name, name)) {
        printf("\nFAIL %s: cannot install\n", name);
        fails++;
        return -1;
    }
    sh("shell am force-stop %s", pkg);
    sh("logcat -b all -c");
    launch();
    for (int t = 0; t < 10000; t += 500) {
        if (!list(s) && s->w > 0 && s->frames > 0) { msleep(500); return 0; }
        msleep(500);
    }
    printf("\nFAIL %s: no frame drawn (is test mode on, the screen awake?)\n", name);
    fails++;
    return -1;
}

/* Android has the app's saved state. The app logs that it saved it up to a second before that, and what
   is killed in between starts afresh. */
static int state_kept(int ms)
{
    for (int t = 0; t < ms; t += 200) {
        char *d = out(NULL, "shell dumpsys activity activities | grep -A60 'Hist.*%s/' | grep -m1 -o 'mHaveState=[a-z]*'", pkg);
        int have = !strncmp(d, "mHaveState=true", 15);
        free(d);
        if (have) return 1;
        msleep(200);
    }
    return 0;
}

/* Home, the process killed in the background, then started again from the launcher:
   Android restarts it with its saved state */
static int restart(screen *s)
{
    if (stopped) return list(s);
    sh("logcat -c");
    sh("shell input keyevent HOME");
    int saved = wait_log("onSaveInstanceState", 5000) && state_kept(5000);
    sh("shell am kill %s", pkg);
    msleep(500);
    char *pid = out(NULL, "shell pidof %s", pkg);
    int killed = !*pid;
    free(pid);
    launch();
    int restarted = wait_log("onCreate", 10000);
    NEED(saved && killed && restarted, "restart: saved %d, killed %d, restarted %d", saved,
          killed, restarted);
    msleep(800);
    return list(s);
}

/* the app is still running and nothing crashed. The crash log says why a test stopped, if the
   app did not survive it. */
static void finish(void)
{
    if (stopped) printf("%s stopped there: the rest needs what failed\n", app_name);
    stopped = 0;
    char *pid = out(NULL, "shell pidof %s", pkg);
    CHECK(*pid, "the process is gone");
    free(pid);
    char *crash = out(NULL, "logcat -d -b crash");
    CHECK(!strstr(crash, pkg) && !strstr(crash, "Fatal signal"), "crash log:\n%.600s", crash);
    free(crash);
    sh("shell am force-stop %s", pkg);
    printf("done\n");
}

/* the sum of a pixel's red, green and blue: 0 black to 765 white */
static int brightness(uint32_t px) { return (int)((px >> 16 & 255) + (px >> 8 & 255) + (px & 255)); }

/* the theme button goes AUTO, LIGHT, DARK, AUTO; the page (at x, y) turns light, then dark */
static void check_theme(screen *s, int x, int y)
{
    NEED(press("AUTO"), "no theme button");
    CHECK(wait_log("theme: LIGHT, light", 3000), "AUTO does not go to LIGHT");
    msleep(400);
    shot l = take();
    CHECK(brightness(at(&l, x, y)) > 600, "LIGHT is not light: %06x", (unsigned)at(&l, x, y));
    restart(s);
    CHECK(log_has("theme: LIGHT, light"), "the theme is not kept");
    NEED(press("LIGHT") && wait_log("theme: DARK, dark", 3000), "LIGHT does not go to DARK");
    msleep(400);
    shot d = take();
    CHECK(brightness(at(&d, x, y)) < 150, "DARK is not dark: %06x", (unsigned)at(&d, x, y));
    NEED(press("DARK") && wait_log("theme: AUTO", 3000), "DARK does not go back to AUTO");
    free(l.px);
    free(d.px);
}

/* the place on the screen of whatever launcher or dialog is up, whose text or description starts
   with `what` */
static int on_screen(const char *what, box *b)
{
    if (stopped) return 0;
    char find[64], *d = out(NULL, "shell 'uiautomator dump /data/local/tmp/capk-ui.xml >/dev/null && "
                                  "cat /data/local/tmp/capk-ui.xml; rm -f /data/local/tmp/capk-ui.xml'");
    snprintf(find, sizeof find, "=\"%s", what);
    char *at = strstr(d, find), *where = at ? strstr(at, "bounds=\"") : NULL;
    int x1, y1;
    int ok = where && sscanf(where, "bounds=\"[%d,%d][%d,%d]", &b->x, &b->y, &x1, &y1) == 4;
    if (ok) { b->w = x1 - b->x; b->h = y1 - b->y; }
    free(d);
    return ok;
}

/* SHARE brings the share sheet up, which is Android's; back from it */
static int sheet_opens(void)
{
    int up = 0;
    if (!press("SHARE")) return 0;
    for (int t = 0; t < 5000 && !up; t += 500) {
        msleep(500);
        char *d = out(NULL, "shell 'dumpsys window | grep mCurrentFocus'");
        up = strstr(d, "Chooser") != NULL;
        free(d);
    }
    msleep(500);
    sh("shell input keyevent BACK");
    msleep(1000);
    return up;
}

/* SHARE, and then that app in the sheet; the log starts there */
static int share_to(const screen *s, const char *label)
{
    box b;
    if (!press("SHARE")) return 0;
    msleep(1500);
    for (int i = 0; i < 5; i++) {
        if (on_screen(label, &b) && b.y + b.h <= s->h - s->bottom) {
            sh("logcat -c");
            tap_box(b);
            return 1;
        }
        sh("shell input swipe %d %d %d %d 500", s->w / 2, s->h * 4 / 5, s->w / 2, s->h * 2 / 5);      /* from inside it */
        msleep(800);
    }
    sh("shell input keyevent BACK");
    return 0;
}

static void test_hello(void)
{
    screen s;
    sh("shell pm clear org.capk.hello");          /* the theme from before: AUTO */
    if (start("hello", &s)) return;
    shot a = take();
    int x = s.w / 2, y = s.h * 3 / 4;
    tap(x, y);
    msleep(500);
    shot b = take();
    CHECK(changed(&a, &b, around(x, y, dp(&s, 10))) > dp(&s, 10) * dp(&s, 10), "a tap draws a circle");
    restart(&s);
    CHECK(log_has("hello from C! (restarted)"), "the tap count is restored");
    free(a.px); free(b.px);
    check_theme(&s, dp(&s, 4), s.h * 3 / 4);
    finish();
}

static void test_bounce(void)
{
    screen s;
    if (start("bounce", &s)) return;
    box below = { 0, s.h / 3, s.w, s.h * 2 / 3 - s.bottom };     /* the balls' part */
    box all = { 0, s.top, s.w, s.h - s.top - s.bottom };         /* all but the status bar */
    shot a = take();
    msleep(150);
    shot b = take();
    CHECK(changed(&a, &b, below) > 0, "the balls move");
    tap(s.w / 2, s.top + dp(&s, 4));                             /* the bar: pause */
    msleep(500);
    shot c = take();
    msleep(300);
    shot d = take();
    CHECK(changed(&c, &d, all) == 0, "paused: %ld pixels changed", changed(&c, &d, all));
    tap(s.w / 2, s.top + dp(&s, 4));
    restart(&s);
    CHECK(log_has("bounce: init, restarted"), "the balls are restored");
    free(a.px); free(b.px); free(c.px); free(d.px);
    finish();
}

static void test_paint(void)
{
    screen s;
    box clear = {0};
    if (start("paint", &s)) return;
    NEED(button(&s, "CLEAR", &clear) && button(&s, "UNDO", &(box){0}), "no CLEAR and UNDO buttons");
    tap_box(clear);                       /* a picture from before, if any */
    msleep(400);
    int y0 = clear.y + clear.h + dp(&s, 8);
    box canvas = { 0, y0, s.w, s.h - s.bottom - y0 };
    int cy = y0 + canvas.h / 2;
    shot a = take();
    sh("shell input swipe %d %d %d %d 300", s.w / 4, cy, s.w * 3 / 4, cy);
    msleep(500);
    shot b = take();
    box line = { s.w / 4 + dp(&s, 10), cy - 1, s.w / 2 - dp(&s, 20), 3 };
    CHECK(changed(&a, &b, line) > line.w * line.h * 9 / 10, "a swipe draws a line: %ld of %d",
          changed(&a, &b, line), line.w * line.h);
    restart(&s);
    shot c = take();
    CHECK(changed(&b, &c, canvas) == 0, "the picture is loaded again: %ld pixels differ",
          changed(&b, &c, canvas));
    NEED(press("CLEAR"), "no CLEAR button after the restart");
    shot d = take();
    CHECK(changed(&a, &d, canvas) == 0, "CLEAR empties the canvas: %ld pixels differ",
          changed(&a, &d, canvas));
    free(a.px); free(b.px); free(c.px); free(d.px);
    finish();
}

static void test_tilt(void)
{
    screen s;
    if (start("tilt", &s)) return;
    int still = log_has("no accelerometer");     /* marbles roll only with a sensor */
    NEED(press("CLEAR"), "no CLEAR button");
    box board = { 0, s.top + dp(&s, 60), s.w, s.h - s.top - s.bottom - dp(&s, 60) };
    shot a = take();
    int xs[3] = { s.w / 4, s.w * 3 / 4, s.w / 2 }, ys[3] = { s.h / 3, s.h / 2, s.h * 3 / 4 };
    for (int i = 0; i < 3; i++) tap(xs[i], ys[i]);
    msleep(500);
    shot b = take();
    if (still)
        for (int i = 0; i < 3; i++)
            CHECK(changed(&a, &b, around(xs[i], ys[i], dp(&s, 4))) > 0, "no marble at tap %d", i + 1);
    else
        CHECK(changed(&a, &b, board) > 0, "no marbles");
    restart(&s);
    shot c = take();
    if (still)
        CHECK(changed(&b, &c, board) == 0, "the marbles are restored: %ld pixels differ",
              changed(&b, &c, board));
    NEED(press("CLEAR"), "no CLEAR button after the restart");
    shot d = take();
    CHECK(changed(&a, &d, board) == 0, "CLEAR empties the board: %ld pixels differ",
          changed(&a, &d, board));
    free(a.px); free(b.px); free(c.px); free(d.px);
    finish();
}

static void test_devinfo(void)
{
    screen s;
    if (start("devinfo", &s)) return;
    CHECK(log_has("CPUs,"), "the device line is logged");
    int tall = log_has("taller than the window");
    box body = { 0, s.top + dp(&s, 60), s.w, s.h - s.top - s.bottom - dp(&s, 60) };
    shot a = take();
    uint32_t bar = at(&a, s.w / 2, s.top + dp(&s, 4));
    /* RGB(90, 70, 160) light, RGB(62, 48, 120) dark */
    CHECK(bar == 0x5a46a0 || bar == 0x3e3078, "the title bar is drawn: %06x", (unsigned)bar);
    int x = s.w / 2, y0 = s.h * 3 / 4, y1 = s.h / 3;
    sh("shell input swipe %d %d %d %d 400", x, y0, x, y1);
    msleep(500);
    shot b = take();
    if (tall) CHECK(changed(&a, &b, body) > 0, "a drag scrolls the list");
    sh("shell input swipe %d %d %d %d 400", x, y1, x, y0 + (y0 - y1));      /* past the top */
    msleep(500);
    shot c = take();
    CHECK(changed(&a, &c, body) == 0, "dragging back shows the top again: %ld pixels differ",
          changed(&a, &c, body));
    free(a.px); free(b.px); free(c.px);
    finish();
}

static void test_timer(void)
{
    screen s;
    sh("shell pm clear org.capk.timer");          /* its state is in a file: start afresh */
    sh("shell pm grant org.capk.timer android.permission.POST_NOTIFICATIONS");  /* no prompt */
    if (start("timer", &s)) return;
    box digits = { 0, s.top + dp(&s, 80), s.w, dp(&s, 100) };

    NEED(press("START"), "no START button");
    msleep(500);
    shot a = take();
    msleep(700);
    shot b = take();
    CHECK(changed(&a, &b, digits) > 0, "the stopwatch runs");
    NEED(press("LAP"), "no LAP button while it runs");
    restart(&s);                                  /* it keeps running in the saved state */
    CHECK(log_has("timer: restored: stopwatch running"), "the running stopwatch is restored");
    NEED(press("STOP"), "no STOP button after the restart");
    shot c = take();
    msleep(700);
    shot d = take();
    CHECK(changed(&c, &d, digits) == 0, "stopped: %ld pixels changed", changed(&c, &d, digits));
    NEED(press("RESET"), "no RESET button when stopped");

    /* hours: +1 H on the 5 minutes it starts with */
    sh("logcat -c");
    NEED(press("TIMER") && press("+1 H") && press("START"), "the timer's hour buttons");
    CHECK(wait_log("timer: started, 1:05:00", 3000), "+1 H does not add an hour");
    NEED(press("RESET"), "no RESET while the timer runs");

    /* a 10 s countdown: its end is a timerfd on the looper */
    NEED(press("1 MIN") && press("-1 MIN") && press("+10 S"), "the timer's buttons");
    sh("logcat -c");
    NEED(press("START"), "no START button on the timer");
    CHECK(wait_log("timer: done", 15000), "the timer ends");
    CHECK(log_has("timer: ringing"), "it rings");
    NEED(press("STOP"), "no STOP button while it rings");
    screen after;
    box start_b = {0};
    NEED(!list(&after) && button(&after, "START", &start_b), "STOP sets it back");

    /* away: a running countdown is a notification, and its end, in the background, an alert
       that rings; back in the app, the app rings instead and the notifications go */
    NEED(press("START"), "no START button for the background countdown");
    sh("logcat -c");
    sh("shell am start -W -a android.intent.action.MAIN -c android.intent.category.HOME");
    msleep(1500);
    char *notes = out(NULL, "shell dumpsys notification --noredact");
    CHECK(strstr(notes, "android.title=String (Timer)") != NULL, "no notification while it runs");
    free(notes);
    NEED(wait_log("timer: alert posted", 15000), "no alert at the end in the background");
    sh("logcat -c");
    launch();
    CHECK(wait_log("timer: ringing", 5000), "back in the app, it does not ring");
    msleep(800);
    NEED(press("STOP"), "no STOP button after coming back");
    notes = out(NULL, "shell dumpsys notification");
    CHECK(strstr(notes, "pkg=org.capk.timer") == NULL, "its notifications are still there");
    free(notes);

    /* killed in the background, as a swipe off the recents does: the alarm starts the app
       again, which posts the alert */
    NEED(press("START"), "no START button for the killed countdown");
    sh("shell am start -W -a android.intent.action.MAIN -c android.intent.category.HOME");
    msleep(1500);
    sh("logcat -c");
    sh("shell am kill org.capk.timer");
    msleep(500);
    char *pid = out(NULL, "shell pidof org.capk.timer");
    CHECK(!pid[strspn(pid, " \r\n")], "am kill leaves it running");
    free(pid);
    NEED(wait_log("timer: alert posted", 15000), "killed, no alert at the end");
    CHECK(log_has("started by a broadcast"), "the alert is not from a new process");
    launch();
    CHECK(wait_log("timer: ringing", 5000), "opened after the alert, it does not ring");
    msleep(800);
    NEED(press("STOP"), "no STOP button after the alarm started it");

    /* the alarm: RESET makes it the next whole minute, when it rings; SNOOZE sets it 10
       minutes on, a restart keeps it, and CANCEL stops it */
    msleep(5000);               /* the alert's banner stays over the tabs for a moment */
    sh("logcat -c");
    NEED(press("ALARM") && press("RESET") && press("SET"), "the alarm's buttons");
    NEED(wait_log("timer: alarm set for ", 3000), "the alarm is not set");
    CHECK(wait_log("timer: alarm done", 70000), "the alarm does not go off");
    CHECK(log_has("timer: ringing"), "the alarm does not ring");
    NEED(press("SNOOZE") && wait_log("timer: alarm snoozed to ", 3000), "no SNOOZE");
    restart(&s);
    CHECK(log_has("alarm state 1"), "the snoozed alarm is not kept");
    NEED(press("CANCEL") && wait_log("timer: alarm cancelled", 3000), "no CANCEL");
    CHECK(!list(&s) && button(&s, "SET", &(box){0}),
          "cancelled, the alarm can be set again");
    free(a.px); free(b.px); free(c.px); free(d.px);
    finish();
}

/* press each label in turn (separated by spaces). One listing of the screen serves until a
   base tab (DEC, HEX, BIN) moves calc's keys: listing costs a key event and a log dump. */
static int keys(const char *labels)
{
    char buf[256], *save = NULL;
    screen s;
    int listed = 0;
    snprintf(buf, sizeof buf, "%s", labels);
    for (char *l = strtok_r(buf, " ", &save); l; l = strtok_r(NULL, " ", &save)) {
        box b = {0};
        if (!listed && list(&s)) return 0;
        listed = 1;
        if (!button(&s, l, &b)) { printf("no key %s\n", l); return 0; }
        tap_box(b);
        if (!strcmp(l, "DEC") || !strcmp(l, "HEX") || !strcmp(l, "BIN")) {
            msleep(400);                              /* the new keys drawn, then listed */
            listed = 0;
        }
    }
    msleep(400);
    return 1;
}

static void test_calc(void)
{
    screen s;
    sh("shell pm clear org.capk.calc");           /* no history from before */
    if (start("calc", &s)) return;
    sh("logcat -c");
    NEED(keys("1 2 + 3 * 4 ="), "the DEC keys");
    CHECK(wait_log("calc: 12+3*4 = 24", 3000), "12+3*4 is not 24");
    NEED(keys("1 / 3 ="), "the DEC keys");
    CHECK(wait_log("calc: 1/3 = 0.333333333333333", 3000), "1/3 is not 0.333333333333333");
    /* to HEX: the value converts; the bitwise operators */
    NEED(keys("AC 2 5 5 HEX AND 0 F ="), "the HEX keys");
    CHECK(wait_log("calc: FF AND F = F", 3000), "255 is not FF in HEX, or FF AND F is not F");
    /* BIN, in 8 bits: NOT on the value */
    NEED(keys("BIN") && press("64 BIT") && keys("AC 1 1 1 1 NOT ="), "the BIN keys");
    CHECK(wait_log("calc: NOT 1111 = 11110000", 3000), "NOT 1111 in 8 bits is not 11110000");
    /* all of it is kept: the base, the word size, the history and the value */
    restart(&s);
    CHECK(log_has("calc: BIN, 8 bits, 4 in the history"), "the state is not kept");
    NEED(keys("DEC + 2 0 ="), "the DEC keys after the restart");
    CHECK(wait_log("calc: -16+20 = 4", 3000), "11110000 in 8 bits is not -16 in DEC");
    finish();
}

static void test_snake(void)
{
    screen s;
    box mid = {0};
    sh("shell pm clear org.capk.snake");          /* no game or best score from before */
    if (start("snake", &s)) return;
    sh("logcat -c");
    /* the snake heads right, and the first food is straight ahead: then the wall */
    NEED(press("RIGHT"), "no RIGHT key");
    CHECK(wait_log("snake: start", 3000), "RIGHT does not start a game");
    CHECK(wait_log("snake: ate, score 1", 4000), "the snake does not eat the first food");
    CHECK(wait_log("snake: over, score ", 5000), "the snake does not hit the wall");
    /* the best score is kept */
    restart(&s);
    CHECK(log_has("snake: over, score ") && !log_has(", best 0"), "the best score is not kept");
    /* the middle of the pad starts a game, then pauses it; a paused game is kept */
    NEED(button(&s, "PLAY", &mid), "no PLAY key");
    sh("logcat -c");
    tap_box(mid);
    msleep(300);
    tap_box(mid);
    CHECK(wait_log("snake: paused", 3000), "PLAY then PAUSE does not pause");
    restart(&s);
    CHECK(log_has("snake: paused, score 0"), "the paused game is not kept");
    /* an arrow goes on with it, and up is the wall */
    NEED(press("UP"), "no UP key");
    CHECK(wait_log("snake: resumed", 3000), "UP does not go on with the game");
    CHECK(wait_log("snake: over, score 0", 5000), "the snake does not hit the top wall");
    finish();
}

static void test_keys(void)
{
    screen s;
    box sine = {0}, saw = {0};
    if (start("keys", &s)) return;
    NEED(button(&s, "SINE", &sine) && button(&s, "SAW", &saw), "no SINE and SAW buttons");
    tap_box(sine);
    msleep(400);
    shot a = take();
    uint32_t on = at(&a, sine.x + 2, sine.y + 2), off = at(&a, saw.x + 2, saw.y + 2);
    CHECK(on != off, "the selected wave looks different");
    tap_box(saw);
    msleep(400);
    shot b = take();
    CHECK(at(&b, saw.x + 2, saw.y + 2) == on && at(&b, sine.x + 2, sine.y + 2) == off,
          "tapping SAW selects it");
    restart(&s);
    shot c = take();
    CHECK(at(&c, saw.x + 2, saw.y + 2) == on, "SAW is still selected after the restart");
    free(a.px); free(b.px); free(c.px);
    finish();
}

/* ------------------------------------------------------------------ rotation */

/* every button inside the safe area and none on another: one check, the first fault */
#define CAMERA "android.permission.CAMERA"

static void check_buttons(const screen *s, const char *how)
{
    char fault[200] = "";
    for (int i = 0; i < s->n && !*fault; i++) {
        box b = s->b[i];
        if (b.x < s->left || b.y < s->top || b.x + b.w > s->w - s->right ||
            b.y + b.h > s->h - s->bottom)
            snprintf(fault, sizeof fault, "%s at %d,%d %dx%d is outside the safe area (%dx%d, "
                     "insets T %d B %d L %d R %d)", s->label[i], b.x, b.y, b.w, b.h, s->w, s->h,
                     s->top, s->bottom, s->left, s->right);
        for (int k = i + 1; k < s->n && !*fault; k++) {
            box c = s->b[k];
            if (b.x + b.w > c.x && c.x + c.w > b.x && b.y + b.h > c.y && c.y + c.h > b.y)
                snprintf(fault, sizeof fault, "%s and %s overlap", s->label[i], s->label[k]);
        }
    }
    CHECK(!*fault, "%s: %s", how, fault);
}

/* turned to landscape and back: each app redrawn at the new size, in the same process (the
   manifests handle the change), its buttons in the safe area, and the theme button, which
   every app has, working while turned: taps land where the buttons are drawn. tilt is
   portrait only (its manifest): it must stay so, and still be drawn. */
static void test_rotation(void)
{
    char where[512];
    glob_t found;                                                  /* every app: .../apps/NAME/Makefile */
    snprintf(where, sizeof where, "%s/apps/*/Makefile", top);
    NEED(!glob(where, 0, NULL, &found), "no apps in %s", where);
    char **apps = found.gl_pathv;
    size_t napps = found.gl_pathc;
    for (size_t i = 0; i < napps; i++) {
        *strrchr(apps[i], '/') = 0;
        memmove(apps[i], strrchr(apps[i], '/') + 1, strlen(strrchr(apps[i], '/')));
    }
    char *was = out(NULL, "shell wm user-rotation");               /* "lock 0" or "free" */
    was[strcspn(was, "\r\n")] = 0;
    sh("shell wm user-rotation lock 0");
    /* only the apps asked for with it (ONLY="fonts rotation"), or all if none was */
    int some = 0;
    for (size_t i = 0; i < napps; i++)
        for (int k = 0; k < nasked; k++) some |= !strcmp(asked[k], apps[i]);
    for (size_t i = 0; i < napps; i++) {
        int want = !some;
        for (int k = 0; k < nasked; k++) want |= !strcmp(asked[k], apps[i]);
        if (!want) continue;
        screen s;
        if (!strcmp(apps[i], "tuner") &&
            !sh("install -r %s/apps/tuner/build/tuner.apk", top))  /* no permission dialog */
            sh("shell pm grant org.capk.tuner android.permission.RECORD_AUDIO");
        if (!strcmp(apps[i], "camera") && !sh("install -r %s/apps/camera/build/camera.apk", top))
            sh("shell pm grant org.capk.camera " CAMERA);
        if (!strcmp(apps[i], "scan") && !sh("install -r %s/apps/scan/build/scan.apk", top))
            sh("shell pm grant org.capk.scan " CAMERA);
        if (start(apps[i], &s)) continue;
        int upright = !strcmp(apps[i], "tilt") || !strcmp(apps[i], "maze");
        printf(upright ? "kept upright " : "turned ");
        fflush(stdout);
        char *pid = out(NULL, "shell pidof %s", pkg);
        check_buttons(&s, "portrait");
        for (int turn = 1; turn >= 0; turn--) {
            const char *how = turn ? "landscape" : "portrait";
            sh("logcat -c");
            sh("shell wm user-rotation lock %d", turn);
            if (upright) msleep(2000);
            else CHECK(wait_log(turn ? ", landscape, " : ", portrait, ", 5000), "%s: no change",
                       how);
            msleep(1000);
            CHECK(!list(&s) && (turn && !upright ? s.w > s.h : s.w < s.h), "%s: drawn at %dx%d",
                  how, s.w, s.h);
            check_buttons(&s, how);
            /* upright on a turned display, Waydroid shows the app as a strip in the middle,
               where the window's coordinates are not the display's that taps use */
            if (!turn || upright) continue;
            /* round the three settings, from whichever the app has, back to it */
            static const char *const names[3] = { "AUTO", "LIGHT", "DARK" };
            box b = {0};
            int k = 0;
            while (k < 3 && !button(&s, names[k], &b)) k++;
            CHECK(k < 3, "%s: no theme button", how);
            for (int n = 0; k < 3 && n < 3; n++, k = (k + 1) % 3) {
                char want[32];
                snprintf(want, sizeof want, "theme: %s", names[(k + 1) % 3]);
                sh("logcat -c");
                int pressed = press(names[k]);
                CHECK(pressed && wait_log(want, 3000), "%s: %s does not go to %s%s", how,
                      names[k], names[(k + 1) % 3], pressed ? "" : " (no such button)");
            }
        }
        char *now = out(NULL, "shell pidof %s", pkg);
        CHECK(*pid && !strcmp(pid, now), "restarted by the turn (pid %s, now %s)", pid, now);
        free(pid);
        free(now);
        finish();
    }
    sh("shell wm user-rotation %s", *was ? was : "lock 0");
    free(was);
    globfree(&found);
}

/* ------------------------------------------------------------------ Waydroid's sound */

/* pactl's output, run against the PulseAudio daemon scripts/waydroid.sh starts for Waydroid
   on this host; NULL if it fails (no such daemon) */
static char *pactl(const char *fmt, ...)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt) return NULL;
    char args[300], cmd[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(args, sizeof args, fmt, ap);
    va_end(ap);
    snprintf(cmd, sizeof cmd, "PULSE_SERVER=unix:%s/waydroid-pulse/native pactl %s 2>/dev/null",
             rt, args);
    FILE *f = popen(cmd, "r");
    if (!f) return NULL;
    char *o = calloc(1, 4096);
    size_t n = o ? fread(o, 1, 4095, f) : 0;
    o[n] = 0;
    if (pclose(f)) { free(o); return NULL; }
    return o;
}

/* a module loaded into it: its index, or -1 */
static int pulse_load(const char *module)
{
    char *o = pactl("load-module %s", module);
    int id = o && *o ? atoi(o) : -1;
    free(o);
    return id;
}

static void pulse_unload(int id)
{
    if (id >= 0) free(pactl("unload-module %d", id));
}

/* Waydroid's microphone is the daemon's default source: a sine source there is a tone that
   Waydroid hears. The module's index, or -1. */
static int tone(int hz)
{
    char m[120];
    snprintf(m, sizeof m, "module-sine-source source_name=capk_tone frequency=%d rate=48000", hz);
    int id = pulse_load(m);
    if (id >= 0) free(pactl("set-default-source capk_tone"));
    return id;
}

static void tone_off(int id) { pulse_unload(id); }

/* the pitch of a recorded sine, from its rising zero crossings over the loud part; 0 if
   there is no loud part. *peak: the loudest sample, of 32767. */
static double sine_pitch(const int16_t *x, size_t n, int rate, int *peak)
{
    int top = 0;
    for (size_t i = 0; i < n; i++) if (abs(x[i]) > top) top = abs(x[i]);
    *peak = top;
    if (top < 1000) return 0;
    /* the loud part: from the first sample over a quarter of the peak to the last */
    size_t a = 0, b = n;
    while (a < n && abs(x[a]) < top / 4) a++;
    while (b > a && abs(x[b - 1]) < top / 4) b--;
    double first = -1, last = -1;
    int crossings = 0;
    for (size_t i = a + 1; i < b; i++)
        if (x[i - 1] < 0 && x[i] >= 0) {
            double t = (double)(i - 1) + (double)-x[i - 1] / (double)(x[i] - x[i - 1]);
            if (first < 0) first = t;
            last = t;
            crossings++;
        }
    return crossings > 10 ? (double)(crossings - 1) * rate / (last - first) : 0;
}

/* keys' lowest white key held, recorded from a null sink: a C, as sine. Waydroid only: the
   sound goes to a null sink in the daemon for the test, not to the speakers. */
static void test_sound(void)
{
    char *brand = out(NULL, "shell getprop ro.product.brand");
    int waydroid = !strncmp(brand, "waydroid", 8);
    free(brand);
    char *info = waydroid ? pactl("info") : NULL;
    if (!info) {
        printf("sound   (skipped: %s)\n", waydroid ? "Waydroid's PulseAudio daemon is not "
               "running here" : "a phone's sound cannot be recorded");
        return;
    }
    char old_sink[128] = "";
    char *d = strstr(info, "Default Sink: ");
    if (d) sscanf(d + 14, "%127s", old_sink);
    free(info);
    int null = pulse_load("module-null-sink sink_name=capk_null rate=48000 channels=1");
    free(pactl("set-default-sink capk_null"));

    screen s;
    box sine = {0};
    if (start("keys", &s) == 0) {
        NEED(button(&s, "SINE", &sine), "no SINE button");
        tap_box(sine);
        msleep(300);
        /* whatever Android already plays moves to the null sink too */
        char *inputs = pactl("list short sink-inputs");
        for (char *l = inputs; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
            if (atoi(l) > 0) free(pactl("move-sink-input %d capk_null", atoi(l)));
        free(inputs);
        char raw[600], cmd[900];
        snprintf(raw, sizeof raw, "%s/sound.raw", shots_dir);
        snprintf(cmd, sizeof cmd, "PULSE_SERVER=unix:%s/waydroid-pulse/native timeout 2.5 parec "
                 "-d capk_null.monitor --format=s16le --channels=1 --rate=48000 --raw > '%s' "
                 "2>/dev/null &", getenv("XDG_RUNTIME_DIR"), raw);
        if (system(cmd)) fprintf(stderr, "parec did not start\n");
        msleep(300);
        int x = dp(&s, 12), y = s.h - s.bottom - dp(&s, 24);      /* the lowest white key */
        sh("shell input motionevent DOWN %d %d", x, y);
        msleep(1200);
        sh("shell input motionevent UP %d %d", x, y);
        msleep(1300);                                   /* parec ends at 2.5 s */
        FILE *f = fopen(raw, "rb");
        static int16_t rec[48000 * 3];
        size_t n = f ? fread(rec, 2, sizeof rec / 2, f) : 0;
        if (f) fclose(f);
        int peak;
        double hz = sine_pitch(rec, n, 48000, &peak);
        /* the nearest C: 130.81 Hz times a power of two */
        double c = 130.8128 * pow(2, round(log2(hz > 0 ? hz / 130.8128 : 1)));
        double cents = hz > 0 ? 1200 * log2(hz / c) : 0;
        printf("(%.2f Hz, %+.1f cents) ", hz, cents);
        CHECK(n > 48000 && peak > 1000, "no sound recorded (%zu samples, peak %d)", n, peak);
        CHECK(hz > 0 && fabs(cents) < 5, "the lowest white key plays %.2f Hz, not a C (%.2f Hz, "
              "%+.1f cents)", hz, c, cents);
        finish();
    }
    if (*old_sink) free(pactl("set-default-sink %s", old_sink));
    pulse_unload(null);
}

static void test_tuner(void)
{
    screen s;
    /* without the permission: the system asks; granted, the tuner listens on resuming */
    app_name = "tuner";
    snprintf(pkg, sizeof pkg, "org.capk.tuner");        /* for finish, before any start */
    printf("%-7s ", "tuner");
    fflush(stdout);
    if (sh("install -r %s/apps/tuner/build/tuner.apk", top)) {
        printf("\nFAIL tuner: cannot install\n");
        fails++;
        return;
    }
    sh("shell am force-stop org.capk.tuner");
    sh("shell pm revoke org.capk.tuner android.permission.RECORD_AUDIO");
    sh("logcat -c");
    sh("shell am start -W -n org.capk.tuner/android.app.NativeActivity");
    CHECK(wait_log("record: waiting for the RECORD_AUDIO permission", 5000),
          "no wait for the permission");
    CHECK(wait_log("tuner: no microphone permission", 3000), "the tuner does not say it is off");
    sh("shell pm grant org.capk.tuner android.permission.RECORD_AUDIO");   /* the dialog goes */
    NEED(wait_log("tuner: listening", 5000), "granted, the tuner does not listen");
    CHECK(wait_log(" Hz, 1 channels", 3000) && log_has("record: "), "no microphone stream");
    if (stopped) { finish(); return; }
    printf("\n");

    if (start("tuner", &s)) return;
    CHECK(log_has("tuner: listening"), "the tuner does not listen after a start");
    char *model = out(NULL, "shell getprop ro.product.brand");
    int waydroid = !strncmp(model, "waydroid", 8);
    free(model);
    static const struct { int hz; const char *note; } tones[] = {
        { 440, "tuner: heard A4, 440.0 Hz" }, { 262, "tuner: heard C4, 262.0 Hz" },
    };
    if (!waydroid) printf("(no tone: a phone hears the room) ");
    for (int i = 0; waydroid && i < 2; i++) {
        int id = tone(tones[i].hz);
        if (id < 0) {
            if (!i) printf("(no tone: Waydroid's PulseAudio daemon is not running here) ");
            break;
        }
        sh("shell am force-stop org.capk.tuner");     /* the stream reopens on the new source */
        sh("logcat -c");
        sh("shell am start -W -n org.capk.tuner/android.app.NativeActivity");
        CHECK(wait_log(tones[i].note, 5000), "%d Hz: not heard as \"%s\"", tones[i].hz,
              tones[i].note);
        tone_off(id);
    }
    restart(&s);
    CHECK(wait_log("tuner: listening", 3000), "the tuner does not listen after a restart");
    finish();
}

/* the text after `key` in the newest log line that has it, to the end of the line or the
   first of `stop`, into buf; 0 if there is none */
static int log_value(const char *key, const char *stop, char *buf, size_t n)
{
    char *log = out(NULL, "logcat -d -s capk:I"), *p, *last = NULL;
    for (p = log; (p = strstr(p, key)); p++) last = p + strlen(key);
    if (last) snprintf(buf, n, "%.*s", (int)strcspn(last, stop), last);
    free(log);
    return last != NULL;
}

/* camera: without the permission it waits; granted, the camera opens, and its frames come
   upright for the screen, taller than wide in portrait and wider in landscape. A photo is
   saved to DCIM/capk, a JPEG the media store knows, and shown small; a tap on it shows it
   whole. Each camera opens; the camera is let go while paused, and the one in use is kept
   across a restart. Waydroid's camera HAL cannot fill a reader's frames: there the app must
   say the camera failed, and not crash. The photos are the test's, and removed. */
static void test_camera(void)
{
    screen s;
    app_name = "camera";
    snprintf(pkg, sizeof pkg, "org.capk.camera");        /* for finish, before any start */
    printf("%-7s ", "camera");
    fflush(stdout);
    if (sh("install -r %s/apps/camera/build/camera.apk", top)) {
        printf("\nFAIL camera: cannot install\n");
        fails++;
        return;
    }
    sh("shell am force-stop org.capk.camera");
    sh("shell pm clear org.capk.camera");               /* the camera chosen, the last photo */
    sh("shell pm revoke org.capk.camera " CAMERA);
    sh("shell pm clear-permission-flags org.capk.camera " CAMERA " user-set user-fixed");
    sh("logcat -c");
    sh("shell am start -W -n org.capk.camera/android.app.NativeActivity");
    CHECK(wait_log("camera: waiting for the CAMERA permission", 5000),
          "no wait for the permission");
    sh("shell pm grant org.capk.camera " CAMERA);       /* the dialog goes, the app resumes */
    char *brand = out(NULL, "shell getprop ro.product.brand");
    int waydroid = !strncmp(brand, "waydroid", 8);
    free(brand);
    if (waydroid) {
        printf("(Waydroid: its camera HAL fails) ");
        CHECK(wait_log(": lost (", 5000), "granted, the camera does not open and fail");
        msleep(500);
        CHECK(!list(&s) && button(&s, "SHOOT", &(box){0}), "no screen after the failure");
        finish();
        return;
    }
    NEED(wait_log(" on the screen", 5000), "granted, no frames come");
    if (stopped) { finish(); return; }
    printf("\n");

    if (start("camera", &s)) return;
    char *lg = out(NULL, "logcat -d -s capk:I");
    int ncams = count(lg, ": facing ");
    free(lg);
    char v[160];
    int w = 0, h = 0;
    CHECK(wait_log(" on the screen", 5000) && log_value(": frames ", " ", v, sizeof v)
          && sscanf(v, "%dx%d", &w, &h) == 2 && h > w, "portrait: frames %dx%d", w, h);
    box view = { 0, s.top + dp(&s, 48), s.w, s.h - s.top - s.bottom - dp(&s, 168) };
    shot a = take();
    msleep(300);
    shot b = take();
    CHECK(changed(&a, &b, view) > 0, "the picture does not move");
    free(a.px);
    free(b.px);

    /* a photo: a JPEG in DCIM/capk, in the media store, and shown small */
    char path[160] = "", name[96] = "";
    sh("logcat -c");
    NEED(press("SHOOT") && wait_log("camera: saved ", 6000), "SHOOT saves no photo");
    if (log_value("camera: saved ", ",", path, sizeof path) && strrchr(path, '/')) {
        snprintf(name, sizeof name, "%s", strrchr(path, '/') + 1);
        char *head = out(NULL, "shell od -An -tx1 -N3 %s", path);
        CHECK(strstr(head, "ff d8 ff") != NULL, "%s is not a JPEG: %s", path, head);
        free(head);
        int known = 0;
        for (int t = 0; t < 5000 && !known; t += 500) {
            char *row = out(NULL, "shell \"content query --uri content://media/external/images/"
                            "media --projection _display_name:owner_package_name --where "
                            "\\\"_display_name='%s'\\\"\"", name);
            known = strstr(row, "owner_package_name=org.capk.camera") != NULL;
            free(row);
            if (!known) msleep(500);
        }
        CHECK(known, "%s is not in the media store", name);
    }
    CHECK(button_now("LAST"), "the photo is not shown small");
    shot live = take();
    NEED(press("LAST") && !button_now("SHOOT"), "LAST does not show the photo whole");
    shot whole = take();
    CHECK(changed(&live, &whole, view) > view.w * view.h / 4, "the photo does not show");
    free(live.px);
    free(whole.px);
    CHECK(sheet_opens() && !button_now("SHOOT"), "SHARE does not open the share sheet");
    tap(s.w / 2, s.h / 2);
    msleep(500);
    CHECK(button_now("SHOOT"), "a tap does not leave the photo");

    /* landscape: frames wider than tall; the photo turned with them */
    sh("logcat -c");
    sh("shell wm user-rotation lock 1");
    w = h = 0;
    CHECK(wait_log(" on the screen", 5000) && log_value(": frames ", " ", v, sizeof v)
          && sscanf(v, "%dx%d", &w, &h) == 2 && w > h, "landscape: frames %dx%d", w, h);
    sh("shell wm user-rotation lock 0");
    CHECK(wait_log(", portrait, ", 5000), "not back to portrait");
    msleep(1000);

    /* each camera in turn, round to the first; the camera button names the one in use */
    char first[64] = "", prev[64], id[64] = "";
    log_value("camera ", ":", first, sizeof first);
    snprintf(prev, sizeof prev, "%s", first);
    int opened = 0;
    for (int i = 0; i < ncams && ncams > 1; i++) {
        static const char *const names[] = { "BACK", "FRONT", "OTHER" };
        screen t;
        box cb = {0};
        int k = 0, listed = !list(&t);
        while (listed && k < 3 && !button(&t, names[k], &cb)) k++;
        if (!listed || k == 3) { CHECK(0, "no camera button"); break; }
        sh("logcat -c");
        tap_box(cb);
        if (wait_log(" on the screen", 5000) && log_value("camera ", ":", id, sizeof id)
            && strcmp(id, prev)) opened++;
        snprintf(prev, sizeof prev, "%s", id);
    }
    CHECK(ncams < 2 || (opened == ncams && !strcmp(id, first)),
          "%d of %d cameras opened, ending on %s (from %s)", opened, ncams, id, first);

    /* paused, the camera is let go; resumed, it opens again */
    sh("logcat -c");
    sh("shell input keyevent HOME");
    CHECK(wait_log("closed while paused", 3000), "the camera is kept while paused");
    sh("shell am start -W -n org.capk.camera/android.app.NativeActivity");
    CHECK(wait_log(" on the screen", 5000), "the camera does not open again on resume");
    msleep(500);

    /* the camera in use, kept across a restart */
    char used[64] = "";
    log_value("camera ", ":", used, sizeof used);
    restart(&s);
    char again[64] = "";
    CHECK(wait_log(" on the screen", 5000) && log_value("camera ", ":", again, sizeof again)
          && !strcmp(used, again), "after a restart: camera %s, not %s", again, used);
    if (*name) sh("shell rm -f %s", path);
    finish();
}

/* camera's videos: one that is stopped, one that ends as the app is left and one as it is closed, one that is cut short as the
   process ends, which the next start makes whole, and one of the other camera. What the picture shows does
   not matter: that the phone's decoder makes one of it, for the thumbnail and the review, does. */
static int video_saved(const char *log, char *path, size_t n, int least_ms)
{
    char ms[32] = "";
    if (!wait_log(log, 8000) || !log_value("camera: saved ", " ", path, n)) return 0;
    int made = log_value(" frames of sound, ", " ", ms, sizeof ms) && atoi(ms) >= least_ms;
    CHECK(made, "%s ms of %d are in %s", ms, least_ms, path);
    return 1;
}
static void test_film(void)
{
    screen s;
    char path[5][160] = { "" }, v[64];
    if (start("camera", &s)) return;
    sh("shell pm grant org.capk.camera " CAMERA);
    sh("shell pm grant org.capk.camera android.permission.RECORD_AUDIO");
    restart(&s);
    NEED(wait_log(" on the screen", 5000), "no frames come");
    msleep(300);
    sh("logcat -c");
    NEED(press("PHOTO") && wait_log(" on the screen", 5000), "PHOTO does not change to VIDEO");
    NEED(press("RECORD") && wait_log("film: the first picture", 5000), "RECORD does not");
    CHECK(log_has("with sound"), "it has no sound");
    msleep(3000);
    CHECK(!button_now("VIDEO") && !button_now("BACK"), "while it records, the camera can be changed");
    NEED(press("STOP") && video_saved("camera: saved ", path[0], sizeof *path, 2800), "STOP saves nothing");
    char *row = out(NULL, "shell ls -a /storage/emulated/0/DCIM/capk");
    CHECK(strstr(row, strrchr(path[0], '/') + 1) && !strstr(row, " .CAPK"), "it is not there, or a hidden one is: %.200s", row);
    free(row);
    msleep(1500);
    NEED(button_now("LAST"), "it is not shown small");
    NEED(press("LAST"), "no LAST");
    msleep(1500);
    CHECK(button_now("PLAY") && button_now("SHARE"), "it is not shown whole");
    press("PLAY");
    msleep(2500);
    row = out(NULL, "shell dumpsys activity activities");
    const char *top = strstr(row, "opResumedActivity");
    CHECK(top && !strstr(top, "org.capk.camera") + (strstr(top, "org.capk.camera") > strchr(top, '\n')), "PLAY opens nothing");
    free(row);
    sh("shell input keyevent BACK");                    /* the player's */
    msleep(1500);
    CHECK(button_now("PLAY"), "BACK does not come back from it");
    sh("shell input keyevent BACK");                    /* the review's */
    msleep(500);
    NEED(button_now("RECORD"), "BACK does not leave the review");

    sh("logcat -c");                                    /* left */
    NEED(press("RECORD") && wait_log("film: the first picture", 5000), "RECORD does not, the second time");
    msleep(1500);
    sh("shell input keyevent HOME");
    NEED(video_saved("camera: saved ", path[1], sizeof *path, 1300), "left, it is not saved");
    launch();
    msleep(1500);

    sh("logcat -c");                                    /* cut short */
    NEED(press("RECORD") && wait_log("film: the first picture", 5000), "RECORD does not, the third time");
    msleep(2500);
    sh("shell am force-stop org.capk.camera");
    sh("logcat -c");
    launch();
    NEED(video_saved("camera: saved ", path[2], sizeof *path, 2000), "cut short, it is not saved");
    row = out(NULL, "shell 'ls -a /storage/emulated/0/DCIM/capk; run-as org.capk.camera ls files'");
    CHECK(!strstr(row, "\n.CAPK") && !strstr(row, ".index"), "it leaves files: %.300s", row);
    free(row);
    wait_log(" on the screen", 5000);

    sh("logcat -c");                                    /* the front camera, and photos again */
    if (press("BACK") && wait_log(" on the screen", 5000)) {
        sh("logcat -c");
        NEED(press("PHOTO") && wait_log(" on the screen", 5000) && press("RECORD") && wait_log("film: the first picture", 5000),
             "RECORD does not with the front camera");
        msleep(1500);
        NEED(press("STOP") && video_saved("camera: saved ", path[3], sizeof *path, 1300), "nor does STOP");
        wait_log(" on the screen", 5000);
        msleep(500);
        sh("logcat -c");
        NEED(press("VIDEO") && wait_log(" on the screen", 5000), "VIDEO does not change to PHOTO");
        CHECK(log_value(", photos ", "\n", v, sizeof v) && button_now("SHOOT"), "it takes no photos then");
        sh("logcat -c");                                /* BACK closes the activity */
        NEED(press("PHOTO") && wait_log(" on the screen", 5000) && press("RECORD") && wait_log("film: the first picture", 5000),
             "RECORD does not, the last time");
        msleep(1500);
        sh("shell input keyevent BACK");
        NEED(video_saved("camera: saved ", path[4], sizeof *path, 1300), "closed, it is not saved");
    }
    for (int i = 0; i < 5; i++) if (strstr(path[i], "/DCIM/capk/CAPK_")) sh("shell rm -f %s", path[i]);
    finish();
}

/* Two images, which fetch's test serves (/capk-test.webp, /capk-test.png) and view's test
   puts in shared storage */
/* an animated WebP, 48x48, RGB(200, 30, 150) then RGB(30, 160, 90), 300 ms each,
   looping */
static const unsigned char animation[] = {
    0x52, 0x49, 0x46, 0x46, 0x88, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50, 0x56, 0x50, 0x38, 0x58,
    0x0a, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x2f, 0x00, 0x00, 0x2f, 0x00, 0x00, 0x41, 0x4e,
    0x49, 0x4d, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x41, 0x4e, 0x4d, 0x46,
    0x2a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2f, 0x00, 0x00, 0x2f, 0x00, 0x00,
    0x2c, 0x01, 0x00, 0x02, 0x56, 0x50, 0x38, 0x4c, 0x11, 0x00, 0x00, 0x00, 0x2f, 0x2f, 0xc0, 0x0b,
    0x00, 0x07, 0x50, 0x8f, 0x22, 0xd7, 0xb2, 0xff, 0x81, 0x88, 0xe8, 0x7f, 0x00, 0x00, 0x41, 0x4e,
    0x4d, 0x46, 0x2a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2f, 0x00, 0x00, 0x2f,
    0x00, 0x00, 0x2c, 0x01, 0x00, 0x00, 0x56, 0x50, 0x38, 0x4c, 0x11, 0x00, 0x00, 0x00, 0x2f, 0x2f,
    0xc0, 0x0b, 0x00, 0x07, 0x50, 0xd0, 0x7a, 0x54, 0xab, 0xff, 0x81, 0x88, 0xe8, 0x7f, 0x00, 0x00,
};
/* a 48x48 PNG of one color, RGB(200, 30, 150), so scaling cannot change it */
static const unsigned char picture[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x30, 0x00, 0x00, 0x00, 0x30, 0x08, 0x02, 0x00, 0x00, 0x00, 0xd8, 0x60, 0x6e,
    0xd0, 0x00, 0x00, 0x00, 0x3c, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0xed, 0xce, 0x01, 0x0d, 0x00,
    0x30, 0x08, 0x00, 0x20, 0x7d, 0x10, 0x63, 0x9b, 0xc9, 0x58, 0xaf, 0xe1, 0x1c, 0x24, 0x20, 0xa7,
    0x3a, 0x36, 0x79, 0xb1, 0x8c, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xd0, 0xe5, 0xd0,
    0x07, 0x8f, 0x4d, 0x01, 0xdc, 0x94, 0xbe, 0x22, 0x83, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e,
    0x44, 0xae, 0x42, 0x60, 0x82,
};

/* view: each sample decodes and shows; the GIF's colors come through exactly, and it plays;
   1:1 zooms in, a drag moves the picture, and the image and zoom survive a restart. OPEN asks
   for the photos permission, and then browses shared storage: a folder of images opens, and
   PREV and NEXT go through it. */
#define VIEW_DIR "/storage/emulated/0/Pictures/capk-test"
#define PHOTOS "android.permission.READ_MEDIA_IMAGES"
static void test_view(void)
{
    static const char *const decoded[] = { "view: mandelbrot.jpg JPEG 1024x768",
        "view: bubbles.png PNG 640x640", "view: aurora.webp WEBP 1200x800",
        "view: tiles.gif GIF 480x480" };
    screen s;
    /* no permission yet, so OPEN asks for it (revoking it stops the app, so before the start) */
    sh("shell pm revoke org.capk.view " PHOTOS);
    sh("shell pm clear-permission-flags org.capk.view " PHOTOS " user-set user-fixed");
    if (start("view", &s)) return;
    CHECK(log_has(decoded[0]), "the JPEG does not decode");
    box pic = { 0, s.top + dp(&s, 64), s.w, s.h - s.top - s.bottom - dp(&s, 128) };
    shot prev = take();
    for (int i = 1; i < 4; i++) {
        NEED(press("NEXT"), "no NEXT button");
        CHECK(wait_log(decoded[i], 3000), "no \"%s\"", decoded[i]);
        msleep(400);
        shot cur = take();
        CHECK(changed(&prev, &cur, pic) > 0, "image %d does not show", i + 1);
        free(prev.px);
        prev = cur;
    }
    /* the GIF's background, RGB(238, 232, 213), fills much of the middle */
    int cream = 0, n = 0;
    for (int y = pic.y + pic.h / 3; y < pic.y + pic.h * 2 / 3; y += 7)
        for (int x = s.w / 4; x < s.w * 3 / 4; x += 7, n++) cream += at(&prev, x, y) == 0xeee8d5;
    CHECK(cream * 5 > n, "the GIF's colors: %d of %d points cream", cream, n);
    /* and it plays: tiles flip with nothing touched, and it loops */
    msleep(500);
    shot later = take();
    CHECK(changed(&prev, &later, pic) > 0, "the GIF does not play");
    free(later.px);
    CHECK(wait_log("image: animation of 32 frames", 6000), "the GIF does not loop");
    /* a swipe at fit goes on to the next, the first again */
    sh("logcat -c");
    sh("shell input swipe %d %d %d %d 300", s.w * 4 / 5, s.h / 2, s.w / 5, s.h / 2);
    CHECK(wait_log(decoded[0], 3000), "a swipe does not go on to the next image");
    msleep(400);
    shot fit = take();
    NEED(press("1:1") && button_now("FIT"), "1:1 does not zoom in");
    shot zoomed = take();
    CHECK(changed(&fit, &zoomed, pic) > pic.w * pic.h / 4, "1:1 does not zoom in the picture");
    sh("shell input swipe %d %d %d %d 300", s.w * 3 / 4, s.h / 2, s.w / 4, s.h / 2 - dp(&s, 40));
    msleep(500);
    shot moved = take();
    CHECK(changed(&zoomed, &moved, pic) > 0, "a drag does not move the zoomed picture");
    restart(&s);
    CHECK(log_has(decoded[0]) && button(&s, "FIT", &(box){0}), "the image and zoom are not kept");
    shot back = take();
    CHECK(changed(&moved, &back, pic) == 0, "the view is not where it was: %ld pixels differ",
          changed(&moved, &back, pic));
    NEED(press("FIT") && button_now("1:1"), "FIT does not zoom out");
    free(prev.px); free(fit.px); free(zoomed.px); free(moved.px); free(back.px);

    /* a folder of the user's: two images and a file that is not one */
    sh("shell rm -rf " VIEW_DIR);
    sh("shell mkdir -p " VIEW_DIR "/inner");
    CHECK(!put(VIEW_DIR "/a-pink.png", picture, sizeof picture) &&
          !put(VIEW_DIR "/b-anim.webp", animation, sizeof animation) &&
          !put(VIEW_DIR "/notes.txt", "not an image\n", 13), "cannot write the test folder");
    /* OPEN: the browser, and Android asks for the permission */
    sh("logcat -c");
    NEED(press("OPEN"), "no OPEN button");
    NEED(wait_log("view: browsing /storage/emulated/0, ", 3000) && log_has("not allowed"),
          "OPEN does not browse, not allowed yet");
    int asked = 0;
    for (int t = 0; t < 3000 && !asked; t += 300) {
        char *acts = out(NULL, "shell dumpsys activity activities");
        asked = strstr(acts, "GrantPermissionsActivity") != NULL;
        free(acts);
        if (!asked) msleep(300);
    }
    CHECK(asked, "OPEN does not ask for the permission");
    sh("shell input keyevent BACK");                                    /* not now */
    msleep(800);
    CHECK(button_now("ALLOW"), "no ALLOW button without the permission");
    /* allowed, and after a restart the browser is still open, and sees the images */
    sh("shell pm grant org.capk.view " PHOTOS);
    restart(&s);
    CHECK(log_has("view: browsing /storage/emulated/0, ") && !log_has("not allowed"),
          "the browser is not kept, or the permission not seen");
    NEED(press("Pictures/") && press("capk-test/"), "no Pictures/capk-test/ to tap");
    NEED(wait_log("view: browsing " VIEW_DIR ", 1 folders and 2 images", 3000),
          "the folder does not list its images (and only them)");
    /* each with a small preview at the left of its row */
    CHECK(wait_log("view: preview of a-pink.png 48x48", 3000) &&
          wait_log("view: preview of b-anim.webp 48x48", 3000), "the images have no previews");
    msleep(400);
    box row = {0};
    NEED(!list(&s) && button(&s, "a-pink.png", &row), "no row for a-pink.png");
    shot listed = take();
    CHECK(at(&listed, row.x + dp(&s, 16 + 24), row.y + row.h / 2) == 0xc81e96,
          "the preview does not show, in its color");
    free(listed.px);
    sh("logcat -c");
    NEED(press("a-pink.png") && wait_log("view: a-pink.png PNG 48x48", 3000),
          "an image tapped does not open");
    msleep(400);
    shot pink = take();
    uint32_t mid = at(&pink, s.w / 2, pic.y + pic.h / 2);
    CHECK(mid == 0xc81e96, "the image from storage shows, in its color: %06x", (unsigned)mid);
    free(pink.px);
    NEED(press("NEXT") && wait_log("view: b-anim.webp WEBP 48x48", 3000) && log_has("animated"),
          "NEXT does not go on through the folder");
    /* OPEN is on the image's folder; UP and BACK go up, and BACK at the top closes */
    sh("logcat -c");
    NEED(press("OPEN") && wait_log("view: browsing " VIEW_DIR ",", 3000),
          "OPEN is not on the image's folder");
    NEED(press("UP") && wait_log("view: browsing /storage/emulated/0/Pictures,", 3000),
          "UP does not go up");
    sh("shell input keyevent BACK");
    CHECK(wait_log("view: browsing /storage/emulated/0,", 3000), "BACK does not go up");
    sh("shell input keyevent BACK");
    msleep(500);
    CHECK(button_now("OPEN"), "BACK at the top does not close the browser");
    sh("shell rm -rf " VIEW_DIR);
    finish();
}

static void test_pad(void)
{
    screen s;
    box kb = {0};
    if (start("pad", &s)) return;
    NEED(button(&s, "KEYBOARD", &kb), "no KEYBOARD button");
    NEED(press("CLEAR"), "no CLEAR button");
    box text = { 0, s.top + dp(&s, 64), s.w, kb.y - dp(&s, 16) - s.top - dp(&s, 64) };
    shot a = take();
    tap_box(kb);                                    /* the on-screen keyboard: type into it */
    msleep(1000);
    sh("shell input text capk%%stest");
    msleep(500);
    tap_box(kb);                                    /* and away again */
    msleep(600);
    shot b = take();
    CHECK(changed(&a, &b, text) > 0, "typed text shows");
    /* the first word: a long press selects it, and the menu cuts it and puts it back */
    sh("shell input swipe %d %d %d %d 700", text.x + dp(&s, 40), text.y + dp(&s, 24), text.x + dp(&s, 40), text.y + dp(&s, 24));
    NEED(button_now("SELECTION START") && button_now("SELECTION END") && press("MENU CUT"), "a long press selects nothing to cut");
    msleep(300);
    CHECK(!button_now("SELECTION END"), "the selection stays after a cut");
    shot cut = take();
    CHECK(changed(&b, &cut, text) > 0, "MENU CUT leaves the text as it was");
    free(cut.px);
    NEED(press("PASTE"), "no PASTE button");
    sh("shell input keyevent MOVE_END MOVE_END");      /* Android keeps the first: it ends touch mode */
    msleep(300);
    shot back = take();
    CHECK(changed(&b, &back, text) == 0, "cut and pasted, the text differs in %ld pixels", changed(&b, &back, text));
    free(back.px);
    NEED(press("COPY") && press("PASTE"), "no COPY or PASTE button");
    shot c = take();
    CHECK(changed(&b, &c, text) > 0, "pasted text shows");
    restart(&s);
    shot d = take();
    CHECK(changed(&c, &d, text) == 0, "the text is loaded again: %ld pixels differ",
          changed(&c, &d, text));
    NEED(press("CLEAR"), "no CLEAR button after the restart");
    shot e = take();
    CHECK(changed(&a, &e, text) == 0, "CLEAR empties the text: %ld pixels differ",
          changed(&a, &e, text));
    free(a.px); free(b.px); free(c.px); free(d.px); free(e.px);
    finish();
}

/* notes.txt holds text (or with want 0 does not), within the second or so a save takes */
static int noted(const char *text, int want)
{
    for (int t = 0; t < 4000; t += 400) {
        char *file = out(NULL, "shell run-as org.capk.notes cat files/notes.txt");
        int has = strstr(file, text) != NULL;
        free(file);
        if (has == want) return 1;
        msleep(400);
    }
    return 0;
}

/* Works on a list of its own, deleted at the end: the phone's owner may keep notes in the app,
   so its data is not cleared. */
static void test_notes(void)
{
    screen s;
    if (start("notes", &s)) return;
    NEED(press("+ TODO LIST"), "no + TODO LIST button");
    msleep(1000);
    sh("shell input text capk%%slist");              /* its title, then on to the first todo */
    sh("shell input keyevent ENTER");
    sh("shell input text capk%%sone");
    sh("shell input keyevent ENTER");
    sh("shell input text capk%%stwo");
    sh("shell input keyevent ENTER ENTER");          /* on an empty todo: the list ends */
    sh("shell input text after");
    CHECK(noted("\ncapk list\n[ ] capk one\n[ ] capk two\nafter\n", 1), "the list typed is not saved");
    sh("logcat -c");
    NEED(press("TICK 1") && wait_log("notes: 1 of 2 done", 3000), "a tap does not tick a todo");
    NEED(press("TODO"), "no TODO");
    CHECK(noted("\n[ ] after\n", 1), "TODO does not give the line a box");
    sh("shell input keyevent MOVE_HOME DEL");
    CHECK(noted("\nafter\n", 1), "backspace at a todo's start does not take its box away");
    /* a tap at the end of the first todo puts the cursor there */
    box b = {0};
    NEED(!list(&s) && button(&s, "TICK 1", &b), "no box on the first todo");
    tap(s.w - dp(&s, 40), b.y + b.h / 2);
    msleep(800);
    sh("shell input text ZZ");
    CHECK(noted("[x] capk oneZZ\n[ ] capk two\n", 1), "a tap does not place the cursor");
    tap(s.w - dp(&s, 40), b.y - dp(&s, 28));         /* and in the title, to change it */
    msleep(500);
    sh("shell input text 2");
    CHECK(noted("\ncapk list2\n[x] capk oneZZ\n", 1), "the title does not change");
    /* from the first todo's last word to the second's: the two become one */
    NEED(!list(&s) && button(&s, "TICK 1", &b), "no box on the first todo");
    box c = {0}, e = {0};
    NEED(button(&s, "TICK 2", &c), "no box on the second todo");
    int x = b.x + b.w + dp(&s, 48), y = b.y + b.h / 2;
    sh("shell input swipe %d %d %d %d 700", x, y, x, y);
    NEED(!list(&s) && button(&s, "SELECTION END", &e) && button(&s, "MENU COPY", &b), "a long press selects no word");
    tap_box(b);
    msleep(300);
    sh("shell input swipe %d %d %d %d 700", x, y, x, y);
    sh("shell input swipe %d %d %d %d 500", e.x + e.w / 2, e.y + e.h / 2, e.x + e.w / 2, e.y + e.h / 2 + c.y + c.h / 2 - y);
    NEED(press("MENU PASTE"), "no menu after a handle was moved");
    CHECK(noted("capk oneZZ", 1) && noted("\n[ ] capk two\n", 0), "a paste over two todos does not join them");
    sh("shell input keyevent ENTER");
    sh("shell input text capk%%stwo");
    restart(&s);
    NEED(button(&s, "LIST", &b) && button(&s, "TICK 2", &b), "the open note is not kept");
    /* found by what is in it, whichever its case, and opened from there */
    sh("logcat -c");
    NEED(press("LIST") && press("FIND"), "no LIST or FIND");
    msleep(1000);
    sh("shell input text CAPK%%sTWO");
    CHECK(wait_log("notes: found 1 of", 3000), "FIND does not find the note");
    NEED(press("capk list2") && !list(&s) && button(&s, "TICK 2", &b), "the note found does not open");
    NEED(press("DELETE"), "no DELETE");
    CHECK(noted("capk oneZZ", 0), "DELETE does not delete");
    NEED(press("CLOSE"), "the search is not there after the note");
    NEED(press("UNDO"), "no UNDO");
    CHECK(noted("capk oneZZ", 1), "UNDO does not bring it back");
    NEED(press("capk list2") && button_now("TICK 2"), "a tap in the list does not open the note");
    NEED(press("DELETE"), "no DELETE");
    CHECK(noted("capk oneZZ", 0), "DELETE after UNDO does not delete");
    /* without a title, the list says so */
    NEED(press("+ NOTE"), "no + NOTE button");
    msleep(1000);
    sh("shell input keyevent ENTER");
    sh("shell input text capk%%stext");
    CHECK(noted("\n\ncapk text\n", 1), "Enter in an empty title does not go on to the text");
    NEED(press("LIST") && press("Untitled note") && press("DELETE"), "no LIST or Untitled note or DELETE");
    CHECK(noted("capk text", 0), "no untitled note to open and delete");
    /* a note with nothing written in it is not kept */
    char *before = out(NULL, "shell run-as org.capk.notes cat files/notes.txt");
    NEED(press("+ NOTE") && press("LIST"), "no + NOTE or LIST button");
    msleep(500);
    char *after = out(NULL, "shell run-as org.capk.notes cat files/notes.txt");
    CHECK(!strcmp(before, after), "an empty note is kept");
    free(before); free(after);
    finish();
}

/* The share sheet, from app to app: a page's address to notes, the note to scan, the code that scan makes of
   it to view as a picture, that to scan, which reads it, and what it says to notes again. */
static void test_sheet(void)
{
#define SHARED "https://example.com/capk-sheet"
#define SEND_NOTE "shell am start -W -a android.intent.action.SEND -t text/plain --es android.intent.extra.SUBJECT capk-page " \
                  "--es android.intent.extra.TEXT " SHARED " -n org.capk.notes/android.app.NativeActivity"
    static const char whole[] = "\ncapk-page\n" SHARED "\n";
    screen s;
    sh("install -r %s/apps/scan/build/scan.apk", top);
    sh("install -r %s/apps/view/build/view.apk", top);
    if (start("notes", &s)) return;
    sh("logcat -c");
    sh(SEND_NOTE);
    NEED(noted(whole, 1), "text shared with notes is not a note");
    NEED(share_to(&s, "C Scan") && wait_log("scan: another app shared 40 bytes of text", 5000), "the note does not get to scan");
    msleep(500);
    NEED(share_to(&s, "C View") && wait_log("view: another app's picture, code.png", 5000)
         && wait_log("view: code.png PNG ", 3000), "the code's picture does not get to view");
    msleep(500);
    NEED(share_to(&s, "C Scan") && wait_log("scan: read QR CODE, 40 bytes", 5000), "scan does not read the picture from view");
    msleep(500);
    NEED(share_to(&s, "C Notes") && wait_log("notes: another app shared 40 bytes", 5000), "what the code says does not get to notes");
    msleep(500);
    for (int i = 0; i < 2; i++) NEED((!i || press("capk-page")) && press("DELETE"), "note %d of 2 cannot be deleted", i + 1);
    CHECK(noted(SHARED, 0), "there are more notes than were shared");
    /* opened again from the recent apps, it has the same intent, but nothing new is shared */
    sh("shell am force-stop org.capk.notes");
    sh("logcat -c");
    sh(SEND_NOTE " -f 0x10100000");
    CHECK(wait_log("onResume", 5000) && !log_has("another app shared"), "opened from the recent apps, the text comes again");
    finish();
    sh("shell am force-stop org.capk.scan");
    sh("shell am force-stop org.capk.view");
}

/* notes' home screen widget. Without one, only as far as the launcher's dialog: the home screen is the
   owner's to change. With one on the page of it that shows, a todo is ticked there. */
static void test_widget(void)
{
    screen s;
    box b = {0};
    if (start("notes", &s)) return;
    NEED(press("+ TODO LIST"), "no + TODO LIST button");
    msleep(1000);
    sh("shell input text capk%%swidget");
    sh("shell input keyevent ENTER");
    sh("shell input text capk%%sone");
    sh("shell input keyevent ENTER");
    sh("shell input text capk%%stwo");
    msleep(500);
    NEED(press("LIST"), "no LIST button");
    if (button_now("+ WIDGET")) {
        sh("shell input keyevent HOME");
        CHECK(wait_log("onPause", 3000) && !log_has("widget "), "a widget is drawn that is not there");
        launch();
        NEED(press("+ WIDGET"), "no + WIDGET button");
        msleep(2500);
        CHECK(on_screen("Add to home", &b), "the launcher does not ask about a widget");
        sh("shell input keyevent BACK");
        printf("(none on the home screen: only the dialog) ");
    } else {
        sh("shell input keyevent HOME");
        CHECK(wait_log(" dpi", 5000) && !log_has(": failed"), "the widget is not drawn when the app is left");
        msleep(1500);
        sh("shell am kill %s", pkg);
        sh("logcat -c");
        if (on_screen("Tick capk one", &b)) {
            tap_box(b);
            CHECK(wait_log("notes: 1 of 2 done", 5000), "a tap on the widget does not tick a todo");
            CHECK(log_has("started by a broadcast") && !log_has("onCreate"), "the tap opens the app");
            msleep(1000);
            CHECK(on_screen("Untick capk one", &b), "the widget does not show the tick");
        } else {
            printf("(the widget is on another page: not tapped) ");
        }
    }
    launch();
    msleep(1000);
    NEED(press("capk widget") && press("DELETE"), "cannot delete the list");
    finish();
}

/* how many different colors r has: anti-aliased text has many */
static int colors(const shot *s, box r)
{
    static uint32_t seen[4096];
    int n = 0;
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w && n < 4096; x++) {
            uint32_t c = at(s, x, y);
            int i = 0;
            while (i < n && seen[i] != c) i++;
            if (i == n) seen[n++] = c;
        }
    return n;
}

/* tap the first button whose label starts so (a row cut short in the log) */
static int press_row(const char *start_of)
{
    screen s;
    if (list(&s)) return 0;
    for (int i = 0; i < s.n; i++)
        if (!strncmp(s.label[i], start_of, strlen(start_of))) { tap_box(s.b[i]); msleep(800); return 1; }
    return 0;
}
#define BOOKS "/storage/emulated/0/Download/capk-test"
/* a book opened as "Open with" does. With access to all files it is the file itself */
static int open_test_book(const char *name, const char *type)
{
    char want[200];
    sh("logcat -c");
    sh("shell am start -W -a android.intent.action.VIEW -d file://" BOOKS "/%s -t %s "
       "-n org.capk.read/android.app.NativeActivity", name, type);
    snprintf(want, sizeof want, "read: opening " BOOKS "/%s", name);
    int ok = wait_log(want, 5000);
    msleep(1000);
    return ok;
}
static void tap_middle(const screen *s) { tap(s->w / 2, s->h / 2); msleep(800); }

/* Its books go in a folder of their own in Download, which is removed at the end, and are opened by
   name: the phone's owner may have books too, which are not touched. Nor are the settings, but
   for the text's size, one step and back. */
static void test_read(void)
{
    screen s;
    box b = {0};
    char *sdk = out(NULL, "shell getprop ro.build.version.sdk");
    int finds = atoi(sdk) >= 35;                /* text can be searched in a PDF */
    free(sdk);
    if (start("read", &s)) return;
    char *mode = out(NULL, "shell appops get org.capk.read MANAGE_EXTERNAL_STORAGE");
    int had = strstr(mode, "allow") != NULL;
    free(mode);
    if (!had) {
        NEED(button(&s, "ALLOW FILES", &b), "nothing asks for access to files");
        sh("shell appops set org.capk.read MANAGE_EXTERNAL_STORAGE allow");
        sh("shell am force-stop org.capk.read");
    }
    sh("shell mkdir -p " BOOKS);
    bytes e = make_epub(1), p = make_pdf(40);
    CHECK(!put(BOOKS "/capk-test.epub", e.d, e.n) && !put(BOOKS "/capk-test.pdf", p.d, p.n), "the books do not copy");
    free(e.d);
    free(p.d);

    /* the EPUB */
    NEED(open_test_book("capk-test.epub", "application/epub+zip") && wait_log("has 3 chapters, 4 contents", 2000),
          "the EPUB does not open");
    NEED(!list(&s), "no screen");
    tap_middle(&s);                                 /* an earlier run may have left it elsewhere */
    NEED(press("CONTENTS") && press_row("One"), "the contents do not open");
    shot a = take();
    CHECK(colors(&a, (box){ 0, s.top, s.w, s.h / 4 }) > 20, "its text is not drawn");
    free(a.px);
    tap_middle(&s);
    CHECK(button_now("CONTENTS") && button_now("SEARCH"), "a tap in the middle shows no bars");
    sh("logcat -c");
    NEED(press("CONTENTS") && press_row("Two") && wait_log("read: at chapter 2, 0,", 3000), "the contents do not open a chapter");
    sh("logcat -c");
    tap(s.w * 9 / 10, s.h - s.bottom - dp(&s, 60));
    CHECK(wait_log("read: at chapter 2, ", 3000) && !log_has("chapter 2, 0,"), "a tap does not turn the page");
    sh("logcat -c");
    sh("shell input swipe %d %d %d %d 150", s.w / 5, s.h / 2, s.w * 4 / 5, s.h / 2);
    CHECK(wait_log("read: at chapter 2, 0,", 3000), "a swipe does not turn it back");
    tap_middle(&s);
    if (button_now("MARKED")) press("MARKED");      /* by a run that failed */
    sh("logcat -c");
    NEED(press("MARK") && wait_log(" marks", 2000) && button_now("MARKED"), "MARK does not mark");
    NEED(press("SEARCH"), "no SEARCH");
    msleep(1000);
    sh("shell input text xylophone");
    msleep(500);
    sh("logcat -c");
    sh("shell input keyevent ENTER");
    CHECK(wait_log("read: found 2", 5000), "the word is not found twice");
    msleep(1000);
    sh("logcat -c");
    NEED(press_row("noticed. Here hides") && wait_log("read: at chapter 2, ", 3000), "a result does not open");
    tap_middle(&s);
    sh("logcat -c");
    CHECK(press("SETTINGS") && press("+") && wait_log("laid out", 3000), "the text's size does not change");
    CHECK(wait_log("read: at chapter 2, ", 1000) || !log_has("read: at"), "the place is lost with it");
    NEED(press("-"), "no -");
    /* from the launcher, as restart does: after a link, the icon would show the library again */
    NEED(press("LIBRARY"), "no LIBRARY");
    msleep(1500);                                   /* until it is saved */
    sh("shell am force-stop org.capk.read");
    launch();
    msleep(1000);
    NEED(press_row("The capk Reader"), "the library does not list it first");
    restart(&s);
    tap_middle(&s);
    CHECK(wait_log("read: opening " BOOKS "/capk-test.epub", 3000) && button_now("CONTENTS") && !log_has("at chapter 1"),
          "a restart loses the book or its place");
    NEED(press("CONTENTS") && press("BOOKMARKS"), "no BOOKMARKS");
    sh("logcat -c");
    NEED(press_row("Two") && wait_log("read: at chapter 2, 0,", 3000), "the bookmark is gone");
    tap_middle(&s);
    NEED(press("MARKED") && press("LIBRARY") && button_now("FOLDERS"), "LIBRARY does not show the books");

    /* the PDF, while the app runs */
    NEED(open_test_book("capk-test.pdf", "application/pdf") && wait_log("pdf: 40 pages", 3000) &&
          wait_log(" drawn ", 3000), "the PDF does not open");
    msleep(500);
    tap_middle(&s);
    NEED(press("SETTINGS") && press("SCROLL"), "no SCROLL");
    tap_middle(&s);
    tap_middle(&s);
    NEED(!list(&s) && button(&s, "BOOKMARKS", &b), "no bars");
    sh("logcat -c");                                /* the slider, to its start */
    sh("shell input swipe %d %d %d %d 500", s.w / 2, b.y - dp(&s, 32), s.left + dp(&s, 8), b.y - dp(&s, 32));
    CHECK(wait_log("read: the slider went to 1", 3000), "the slider does not go to page 1");
    tap_middle(&s);
    a = take();
    uint32_t band = at(&a, s.w / 2, s.top + dp(&s, 4));
    int lo = (int)(band & 255), hi = (int)(band >> 16 & 255);       /* its blue may come first or last */
    CHECK(abs(lo - hi) > 60 && colors(&a, (box){ 0, s.h / 4, s.w, s.h / 3 }) > 5, "its first page is not drawn (%06x)",
          band & 0xffffff);
    free(a.px);
    sh("logcat -c");
    sh("shell input swipe %d %d %d %d 800", s.w / 2, s.h * 3 / 4, s.w / 2, s.h / 5);
    sh("shell input swipe %d %d %d %d 800", s.w / 2, s.h * 3 / 4, s.w / 2, s.h / 5);
    CHECK(wait_log("read: at page 2,", 3000), "it does not scroll");
    msleep(1500);
    char want[64];
    snprintf(want, sizeof want, " of %dx", (s.w - s.left - s.right) * 5 / 2);
    sh("logcat -c");
    sh("shell 'input tap %d %d; input tap %d %d'", s.w / 2, s.h / 2, s.w / 2, s.h / 2);
    CHECK(wait_log(want, 4000), "a double tap does not zoom");
    sh("shell 'input tap %d %d; input tap %d %d'", s.w / 2, s.h / 2, s.w / 2, s.h / 2);
    msleep(1000);
    tap_middle(&s);
    CHECK(button_now("BOOKMARKS") && button_now("SEARCH") == finds, "SEARCH is %s on this Android", finds ? "missing" : "there");
    NEED(!list(&s) && button(&s, "BOOKMARKS", &b), "no BOOKMARKS");
    sh("logcat -c");                                /* the slider, to its end */
    sh("shell input swipe %d %d %d %d 500", s.left + dp(&s, 60), b.y - dp(&s, 32), s.w - s.right - dp(&s, 100), b.y - dp(&s, 32));
    CHECK(wait_log("read: the slider went to 40", 3000) && wait_log("pdf: page 40 drawn", 3000), "the slider does not go to the last page");
    if (finds) {
        NEED(press("SEARCH"), "no SEARCH");
        msleep(1000);
        sh("shell input text needle");
        sh("shell input keyevent ENTER");
        msleep(2000);
        sh("logcat -c");
        NEED(button_now("Page 2") && press("Page 5") && wait_log("read: at page ", 3000), "the word is not found on pages 2 and 5");
        tap_middle(&s);
    }
    NEED(press("SETTINGS") && press("SINGLE"), "no SINGLE");
    tap_middle(&s);
    sh("logcat -c");
    tap(s.w / 10, s.h / 2);
    CHECK(wait_log("read: at page ", 3000), "a tap does not turn a single page");
    sh("shell 'input tap %d %d; input tap %d %d'", s.w / 2, s.h / 2, s.w / 2, s.h / 2);
    msleep(1500);
    sh("logcat -c");
    tap(s.w / 10, s.h / 2);
    CHECK(wait_log("read: at page ", 3000) && wait_log(want, 3000), "nor a zoomed one, or it loses the zoom");
    sh("shell 'input tap %d %d; input tap %d %d'", s.w / 2, s.h / 2, s.w / 2, s.h / 2);
    msleep(1000);
    tap_middle(&s);
    NEED(press("SETTINGS") && press("SCROLL") && press("LIBRARY"), "no SCROLL or LIBRARY");
    sh("shell rm -r " BOOKS);
    finish();
    if (!had) sh("shell appops set org.capk.read MANAGE_EXTERNAL_STORAGE default");
}

/* where the spectrum's highest bar is, 0 to 1 from 40 Hz to 16 kHz; -1 if there are no bars */
static double top_bar(const screen *s)
{
    box play, list_button;
    screen now;
    shot a = take();
    if (list(&now) || !button(&now, "PAUSE", &play) || !button(&now, "LIST", &list_button)) { free(a.px); return -1; }
    uint32_t accent = at(&a, play.x + play.w / 6, play.y + play.h / 2);
    int left = s->left + dp(s, 16), right = s->w - s->right - dp(s, 16), best = -1, most = 0, n = 0;
    for (int x = left; x < right; x++) {
        int h = 0;
        for (int y = list_button.y + list_button.h + dp(s, 16); y < play.y - dp(s, 60); y++) h += at(&a, x, y) == accent;
        if (h > most) { most = h; best = x; n = 0; }
        if (h == most) n++;                         /* its whole width */
    }
    free(a.px);
    return most < dp(s, 24) ? -1 : (best + n / 2.0 - left) / (right - left);
}

/* Android 17 takes no notice of the first, and older ones may not have the second */
static void set_volume(int to)
{
    sh("shell cmd media_session volume --stream 3 --set %d", to);
    sh("shell cmd audio set-volume 3 %d", to);
}
/* For the players. The phone's sound off: the volume it had, for unmute, or -1 */
static int mute(void)
{
    char *vol = out(NULL, "shell cmd media_session volume --stream 3 --get"), *is = strstr(vol, "volume is ");
    int volume = is ? atoi(is + 10) : -1;
    free(vol);
    set_volume(0);
    return volume;
}
static void unmute(int volume)
{
    if (volume >= 0) set_volume(volume);
}
/* may app read the phone's files of that kind ("AUDIO")? */
static int may_read(const char *app, const char *kind)
{
    char *had = out(NULL, "shell dumpsys package org.capk.%s | grep -E 'READ_MEDIA_%s|READ_EXTERNAL_STORAGE'", app, kind);
    int may = strstr(had, "granted=true") != NULL;
    free(had);
    return may;
}
static void let_read(const char *kind, int on)          /* the app under test */
{
    sh("shell pm %s %s android.permission.READ_MEDIA_%s", on ? "grant" : "revoke", pkg, kind);
    sh("shell pm %s %s android.permission.READ_EXTERNAL_STORAGE", on ? "grant" : "revoke", pkg);
}
static void scroll_to(const screen *s, const char *row)
{
    for (int i = 0; i < 12 && !button_now(row); i++) sh("shell input swipe %d %d %d %d 300", s->w / 2, s->h * 3 / 4, s->w / 2, s->h / 3);
}

/* Tones of 1 kHz, a few seconds each and the last one a minute, in a folder of their own that is removed at the end. The
   phone's sound is off meanwhile, and its owner's music is neither played nor changed. */
#define SONGS "/storage/emulated/0/Music/capk-test"

/* what the app's media session says: 3 playing, 2 held, 0: there is none */
static int state_of(const char *app)
{
    char name[64];
    snprintf(name, sizeof name, "org.capk.%s/capk", app);
    char *d = out(NULL, "shell dumpsys media_session");
    char *p = strstr(d, name), *at = p ? strstr(p, "state=PlaybackState {state=") : NULL;
    int st = 0;
    if (at) {                                   /* "state=3", or "state=PLAYING(3)" */
        at += strlen("state=PlaybackState {state=");
        at += strcspn(at, "0123456789");
        st = atoi(at);
    }
    free(d);
    return st;
}
static int media_state(void) { return state_of("music"); }
static int open_again(void)
{
    sh("logcat -c");
    launch();
    msleep(1000);
    return media_state() == 3;
}

static void test_music(void)
{
    static const struct { const char *end, *codec; } kinds[] = {        /* Android's FLAC files come decoded: "raw" */
        { "flac", "raw, 16000 Hz, 1 channels, 3000 ms" }, { "m4a", "mp4a-latm, 44100 Hz, 1 channels, 4" },
        { "mp3", "mpeg, 44100 Hz, 1 channels, 4" }, { "ogg", "vorbis, 44100 Hz, 1 channels, 4" }, { "opus", "opus, 48000 Hz, 1 channels, 6" },
    };
    screen s;
    box b = {0};
    char want[200];
    int volume = mute(), allowed = may_read("music", "AUDIO");
    sh("shell mkdir -p " SONGS);
    for (int i = 0; i < 5; i++) sh("push %s/tests/sounds/t.%s " SONGS "/", top, kinds[i].end);
    if (start("music", &s)) return;
    if (!allowed) {
        NEED(button(&s, "ALLOW", &b), "nothing asks for the permission to read the music");
        let_read("AUDIO", 1);
        sh("shell am force-stop org.capk.music");
        launch();
    }
    NEED(wait_log("music: found ", 20000), "it does not look for music");
    msleep(500);
    if (button_now("LIST")) press("LIST");
    /* by artist they are next to each other, in this order */
    NEED(press("ARTIST") && wait_log("music: by artist", 2000), "no ARTIST");

    /* one after another, by itself, each with its sound at 1 kHz */
    sh("logcat -c");
    scroll_to(&s, "capk-test flac");
    NEED(press_row("capk-test flac") && button_now("PAUSE"), "the FLAC song is not listed, or a tap does not play it");
    for (int i = 0; i < 5; i++) {
        snprintf(want, sizeof want, "music: %s", kinds[i].codec);
        CHECK(wait_log(want, 8000), "no %s", want);
        msleep(600);
        double x = top_bar(&s), hz = x < 0 ? 0 : 40 * pow(16000 / 40, x);
        CHECK(hz > 850 && hz < 1170, "%s: the spectrum's highest bar is at %.0f Hz, not 1000", kinds[i].end, hz);
        if (i == 4) break;
        snprintf(want, sizeof want, "music: song capk-test %s follows", kinds[i + 1].end);
        CHECK(wait_log(want, 8000), "no %s", want);
    }

    /* held, moved in, and on */
    sh("logcat -c");
    NEED(press("PAUSE") && wait_log("music: held at ", 2000) && button_now("PLAY"), "PAUSE does not hold it");
    NEED(press("PREV") && press("PREV"), "no PREV");
    sh("logcat -c");
    sh("shell input keyevent MEDIA_PLAY_PAUSE");
    NEED(wait_log("music: playing", 2000), "a headset's key does not play it");
    NEED(!list(&s) && button(&s, "PAUSE", &b), "no PAUSE");
    sh("shell input swipe %d %d %d %d 300", s.left + dp(&s, 30), b.y - dp(&s, 44), s.left + (s.w - s.left - s.right) * 3 / 4, b.y - dp(&s, 44));
    CHECK(wait_log("music: to ", 2000), "the seek bar does nothing");
    CHECK(!log_has("music: to 0 ms"), "the seek bar goes to the start");
    NEED(press("REPEAT") && wait_log("music: repeat ", 2000), "no REPEAT");
    for (int i = 0; i < 3 && !log_has("music: repeat one"); i++) press("REPEAT");
    CHECK(log_has("music: repeat one"), "REPEAT does not go to one song");
    NEED(press("LIST") && press_row("capk-test flac") && button_now("PAUSE"), "the short song does not play");
    for (int i = 1; i <= 3; i++) {                      /* it is 3 s long */
        sh("logcat -c");
        CHECK(wait_log(" follows", 9000), "the one song does not come round for the %d. time", i);
    }
    CHECK(media_state() == 3, "it does not play on with REPEAT at one song");
    sh("logcat -c");
    for (int i = 0; i < 3 && !log_has("music: repeat off"); i++) press("REPEAT");
    NEED(press("SHUFFLE") && wait_log("music: shuffle ", 2000) && press("SHUFFLE"), "no SHUFFLE");
    CHECK(log_has("shuffle on") && log_has("shuffle off"), "SHUFFLE does not go on and off");

    /* left, it plays on, and the buttons of the system's player work; closed and opened again too */
    sh("logcat -c");
    NEED(press("LIST") && press_row("capk-test opus") && button_now("PAUSE"), "the long song does not play");
    sh("shell input keyevent HOME");
    msleep(1500);
    CHECK(media_state() == 3 && !log_has("music: held"), "it does not play on when left");
    sh("shell cmd media_session dispatch pause");
    CHECK(wait_log("music: held at ", 2000) && media_state() == 2, "the system's PAUSE does not hold it");
    sh("logcat -c");
    sh("shell cmd media_session dispatch play");
    CHECK(wait_log("music: playing at ", 2000) && media_state() == 3, "the system's PLAY does not play it");
    sh("shell cmd media_session dispatch previous");
    CHECK(wait_log("music: to 0 ms", 2000) || log_has("music: song "), "the system's PREVIOUS does nothing");
    NEED(open_again() && button_now("PAUSE"), "opened again, it does not play");
    press("LIST");
    sh("shell input keyevent BACK");
    msleep(1500);
    CHECK(media_state() == 3, "it does not play on when closed");
    NEED(open_again() && !log_has("music: held"), "opened again after Back, it does not play");

    /* stopped, the service is gone, so that Android may kill it; started again, it is where it was */
    sh("shell cmd media_session dispatch stop");
    CHECK(wait_log("media: over", 2000) && !media_state(), "the system's STOP does not end it");
    char *left = out(NULL, "shell dumpsys activity services org.capk.music");
    CHECK(!strstr(left, "capk.Play"), "the service stays after STOP");
    free(left);
    if (!button_now("LIST")) {                          /* the small player under the list */
        NEED(!list(&s), "no screen");
        sh("shell input tap %d %d", s.w / 4, s.h - s.bottom - dp(&s, 30));
        msleep(500);
    }
    NEED(!restart(&s) && button(&s, "PLAY", &b) && button(&s, "LIST", &b), "a restart loses the player");
    sh("logcat -c");
    NEED(press("PLAY") && wait_log("music: song capk-test ", 3000) && wait_log(" Hz, 1 channels", 3000), "a restart loses the song");

    /* as another app opens one */
    sh("logcat -c");
    sh("shell am start -W -a android.intent.action.VIEW -d file://" SONGS "/t.mp3 -t audio/mpeg "
       "-n org.capk.music/android.app.NativeActivity");
    CHECK(wait_log("music: given t.mp3", 5000) && wait_log("music: mpeg", 3000), "a song opened from another app does not play");

    /* found by its title, it plays, and nothing after it */
    sh("logcat -c");
    NEED(press("LIST") && press("FIND"), "no LIST or FIND");
    msleep(1000);
    sh("shell input text CAPK-TEST%%sFLAC");
    CHECK(wait_log("music: found 1 of ", 3000), "FIND does not find the song");
    NEED(press("capk-test flac") && wait_log("music: song capk-test flac", 3000), "the song found does not play");
    CHECK(wait_log("music: the end", 9000), "it does not end with the only song found");
    NEED(press("LIST") && press("CLOSE") && button_now("FIND"), "CLOSE does not end the search");

    /* a playlist of two, in an order of its own, which is still there after a restart; then deleted */
    sh("logcat -c");
    NEED(press("LISTS") && press("NEW") && wait_log("music: a new playlist", 2000), "no LISTS or NEW");
    msleep(1000);
    sh("shell input text capk-list");
    sh("shell input keyevent ENTER");
    msleep(1000);
    NEED(!list(&s) && button(&s, "ADD ALL", &b), "no songs to choose from after the name");
    sh("shell input tap %d %d", s.w / 3, b.y - dp(&s, 28));         /* the line above, to type in */
    msleep(1000);
    sh("shell input text capk-test");
    sh("shell input keyevent ENTER");
    msleep(800);
    NEED(press_row("capk-test mp3") && press_row("capk-test flac") && wait_log("which has 2 now", 2000), "songs are not put in");
    NEED(press("DONE") && press("EDIT") && !list(&s) && button(&s, "REMOVE 1", &b), "no EDIT");
    sh("shell input swipe %d %d %d %d 600", s.w - s.right - dp(&s, 28), b.y + b.h / 2, s.w - s.right - dp(&s, 28), b.y + b.h * 7 / 4);
    CHECK(wait_log("music: a song moved", 2000), "a handle moves nothing");
    sh("shell cmd media_session dispatch stop");         /* else Android does not kill it */
    msleep(500);
    NEED(!restart(&s) && press("DONE"), "a restart leaves the playlist");
    sh("logcat -c");
    NEED(press("PLAY ALL") && wait_log("music: song capk-test flac", 3000), "it does not play from the song moved to its start");
    CHECK(wait_log("music: song capk-test mp3 follows", 9000), "the other one does not follow");
    CHECK(wait_log("music: the end", 9000), "it goes on after its last song");
    NEED(press("LIST") && press("EDIT") && press("DELETE PLAYLIST") && press("TAP AGAIN TO DELETE"), "no DELETE");
    CHECK(!button_now("capk-list") && button_now("NEW"), "it is not deleted");
    press("TITLE");
    finish();
    sh("shell rm -r " SONGS);
    unmute(volume);
    if (!allowed) let_read("AUDIO", 0);
}

/* noise: a mix and a timer, which the system's player shows; it plays on when left, closed and with the
   screen off, stops when the timer ends, and a restart keeps the mix */
static void test_noise(void)
{
    screen s;
    box b = {0};
    int volume = mute();
    sh("shell pm clear org.capk.noise");          /* the mix and the timer of a first start */
    if (start("noise", &s)) return;
    NEED(press("PLAY") && wait_log("noise: playing, for 1 hour, 3600 s left", 3000) && button_now("PAUSE"), "PLAY does not");
    CHECK(wait_log("normal latency", 1000), "its sound does not let the processor sleep");
    CHECK(state_of("noise") == 3, "the system has no player for it");
    NEED(press("RAIN") && wait_log("noise: the mix: Brown 70, Rain 50", 2000), "RAIN does not turn it on");
    NEED(button(&s, "WAVES", &b), "no WAVES");
    sh("logcat -c");
    sh("shell input swipe %d %d %d %d 300", s.w / 2, b.y, s.w - s.right - dp(&s, 12), b.y);
    CHECK(wait_log("noise: the mix: Brown 70, Rain 50, Waves 100", 2000), "the slider of WAVES does not turn it up");
    char *d = out(NULL, "shell dumpsys media_session");
    CHECK(strstr(d, "Brown, Rain, Waves"), "the system's player does not say what plays");
    free(d);

    sh("shell input keyevent HOME");
    msleep(1500);
    CHECK(state_of("noise") == 3, "it does not play on when left");
    sh("shell cmd media_session dispatch pause");
    CHECK(wait_log("noise: held", 2000) && state_of("noise") == 2, "the system's PAUSE does not hold it");
    sh("logcat -c");
    sh("shell cmd media_session dispatch play");
    CHECK(wait_log("noise: playing, for 1 hour, 3", 2000) && state_of("noise") == 3, "the system's PLAY does not play it");
    sh("shell cmd media_session dispatch next");
    CHECK(wait_log("noise: the timer, for 2 hours, 7200 s left", 2000), "the system's NEXT does not set a longer timer");
    launch();
    msleep(1000);
    NEED(button_now("PAUSE"), "opened again, it does not play");
    sh("shell input keyevent BACK");
    msleep(1500);
    CHECK(state_of("noise") == 3, "it does not play on when closed");
    launch();
    msleep(1000);
    NEED(button_now("PAUSE"), "opened again after Back, it does not play");
    sh("logcat -c");
    NEED(press("PAUSE") && wait_log("noise: held", 2000), "PAUSE does not hold it");
    sh("shell cmd media_session dispatch stop");
    CHECK(wait_log("media: over", 2000) && !state_of("noise"), "the system's STOP does not end it");
    NEED(!restart(&s) && button(&s, "PLAY", &b), "no PLAY after a restart");
    sh("logcat -c");
    NEED(press("WIND") && wait_log("noise: the mix: Brown 70, Rain 50, Waves 100, Wind 50", 2000), "a restart loses the mix");
    NEED(press("15M") && wait_log("noise: the timer, for 15 minutes, 900 s left", 2000), "15M does not set the timer");
    finish();
    unmute(volume);
}

/* maze: a finger held dx, dy dp from where it came down leans the board that way */
static void lean(const screen *s, int dx, int dy, double secs)
{
    int x = s->w / 2, y = s->h * 2 / 3, tx = x + dp(s, dx), ty = y + dp(s, dy);
    sh("shell 'input motionevent DOWN %d %d; input motionevent MOVE %d %d; sleep %.1f; input motionevent UP %d %d'", x, y, tx, ty, secs, tx, ty);
}

static void test_maze(void)
{
    screen s;
    int volume = mute();
    sh("shell pm clear org.capk.maze");           /* level 1, no best times */
    if (start("maze", &s)) return;
    CHECK(log_has("maze: new GL context") && !log_has("maze: this GPU cannot"), "its scene is not drawn");
    CHECK(log_has("maze: level 1, 4x6, 0 holes"), "it does not begin at level 1");
    box board = { 0, s.h / 4, s.w, s.h / 2 };
    shot a = take();
    CHECK(colors(&a, board) > 500, "no board on the screen");
    tap(s.w / 2, s.h / 2);
    NEED(wait_log("maze: playing level 1", 2000), "a tap does not start it");
    msleep(1200);
    /* each time on to the wall */
    static const int way[7][2] = { { 0, 1 }, { 1, 0 }, { 0, -1 }, { -1, 0 }, { 0, -1 }, { 1, 0 }, { 0, -1 } };
    for (int i = 0; i < 7; i++) {
        lean(&s, 50 * way[i][0], 50 * way[i][1], 2.2);
        if (i) continue;
        shot b = take();
        CHECK(changed(&a, &b, board) > 1000, "the marble does not roll");
        free(b.px);
        tap(s.w / 2, s.h / 2);
        CHECK(wait_log("maze: paused at 0.", 2000), "a tap does not pause it, or the marble has not rolled down");
        tap(s.w / 2, s.h / 2);
        msleep(300);
    }
    NEED(wait_log("maze: solved level 1 in ", 3000), "level 1 is not solved");
    CHECK(log_has(" fps, "), "no frame rate");
    tap(s.w / 2, s.h / 2);
    NEED(wait_log("maze: playing level 2", 2000), "a tap does not go on to level 2");
    msleep(1500);
    NEED(!restart(&s), "no screen after a restart");
    CHECK(log_has("maze: level 2 again, at 0."), "the game is not kept");
    sh("logcat -c");
    NEED(press("PREV") && wait_log("maze: level 1, ", 2000), "PREV does not go back");
    NEED(press("NEXT") && wait_log("maze: level 2, ", 2000), "NEXT does not go on: the levels solved are not kept");
    NEED(press("SOUND") && wait_log("maze: quiet", 2000) && press("QUIET") && wait_log("maze: with sound", 2000), "SOUND does not turn it off and on");
    /* by day the sun lights it, at night the marble */
    NEED(press("AUTO"), "no theme button");
    msleep(500);
    shot day = take();
    NEED(press("LIGHT"), "no LIGHT");
    msleep(500);
    shot night = take();
    long sum[2] = { 0, 0 };
    for (int y = board.y; y < board.y + board.h; y += 8)
        for (int x = 0; x < s.w; x += 8) { sum[0] += brightness(at(&day, x, y)); sum[1] += brightness(at(&night, x, y)); }
    CHECK(sum[0] > 2 * sum[1], "day is not brighter than night: %ld, %ld", sum[0], sum[1]);
    press("DARK");
    free(a.px); free(day.px); free(night.px);
    finish();
    unmute(volume);
}

/* Videos of ten seconds (tests/videos/make.sh), in a folder of their own that is removed at the
   end. The middle's gray says which second it is, and the corners which way up it is. */
#define VIDEOS "/storage/emulated/0/Movies/capk-test"

/* what a w x h video on the whole screen shows: the second, or -1; and its corners, clockwise from
   the top left, as letters. */
static int second_shown(int w, int h, char corners[5])
{
    shot a = take();
    int W = a.w, H = a.h, gray;
    if ((long)a.w * h > (long)a.h * w) W = (int)((long)a.h * w / h); else H = (int)((long)a.w * h / w);
    int x = (a.w - W) / 2, y = (a.h - H) / 2, dx = W / 10, dy = H / 10;
    const int to[4][2] = { { x + dx, y + dy }, { x + W - dx, y + dy }, { x + W - dx, y + H - dy }, { x + dx, y + H - dy } };
    for (int i = 0; i < 4; i++) {
        uint32_t c = at(&a, to[i][0], to[i][1]);
        int r = (int)(c >> 16 & 255), g = (int)(c >> 8 & 255), b = (int)(c & 255), most = r > g ? r : g;
        if (b > most) most = b;                 /* the buttons' bars darken them: the strongest counts */
        corners[i] = most < 60 ? '-' : r > most / 2 && g > most / 2 && b > most / 2 ? 'W' : r == most ? 'R' : g == most ? 'G' : 'B';
    }
    corners[4] = 0;
    uint32_t c = at(&a, x + W * 27 / 100, y + H * 27 / 100);
    gray = (int)(c & 255);
    free(a.px);
    int r = (int)(c >> 16 & 255), sec = (gray - 20 + 12) / 24;
    return abs(r - gray) > 8 || gray < 12 || abs(gray - 20 - 24 * sec) > 8 ? -1 : sec;
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* after a "video: ... at N ms" in the log: N, or -1 */
static int logged_ms(const char *key)
{
    char buf[40];
    return wait_log(key, 3000) && log_value(key, " ms", buf, sizeof buf) ? atoi(buf) : -1;
}

static void open_movie(const char *name, const char *type)
{
    sh("logcat -c");
    sh("shell am start -W -a android.intent.action.VIEW -d file://" VIDEOS "/%s -t %s -n org.capk.video/android.app.NativeActivity", name, type);
}

/* the buttons, if they are not there: a tap near the top, beside all of them */
static void buttons_up(const screen *s)
{
    if (!button_now("FILL")) { tap(s->w / 2, s->h / 4); msleep(300); }
}

static void test_video(void)
{
    static const char *const names[] = { "capk-test-avc.mp4", "capk-test-vp9.webm", "capk-test-turned.mp4" };
    screen s;
    box b = {0};
    char is[5];
    int volume = mute(), allowed = may_read("video", "VIDEO");
    sh("shell mkdir -p " VIDEOS);
    for (int i = 0; i < 3; i++) sh("push %s/tests/videos/%s " VIDEOS "/", top, names[i]);
    if (start("video", &s)) return;
    if (!allowed) {
        NEED(button(&s, "ALLOW", &b), "nothing asks for the permission to read the videos");
        let_read("VIDEO", 1);
        sh("shell am force-stop org.capk.video");
        launch();
    }
    NEED(wait_log("video: found ", 20000), "it does not look for videos");
    msleep(1000);
    NEED(press("NAME") && wait_log("video: by name", 2000) && press("NEWEST") && wait_log("video: by date", 2000), "no NEWEST and NAME");

    /* from the list: played to its end, in its time */
    scroll_to(&s, "capk-test-avc");
    sh("logcat -c");
    NEED(press_row("capk-test-avc") && wait_log("video: avc, 320x180, turned 0, 30 fps, 10000 ms, with sound", 5000),
         "the video is not listed, or a tap does not open it");
    NEED(wait_log("video: in step at 0 ms", 5000), "the sound does not start");
    int64_t t0 = now_ms();
    msleep(1000);
    int sec = second_shown(16, 9, is);
    CHECK(sec >= 1 && sec <= 4 && !strcmp(is, "RGWB"), "after a second it shows second %d, its corners are %s", sec, is);
    CHECK(!button_now("PAUSE"), "the buttons are there at once");
    CHECK(wait_log("video: the end", 13000), "it does not end");
    int took = (int)(now_ms() - t0);
    CHECK(took > 9000 && took < 12000, "ten seconds take %d ms", took);
    CHECK(second_shown(16, 9, is) == 9 && button_now("PLAY"), "at its end the last picture or PLAY is missing");

    /* held, the picture is the one for that time */
    sh("logcat -c");
    NEED(press("PLAY") && wait_log("video: in step at 0 ms", 5000), "it does not play again");
    msleep(1500);
    buttons_up(&s);
    NEED(press("PAUSE"), "no PAUSE");
    int ms = logged_ms("video: held at ");
    sec = second_shown(16, 9, is);
    CHECK(ms > 1000 && sec == ms / 1000, "held at %d ms, it shows second %d", ms, sec);
    /* moved in, held: the bar, then a jump, which ends at the end */
    sh("logcat -c");
    NEED(!list(&s) && button(&s, "FILL", &b), "no FILL");
    int bar = b.y - dp(&s, 12), wide = s.w - s.left - s.right;
    sh("shell input swipe %d %d %d %d 600", s.left + wide / 4, bar, s.left + wide * 3 / 4, bar);
    ms = logged_ms("video: to ");
    msleep(800);
    sec = second_shown(16, 9, is);
    CHECK(ms > 6500 && ms < 8500 && sec == ms / 1000, "the seek bar goes to %d ms, and second %d", ms, sec);
    sh("logcat -c");
    NEED(press("-10"), "no -10");
    ms = logged_ms("video: to ");
    msleep(800);
    CHECK(ms == 0 && second_shown(16, 9, is) == 0, "-10 goes to %d ms", ms);
    NEED(press("+10"), "no +10");
    msleep(800);
    CHECK(second_shown(16, 9, is) == 9, "+10 does not go to the end");

    /* lying down, and as big as the screen; then back as it was */
    sh("logcat -c");
    NEED(press("TURN") && wait_log(", landscape, ", 5000), "TURN does not turn the screen");
    msleep(1200);
    CHECK(!list(&s) && s.w > s.h && second_shown(16, 9, is) == 9, "turned, the picture is not there");
    NEED(press("FILL") && wait_log("video: fill 1", 2000) && press("FILL") && wait_log("video: fill 0", 2000), "FILL does not go on and off");
    NEED(press("TURN") && wait_log(", portrait, ", 5000), "TURN does not turn it back");
    msleep(800);

    /* left in the middle, killed, and opened again: held at the same place */
    sh("logcat -c");
    sh("shell input keyevent DPAD_LEFT");
    sh("shell input keyevent SPACE");
    NEED(wait_log("video: in step at 0 ms", 5000), "a keyboard's keys do not play it");
    msleep(5500);
    sh("shell input keyevent HOME");
    ms = logged_ms("video: held at ");
    CHECK(ms > 4500, "it does not hold when it is left: %d", ms);
    launch();
    msleep(800);
    CHECK(button_now("PLAY") && second_shown(16, 9, is) == ms / 1000, "opened again, it is not where it was");
    NEED(!restart(&s) && button(&s, "PLAY", &b), "a restart loses the video");
    msleep(800);
    CHECK(second_shown(16, 9, is) == ms / 1000, "after a restart it is not where it was");
    NEED(press("LIST") && !button_now("PLAY") && button_now("NEWEST"), "no way back to the list");

    /* as another app opens them: other codecs, and one that is turned */
    open_movie(names[1], "video/webm");
    CHECK(wait_log("video: given capk-test-vp9.webm", 5000) && wait_log("video: x-vnd.on2.vp9, 320x180", 3000) &&
          wait_log("video: in step at 0 ms", 5000), "the VP9 video does not play");
    msleep(1000);
    sec = second_shown(16, 9, is);
    CHECK(sec >= 1 && sec <= 4 && !strcmp(is, "RGWB"), "VP9: second %d, corners %s", sec, is);
    open_movie(names[2], "video/mp4");
    CHECK(wait_log("video: hevc, 180x320, turned 90, 30 fps, 10000 ms", 5000), "the turned video does not open");
    msleep(2500);
    sec = second_shown(9, 16, is);
    CHECK(sec >= 1 && sec <= 5 && !strcmp(is, "BRGW"), "turned: second %d, corners %s", sec, is);
    CHECK(wait_log("video: the end", 12000), "a video without sound does not end");

    /* not a video */
    sh("push %s/tests/sounds/t.m4a " VIDEOS "/not.mp4", top);
    open_movie("not.mp4", "video/mp4");
    CHECK(wait_log("video: not does not play", 5000) && button_now("NEWEST"), "a file without pictures is not refused");
    finish();
    sh("shell rm -r " VIDEOS);
    unmute(volume);
    if (!allowed) let_read("VIDEO", 0);
}

/* the log's first "compass: KEY NUMBER" within ms, or -1 */
static double sensed(const char *key, int ms)
{
    char text[64], value[32];
    snprintf(text, sizeof text, "compass: %s", key);
    return wait_log(text, ms) && log_value(text, " ,\n", value, sizeof value) ? atof(value) : -1;
}

/* the phone's GPS is replaced by one that says what it is told here */
static void fake_gps(int on)
{
    if (!on) sh("shell cmd location providers remove-test-provider gps");       /* while that is allowed */
    sh("shell appops set com.android.shell android:mock_location %s", on ? "allow" : "default");
    if (!on) return;
    sh("shell cmd location providers add-test-provider gps --supportsAltitude --supportsSpeed --supportsBearing");
    sh("shell cmd location providers set-test-provider-enabled gps true");
}
/* to the i-th place, each 22.24 m north of the one before. Android drops places that come faster than
   the app asked for them, one a second. */
static void walk_to(int i)
{
    sh("shell cmd location providers set-test-provider-location gps --location %.6f,-0.001500 --accuracy 4", 51.4779 + i * 0.0002);
    msleep(1200);
}
static int place_kept(int i)            /* the log's, the i-th from 1 on */
{
    char want[48];
    snprintf(want, sizeof want, "track: %d places, %.0f m", i, (i - 1) * 22.239);
    return wait_log(want, 2000);
}

/* track: it waits for the permission, shows a place, and records on when it is left, after Back closed
   it, and opened again; its file is whole after that, and also when it is killed as it records. */
static void test_track(void)
{
#define TRACKS "/storage/emulated/0/Documents/capk"
    screen s;
    char name[64], *d;
    sh("shell pm revoke org.capk.track android.permission.ACCESS_FINE_LOCATION");
    d = out(NULL, "shell cmd location is-location-enabled");
    int off = !strncmp(d, "false", 5);
    free(d);
    if (off) { printf("track   skipped: Location is off in the phone's settings\n"); return; }
    fake_gps(1);
    if (start("track", &s)) { fake_gps(0); return; }
    sh("shell pm grant org.capk.track android.permission.POST_NOTIFICATIONS");
    NEED(button_now("ALLOW") && !button_now("RECORD"), "nothing asks for the permission to know the place");
    sh("shell pm grant org.capk.track android.permission.ACCESS_COARSE_LOCATION");
    sh("shell pm grant org.capk.track android.permission.ACCESS_FINE_LOCATION");
    sh("shell input keyevent HOME");
    msleep(500);
    launch();
    NEED(wait_log("location: on", 5000) && button_now("RECORD"), "with the permission it does not listen");
    CHECK(!button_now("MAPS"), "MAPS before there is a place");
    msleep(500);
    walk_to(0);
    NEED(wait_log("track: a place, 4 m exact", 3000) && button_now("MAPS"), "it does not hear of a place");
    NEED(press("RECORD") && wait_log("track: recording", 3000), "RECORD does not");
    msleep(1000);
    walk_to(0);
    walk_to(1);
    CHECK(place_kept(2), "it does not record");

    sh("shell input keyevent HOME");
    msleep(1000);
    walk_to(2);
    CHECK(place_kept(3), "it does not record in the background");
    d = out(NULL, "shell dumpsys activity services org.capk.track");
    CHECK(strstr(d, "isForeground=true") && strstr(d, "types=0x00000008"), "no foreground service for the location");
    free(d);
    d = out(NULL, "shell dumpsys notification --noredact");
    CHECK(strstr(d, "Recording a track"), "no notification says that it records");
    free(d);
    launch();
    msleep(1000);
    CHECK(button_now("STOP"), "opened again, it does not show that it records");
    sh("shell input keyevent BACK");
    CHECK(wait_log("onDestroy", 3000), "BACK does not close it");
    walk_to(3);
    walk_to(4);
    CHECK(place_kept(5), "it does not record after BACK");
    sh("logcat -c");
    launch();
    msleep(1500);
    walk_to(4);                                     /* the same one again is none */
    NEED(press("STOP") && wait_log("track: stopped, 5 places, 89 m", 3000), "STOP does not");
    CHECK(wait_log("track: opened, 5 places, 89 m", 3000) && button_now("DELETE"), "it does not show the track");
    d = out(NULL, "shell dumpsys activity services org.capk.track");
    CHECK(!strstr(d, "capk.Follow"), "its service goes on");
    free(d);
    d = out(NULL, "shell 'ls " TRACKS " | tail -n 1'");
    snprintf(name, sizeof name, "%.*s", (int)strcspn(d, "\r\n"), d);
    free(d);
    d = out(NULL, "shell \"cat '" TRACKS "/%s'\"", name);
    CHECK(count(d, "<trkpt ") == 5 && count(d, "lat=\"51.4787000\" lon=\"-0.0015000\"") == 1 && strstr(d, "</gpx>"),
          "%s is not the track", name);
    free(d);

    NEED(!restart(&s) && wait_log("track: opened, 5 places, 89 m", 5000), "a restart loses the track");
    CHECK(sheet_opens(), "SHARE does not open the share sheet");
    NEED(press("DELETE") && press("REALLY DELETE?") && wait_log("track: deleted", 3000) && button_now("BACK"), "DELETE does not");
    CHECK(sh("shell \"ls '" TRACKS "/%s'\"", name), "%s is still there", name);

    /* killed while it records */
    NEED(press("BACK") && press("RECORD") && wait_log("track: recording", 3000), "RECORD does not, the second time");
    msleep(1000);
    walk_to(5);
    walk_to(6);
    CHECK(place_kept(2), "it does not record the second time");
    sh("shell am force-stop org.capk.track");
    sh("logcat -c");
    launch();
    msleep(1500);
    CHECK(button_now("RECORD"), "killed, it says that it records");
    NEED(press("TRACKS") && wait_log("track: ", 3000), "no TRACKS");
    msleep(500);
    tap(s.w / 2, s.top + dp(&s, 8 + 44 + 8 + 32));              /* the first row: the newest */
    NEED(wait_log("track: opened, 2 places, 22 m", 3000), "the track from before it was killed is not there");
    NEED(press("DELETE") && press("REALLY DELETE?") && wait_log("track: deleted", 3000), "DELETE does not, the second time");
    NEED(press("BACK"), "no BACK");
    check_theme(&s, dp(&s, 3), s.h / 2);
    fake_gps(0);
    finish();
}

/* recorder: a memo that goes on while the app is left, and is held for a while; what it says of it is in
   the file. Then one that is cut short by the end of the app, which the next start saves. Both are
   deleted: the owner's own stay. What the room sounds like does not matter. */
static void test_recorder(void)
{
#define MEMOS "/storage/emulated/0/Recordings/capk"
    screen s;
    char v[64], w[64];
    if (start("recorder", &s)) return;
    sh("shell pm grant org.capk.recorder android.permission.RECORD_AUDIO");
    sh("shell pm grant org.capk.recorder android.permission.POST_NOTIFICATIONS");
    char *before = out(NULL, "shell 'ls " MEMOS "'");
    NEED(press("RECORD") && wait_log("recorder: recording", 3000), "RECORD does not");
    msleep(1500);
    sh("shell input keyevent HOME");
    msleep(2000);
    char *d = out(NULL, "shell dumpsys activity services org.capk.recorder");
    CHECK(strstr(d, "capk.Record") && strstr(d, "isForeground=true"), "no service keeps it going");
    free(d);
    launch();
    msleep(500);
    NEED(press("HOLD") && wait_log("recorder: on hold, ", 3000) && log_value("recorder: on hold, ", " ", v, sizeof v), "HOLD does not");
    CHECK(atoi(v) > 3500, "left, it did not go on: %s ms", v);
    msleep(1500);
    NEED(press("GO ON") && wait_log("recorder: goes on, ", 3000) && log_value("recorder: goes on, ", " ", w, sizeof w), "GO ON does not");
    CHECK(atoi(w) - atoi(v) < 300, "on hold, it went on from %s to %s ms", v, w);
    NEED(press("DONE") && wait_log("recorder: opened, ", 5000) && log_value("recorder: recorded ", " ", v, sizeof v)
         && log_value("recorder: opened, ", " ", w, sizeof w), "DONE does not");
    CHECK(abs(atoi(v) - atoi(w)) < 120, "%s ms were recorded, and the file has %s", v, w);
    CHECK(wait_log("recorder: looked through it, ", 5000) && log_value("recorder: looked through it, ", " ", v, sizeof v)
          && atoi(v) >= 236, "the waveform is not all there");
    d = out(NULL, "shell dumpsys activity services org.capk.recorder");
    CHECK(!strstr(d, "capk.Record"), "its service goes on");
    free(d);
    NEED(press("PLAY") && wait_log("recorder: plays at 0 ms", 3000), "PLAY does not");
    CHECK(wait_log("recorder: played to the end", atoi(w) + 3000), "it does not play to the end");
    NEED(press("RENAME"), "no RENAME");
    msleep(800);
    sh("shell input text capk-memo");
    NEED(press("SAVE") && wait_log("recorder: renamed to capk-memo.m4a", 3000), "RENAME does not");
    CHECK(sheet_opens(), "SHARE does not open the share sheet");
    restart(&s);
    NEED(button(&s, "MEMOS", &(box){0}), "the open memo is not kept");
    NEED(press("DELETE") && press("REALLY?") && wait_log("recorder: deleted", 3000), "DELETE does not");

    /* cut short: BACK closes the app and it goes on, then the process ends */
    sh("logcat -c");
    NEED(press("RECORD") && wait_log("recorder: recording", 3000), "RECORD does not, the second time");
    msleep(1000);
    sh("shell input keyevent BACK");
    msleep(2000);
    CHECK(log_has("onDestroy") || log_has("onStop"), "BACK does not leave");
    sh("shell am force-stop org.capk.recorder");
    launch();
    NEED(wait_log("recorder: saved late: ", 5000), "what was cut short is not saved");
    msleep(1500);
    list(&s);
    tap(s.w / 2, s.top + dp(&s, 8 + 44 + 8 + 32));              /* the first row: the newest */
    NEED(wait_log("recorder: opened, ", 3000) && log_value("recorder: opened, ", " ", v, sizeof v), "it is not in the list");
    CHECK(atoi(v) > 2300, "only %s ms of it are there", v);
    NEED(press("DELETE") && press("REALLY?") && wait_log("recorder: deleted", 3000), "DELETE does not, the second time");
    d = out(NULL, "shell 'ls " MEMOS "; run-as org.capk.recorder ls files | grep aac'");
    CHECK(!strcmp(d, before), "other files than before: %.200s", d);
    free(d);
    free(before);
    check_theme(&s, dp(&s, 3), s.h / 2);
    finish();
}

/* a phone has the sensors, Waydroid none: what they say here is not known, only what it can be. How it
   is worked out from a known attitude is the host test's (compass_test.c). */
static void test_compass(void)
{
    screen s;
    if (start("compass", &s)) return;
    int none = log_has("compass: tab COMPASS, no sensor");
    if (none) {
        printf("(no sensors) ");
        CHECK(!button_now("MARK") && !button_now("AIR"), "buttons with no sensor for them");
        NEED(press("LEVEL"), "no LEVEL tab");
        CHECK(wait_log("compass: tab LEVEL, no sensor", 3000) && !button_now("SET ZERO"), "LEVEL without a sensor");
    } else {
        double b = sensed("heading ", 3000), f = sensed("field ", 3000);
        CHECK(b >= 0 && b <= 360, "heading %.0f", b);
        CHECK(f > 1 && f < 2000, "a field of %.0f uT", f);
        printf("(heading %.0f, %.0f uT", b, f);
        msleep(300);
        NEED(press("MARK") && wait_log("compass: COMPASS marked", 3000), "no MARK button");
        NEED(press("CLEAR MARK") && wait_log("compass: COMPASS mark cleared", 3000), "no CLEAR MARK button");
        sh("logcat -c");
        NEED(press("LEVEL"), "no LEVEL tab");
        double l = sensed("level ", 3000);
        CHECK(l >= 0 && l <= 90, "%.1f off level", l);
        printf(", %.1f off level", l);
        msleep(1000);
        NEED(press("SET ZERO") && wait_log("compass: LEVEL marked", 3000), "no SET ZERO button");
        if (button_now("AIR")) {
            sh("logcat -c");
            NEED(press("AIR"), "no AIR tab");
            double p = sensed("pressure ", 3000);
            CHECK(p > 300 && p < 1100, "a pressure of %.0f hPa", p);
            printf(", %.1f hPa", p);
        }
        printf(") ");
    }
    int air = button_now("AIR");
    restart(&s);
    const char *want = air ? "AIR" : none ? "LEVEL, no sensor" : "LEVEL";
    char tab[40] = "nothing";
    log_value("compass: tab ", "\r\n", tab, sizeof tab);
    CHECK(!strcmp(tab, want), "started again, it shows %s, not %s", tab, want);
    check_theme(&s, dp(&s, 3), s.h / 2);
    finish();
}

static void test_fonts(void)
{
    screen s;
    box plus = {0};
    sh("shell pm clear org.capk.fonts");          /* SANS at 18dp, no typed text */
    if (start("fonts", &s)) return;
    CHECK(wait_log("font: sans-serif is /", 3000) && wait_log("font: serif is /", 1000) &&
          wait_log("font: monospace is /", 1000), "a family has no TrueType font");
    CHECK(wait_log("fonts: sans-serif at 18dp", 2000), "no text drawn at 18dp");
    NEED(button(&s, "+", &plus), "no + button");
    box text = { 0, plus.y + plus.h + dp(&s, 40), s.w, dp(&s, 160) };
    shot a = take();
    CHECK(colors(&a, text) > 20, "the text has %d colors: not anti-aliased", colors(&a, text));
    box all = { 0, text.y, s.w, dp(&s, 260) };          /* the last line of the sample is emoji: yellow faces */
    int yellow = 0;
    for (int y = all.y; y < all.y + all.h; y++)
        for (int x = 0; x < all.w; x++) {
            uint32_t v = at(&a, x, y);
            yellow += (v >> 16) > 230 && (v >> 8 & 255) > 150 && (v & 255) < 110;
        }
    CHECK(wait_log("font: and /system/fonts/NotoSansCJK", 1000), "Chinese is not drawn in another font");
    CHECK(wait_log("font: emoji are /", 1000) && yellow > 200, "%d pixels of the emoji are yellow", yellow);
    static const char *const fam[3][2] = { { "SERIF", "serif" }, { "MONO", "monospace" },
                                           { "SANS", "sans-serif" } };
    for (int i = 0; i < 3; i++) {
        char want[64];
        snprintf(want, sizeof want, "fonts: %s at 18dp", fam[i][1]);
        sh("logcat -c");
        NEED(press(fam[i][0]) && (i == 2 || wait_log(want, 3000)), "%s: not drawn", fam[i][0]);
        shot b = take();
        long d = changed(&a, &b, text);
        CHECK(i == 2 ? d == 0 : d > 0, "%s: %ld pixels changed", fam[i][0], d);
        free(b.px);
    }
    sh("logcat -c");
    NEED(press("+") && wait_log("fonts: sans-serif at 20dp", 3000), "+ does not grow the text");
    shot b = take();
    CHECK(changed(&a, &b, text) > 0, "the text at 20dp is the same");
    NEED(press("-"), "no - button");
    shot c = take();
    CHECK(changed(&a, &c, text) == 0, "back at 18dp, %ld pixels differ", changed(&a, &c, text));
    NEED(press("TYPE"), "no TYPE button");                /* the keyboard: type into it */
    msleep(1000);
    sh("shell input text capk%%stest");
    msleep(500);
    NEED(press("DONE"), "no DONE button while typing");
    msleep(600);
    shot d = take();
    CHECK(changed(&a, &d, text) > 0, "typed text shows");
    CHECK(button_now("CLEAR"), "no CLEAR button with text typed");
    NEED(press("MONO") && press("+"), "no MONO or + button");
    restart(&s);
    CHECK(wait_log("fonts: monospace at 20dp", 3000), "MONO at 20dp is not kept");
    NEED(press("CLEAR"), "the typed text is not kept");
    CHECK(!button_now("CLEAR"), "CLEAR stays");
    free(a.px); free(b.px); free(c.px); free(d.px);
    finish();
}

/* fetch gets its pages from this server, on the host's 127.0.0.1, which adb reverse
   makes the device's 127.0.0.1 too */
static int requests;
static char request[1024];
static const char page[] = "capk device test\nline two\nline three\n";

/* pixels in r more red than blue: the bursts, not the blue fountain */
static int warm(const shot *s, box r)
{
    int n = 0;
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w; x++) {
            uint32_t c = at(s, x, y);
            n += (int)(c >> 16 & 255) > (int)(c & 255) + 60;
        }
    return n;
}

/* gltests: a GLES 3 context, particles that move under bars that stay; MORE and LESS; a burst
   where the scene is tapped; the theme; home and back keeps the context; a restart keeps the
   count. Then the shapes: lit, turning, stopped, dragged, and kept. */
static void test_gltests(void)
{
    screen s;
    box more = {0}, less = {0}, tab = {0};
    sh("shell pm clear org.capk.gltests");          /* 20000 particles */
    if (start("gltests", &s)) return;
    NEED(wait_log("gl: OpenGL ES 3.", 2000), "no GLES 3 context");
    CHECK(wait_log("gltests: PARTICLES, 20000 particles,", 4000), "no frame rate at 20000");
    NEED(button(&s, "MORE", &more) && button(&s, "LESS", &less) && button(&s, "PARTICLES", &tab),
         "no MORE, LESS or PARTICLES button");
    box scene = { 0, tab.y + tab.h, s.w, more.y - dp(&s, 8) - tab.y - tab.h };
    box jet = { s.w / 2 - dp(&s, 40), scene.y + scene.h - dp(&s, 160), dp(&s, 80), dp(&s, 120) };
    shot a = take();
    msleep(200);
    shot b = take();
    CHECK(changed(&a, &b, scene) > 1000, "the particles do not move: %ld pixels changed",
          changed(&a, &b, scene));
    CHECK(colors(&a, jet) > 20, "the fountain has %d colors", colors(&a, jet));
    CHECK(changed(&a, &b, less) == 0 && changed(&a, &b, tab) == 0,
          "the buttons do not stay over the moving scene");
    CHECK(at(&a, tab.x + tab.w / 2, tab.y + 2) != at(&a, s.w / 2, scene.y + dp(&s, 12)),
          "no tab over the scene");

    sh("logcat -c");
    NEED(press("MORE") && wait_log("gltests: 50000 particles", 2000), "MORE does not add");
    CHECK(wait_log("gltests: PARTICLES, 50000 particles,", 4000), "no frame rate at 50000");
    NEED(press("LESS") && press("LESS") && wait_log("gltests: 10000 particles", 2000),
          "LESS twice does not go to 10000");
    char fps[32] = "";
    CHECK(wait_log("gltests: PARTICLES, 10000 particles,", 4000)
          && log_value("10000 particles, ", " ", fps, sizeof fps) && atof(fps) >= 20,
          "10000 particles at %s fps", fps);

    int bx = s.w / 3, by = scene.y + scene.h / 2;   /* a burst, warm, where tapped */
    box near = around(bx, by, dp(&s, 60));
    shot c = take();
    sh("logcat -c");
    tap(bx, by);
    char want[64];
    snprintf(want, sizeof want, "gltests: burst at %d %d", bx, by);
    CHECK(wait_log(want, 2000), "no %s", want);
    shot d = take();
    CHECK(warm(&d, near) > warm(&c, near) + 20, "no burst: %d warm pixels, %d before",
          warm(&d, near), warm(&c, near));
    msleep(1600);                                   /* it is over */

    check_theme(&s, dp(&s, 16), scene.y + dp(&s, 8));   /* above the fountain's top */

    sh("logcat -c");                                /* home and back: the same context */
    sh("shell input keyevent HOME");
    CHECK(wait_log("window destroyed", 3000), "home: the window stays");
    launch();
    CHECK(wait_log("gl: surface on the window", 3000) && !log_has("gltests: new GL context"),
          "back: no surface, or a new context");
    msleep(500);
    shot e = take();
    msleep(200);
    shot f = take();
    CHECK(changed(&e, &f, scene) > 1000, "back: the particles do not move");

    NEED(press("MORE") && press("MORE"), "no MORE button");    /* 10000 to 50000 */
    restart(&s);
    CHECK(wait_log("gltests: PARTICLES, 50000 particles,", 5000), "50000 is not kept");
    free(a.px); free(b.px); free(c.px); free(d.px); free(e.px); free(f.px);

    /* the shapes: lit and turning; SHAPE goes through them; STOP holds it still, and a drag
       turns it; the shape and how it is turned are kept across a restart */
    sh("logcat -c");
    NEED(press("SHAPES") && wait_log("gltests: SHAPES, TORUS, 9216 triangles, spinning,", 4000),
          "no turning torus");
    box mid = { 0, scene.y + scene.h / 2 - dp(&s, 20), s.w, dp(&s, 40) };   /* across it */
    shot g = take();
    msleep(200);
    shot h = take();
    CHECK(changed(&g, &h, scene) > 1000, "the torus does not turn");
    CHECK(colors(&g, mid) > 50, "the torus has %d colors: not lit", colors(&g, mid));
    NEED(press("SHAPE") && wait_log("gltests: CUBE, 12 triangles", 2000), "no cube");
    NEED(press("SHAPE") && wait_log("gltests: KNOT, 15360 triangles", 2000), "no knot");
    NEED(press("STOP") && wait_log("gltests: KNOT, 15360 triangles, still", 2000),
          "STOP does not stop it");
    msleep(300);
    shot i = take();
    msleep(300);
    shot j = take();
    CHECK(changed(&i, &j, scene) == 0, "stopped, %ld pixels changed", changed(&i, &j, scene));
    sh("shell input swipe %d %d %d %d 300", s.w / 4, mid.y, s.w * 3 / 4, mid.y + dp(&s, 40));
    msleep(400);
    shot k = take();
    CHECK(changed(&j, &k, scene) > 1000, "a drag does not turn it");
    restart(&s);
    CHECK(wait_log("gltests: SHAPES, KNOT, 15360 triangles, still,", 5000),
          "the knot, still, is not kept");
    shot l = take();
    CHECK(changed(&k, &l, scene) == 0, "the turn is not kept: %ld pixels changed",
          changed(&k, &l, scene));
    free(g.px); free(h.px); free(i.px); free(j.px); free(k.px); free(l.px);
    finish();
}

static void *server(void *arg)
{
    int ls = *(int *)arg;
    for (;;) {
        int fd = accept(ls, NULL, NULL);
        if (fd < 0) return NULL;
        char buf[1024];
        size_t n = 0;
        ssize_t k;
        while (n < sizeof buf - 1 && (k = recv(fd, buf + n, sizeof buf - 1 - n, 0)) > 0) {
            n += (size_t)k;
            buf[n] = 0;
            char *end = strstr(buf, "\r\n\r\n"), *length = strstr(buf, "\r\nContent-Length: ");
            if (end && length && n < (size_t)(end + 4 - buf) + (size_t)atoi(length + 18)) continue;
            if (end || (n >= 5 && buf[0] == 0x16)) break;   /* or TLS */
        }
        buf[n] = 0;
        memcpy(request, buf, n + 1);
        char resp[512];
        const char *type = "text/plain";
        const void *body = page;
        size_t size = sizeof page - 1;
        if (strstr(buf, ".png HTTP/")) { type = "image/png"; body = picture; size = sizeof picture; }
        if (strstr(buf, ".webp HTTP/")) { type = "image/webp"; body = animation; size = sizeof animation; }
        int len = snprintf(resp, sizeof resp, "HTTP/1.0 200 OK\r\nContent-Type: %s\r\n"
                           "Content-Length: %zu\r\n\r\n", type, size);
        if (strstr(buf, "/capk-to-https HTTP/")) {
            len = snprintf(resp, sizeof resp, "HTTP/1.0 301 Moved\r\n"
                           "Location: https://example.com/\r\nContent-Length: 0\r\n\r\n");
            size = 0;
        }
        send(fd, resp, (size_t)len, MSG_NOSIGNAL);
        send(fd, body, size, MSG_NOSIGNAL);
        close(fd);
        __atomic_add_fetch(&requests, 1, __ATOMIC_SEQ_CST);
    }
}

static int wait_requests(int n)
{
    for (int t = 0; t < 10000; t += 100) {
        if (__atomic_load_n(&requests, __ATOMIC_SEQ_CST) >= n) return 1;
        msleep(100);
    }
    return 0;
}

/* type url into fetch's address field (keys erase what is there) and fetch it */
static void fetch_url(const char *keys, const char *url)
{
    sh("logcat -c");
    sh("shell input keyevent %s", keys);
    sh("shell input text '%s'", url);
    sh("shell input keyevent ENTER");
}

/* https: an untrusted certificate (openssl s_server's own, made here) and TLS to a plain http
   server fail with errors; then, if the device reaches the internet, an http:// redirect to
   https://example.com/ is followed and fetched, and a certificate for another host is
   refused */
static void fetch_https(screen *s, const char *keys, int http_port)
{
    char dir[600], cmd[2048], url[128], want[256];
    snprintf(dir, sizeof dir, "%s/tests/build/tls", top);
    snprintf(cmd, sizeof cmd, "mkdir -p '%s' && openssl req -x509 -newkey ec -pkeyopt "
             "ec_paramgen_curve:prime256v1 -nodes -keyout '%s/key.pem' -out '%s/cert.pem' "
             "-days 2 -subj /CN=127.0.0.1 -addext subjectAltName=IP:127.0.0.1 >/dev/null 2>&1",
             dir, dir, dir);
    int made = system(cmd) == 0;
    CHECK(made, "openssl cannot make a certificate");
    /* a free port for s_server: the kernel's choice, let go of just before */
    int fd = socket(AF_INET, SOCK_STREAM, 0), port = 0;
    struct sockaddr_in sa = { 0 };
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof sa;
    if (fd >= 0 && !bind(fd, (struct sockaddr *)&sa, sizeof sa)
        && !getsockname(fd, (struct sockaddr *)&sa, &len))
        port = ntohs(sa.sin_port);
    if (fd >= 0) close(fd);
    long pid = 0;
    if (made && port) {
        snprintf(cmd, sizeof cmd, "cd '%s' && { openssl s_server -accept 127.0.0.1:%d -cert "
                 "cert.pem -key key.pem -www -quiet </dev/null >/dev/null 2>&1 & echo $!; }",
                 dir, port);
        FILE *f = popen(cmd, "r");
        if (f) { if (fscanf(f, "%ld", &pid) != 1) pid = 0; pclose(f); }
    }
    CHECK(pid > 0 && !sh("reverse tcp:%d tcp:%d", port, port), "no TLS server");
    if (pid > 0) {
        msleep(500);
        snprintf(url, sizeof url, "https://127.0.0.1:%d/", port);
        fetch_url(keys, url);
        snprintf(want, sizeof want, "http: %s: TLS: certificate of 127.0.0.1 not trusted", url);
        CHECK(wait_log(want, 8000), "a self-signed certificate is not refused");
        kill((pid_t)pid, SIGTERM);
        sh("reverse --remove tcp:%d", port);
    }
    snprintf(url, sizeof url, "https://127.0.0.1:%d/capk-test", http_port);
    fetch_url(keys, url);
    snprintf(want, sizeof want, "http: %s: TLS: failed with 127.0.0.1", url);
    CHECK(wait_log(want, 8000), "TLS to a plain http server does not fail as it should");

    /* the internet: an http:// page that moves to https://example.com/ */
    snprintf(url, sizeof url, "http://127.0.0.1:%d/capk-to-https", http_port);
    fetch_url(keys, url);
    const char *ok = "http: https://example.com/: 200, ";
    for (int t = 0; t < 15000 && !log_has(ok) && !log_has("http: https://example.com/: "); t += 200)
        msleep(200);
    char *log = out(NULL, "logcat -d -s capk:I");
    char *line = strstr(log, "http: https://example.com/: ");
    if (line && !strncmp(line, ok, strlen(ok))) {
        CHECK(strstr(line, " ms, TLSv1.") != NULL, "no TLS protocol: %.120s", line);
        shot a = take();
        CHECK(colors(&a, (box){ 0, s->h / 3, s->w, s->h / 3 }) > 1, "the https page does not show");
        free(a.px);
        fetch_url(keys, "https://wrong.host.badssl.com/");
        CHECK(wait_log("TLS: the certificate is not for wrong.host.badssl.com", 15000)
              || wait_log("http: https://wrong.host.badssl.com/: cannot", 100)
              || wait_log("http: https://wrong.host.badssl.com/: timed out", 100),
              "a certificate for another host is not refused");
    } else if (line && (!strncmp(line + 28, "cannot ", 7) || !strncmp(line + 28, "timed out", 9))) {
        printf("fetch   (https to the internet skipped: %.*s)\n", (int)strcspn(line, "\n"), line);
    } else {
        CHECK(0, "the redirect to https://example.com/ is not followed: %.150s", line ? line : "");
    }
    free(log);
}

static void test_fetch(void)
{
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa = { 0 };
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof sa;
    if (ls < 0 || bind(ls, (struct sockaddr *)&sa, sizeof sa) || listen(ls, 4)
        || getsockname(ls, (struct sockaddr *)&sa, &len)) {
        printf("FAIL fetch: no server socket: %s\n", strerror(errno));
        fails++;
        return;
    }
    int port = ntohs(sa.sin_port);
    pthread_t t;
    pthread_create(&t, NULL, server, &ls);
    pthread_detach(t);
    if (sh("reverse tcp:%d tcp:%d", port, port)) {
        printf("FAIL fetch: adb reverse failed\n");
        fails++;
        return;
    }

    screen s;
    box go = {0};
    if (start("fetch", &s)) goto done;
    NEED(button(&s, "GO", &go) && button(&s, "HEADERS", &(box){0}), "no GO and HEADERS buttons");
    int y0 = go.y + go.h + dp(&s, 80);              /* under the status lines */
    box body = { 0, y0, s.w, s.h - s.bottom - y0 };
    shot a = take();
    char keys[3 * 64 + 1] = "";
    for (int i = 0; i < 64; i++) strcat(keys, "67 ");    /* DEL: the address there is erased */
    sh("shell input keyevent %s", keys);
    sh("shell input text http://127.0.0.1:%d/capk-test", port);
    sh("shell input keyevent ENTER");
    CHECK(wait_requests(1), "no request reached the server");
    char want[128];
    snprintf(want, sizeof want, "GET /capk-test HTTP/1.0\r\nHost: 127.0.0.1:%d\r\n", port);
    CHECK(!strncmp(request, want, strlen(want)), "request [%.60s]", request);
    msleep(800);
    shot b = take();
    CHECK(changed(&a, &b, body) > 0, "the page shows");
    NEED(press("HEADERS"), "no HEADERS button");
    shot c = take();
    CHECK(changed(&b, &c, body) > 0, "the headers show");
    restart(&s);
    CHECK(wait_requests(2), "no new request after the restart");
    CHECK(list(&s) == 0 && button(&s, "BODY", &(box){0}), "the headers view is restored");
    /* an image: decoded and drawn in the middle of the page, its color exact */
    NEED(press("BODY"), "no BODY button");
    sh("logcat -c");
    sh("shell input keyevent %s", keys);
    sh("shell input text http://127.0.0.1:%d/capk-test.png", port);
    sh("shell input keyevent ENTER");
    CHECK(wait_log("fetch: image 48x48", 5000), "the PNG is not decoded");
    msleep(600);
    shot d = take();
    int page_top = go.y + go.h + dp(&s, 66), page_bottom = s.h - s.bottom - dp(&s, 8);
    uint32_t mid = at(&d, s.w / 2, (page_top + page_bottom) / 2);
    CHECK(mid == 0xc81e96, "the picture shows, in its color: %06x", (unsigned)mid);
    /* an animation: both of its frames show, in turn */
    sh("logcat -c");
    sh("shell input keyevent %s", keys);
    sh("shell input text http://127.0.0.1:%d/capk-test.webp", port);
    sh("shell input keyevent ENTER");
    CHECK(wait_log("fetch: image 48x48, animated", 5000), "the WebP is not decoded as an animation");
    int seen_a = 0, seen_b = 0;
    for (int i = 0; i < 8 && !(seen_a && seen_b); i++) {
        shot f = take();
        uint32_t m = at(&f, s.w / 2, (page_top + page_bottom) / 2);
        seen_a |= m == 0xc81e96;
        seen_b |= m == 0x1ea05a;
        free(f.px);
        msleep(150);
    }
    CHECK(seen_a && seen_b, "the animation does not play: first frame %s, second %s",
          seen_a ? "seen" : "not seen", seen_b ? "seen" : "not seen");
    CHECK(wait_log("image: animation of 2 frames", 3000), "the animation does not loop");
    free(a.px); free(b.px); free(c.px); free(d.px);
    fetch_https(&s, keys, port);
    /* sent: a form typed in the second field, which is not sent again by a restart */
    NEED(press("GET") && !list(&s) && button(&s, "POST", &(box){0}), "no POST");
    sh("shell input keyevent %s", keys);
    sh("shell input tap %d %d", s.w / 2, go.y - go.h / 2 - dp(&s, 8));
    msleep(500);
    sh("shell input keyevent 123 %s", keys);            /* from its end */
    sh("shell input text http://127.0.0.1:%d/capk-post", port);
    NEED(list(&s) == 0 && button(&s, "GO", &go), "no GO");
    sh("shell input tap %d %d", s.w / 2, go.y - dp(&s, 40));
    msleep(500);
    sh("shell \"input text 'name=a%%sb&n=1'\"");
    int before = __atomic_load_n(&requests, __ATOMIC_SEQ_CST);
    NEED(press("GO"), "no GO");
    CHECK(wait_requests(before + 1), "nothing was sent");
    CHECK(!strncmp(request, "POST /capk-post HTTP/1.0\r\n", 26) && strstr(request, "\r\nContent-Length: 12\r\n")
          && strstr(request, "\r\n\r\nname=a+b&n=1"), "sent [%.400s]", request);
    restart(&s);
    msleep(1500);
    CHECK(__atomic_load_n(&requests, __ATOMIC_SEQ_CST) == before + 1, "a restart sends it again");
    CHECK(list(&s) == 0 && button(&s, "POST", &(box){0}), "POST is not kept");
    finish();
done:
    sh("reverse --remove tcp:%d", port);
    close(ls);
}

/* share's answer to a request for PATH, its body too: the status, or 0 if nobody answers. The
   test is a browser on the device's network, which this computer must be on too. */
static char web_ip[32], web_cookie[64];
static int web_port;
static int web(const char *method, const char *path, const void *body, size_t size, char *answer, size_t n)
{
    struct sockaddr_in sa = { 0 };
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)web_port);
    inet_pton(AF_INET, web_ip, &sa.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct timeval t = { 5, 0 };                    /* for connect too */
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof t);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
    char head[512];
    int k = snprintf(head, sizeof head, "%s %s HTTP/1.1\r\nCookie: %s\r\nContent-Length: %zu\r\n\r\n", method, path,
                     web_cookie, size);
    *answer = 0;
    size_t got = 0;
    if (!connect(fd, (struct sockaddr *)&sa, sizeof sa) && send(fd, head, (size_t)k, MSG_NOSIGNAL) == k) {
        const char *p = body;
        for (ssize_t w; size && (w = send(fd, p, size, MSG_NOSIGNAL)) > 0; p += w) size -= (size_t)w;
        for (ssize_t r; got < n - 1 && (r = recv(fd, answer + got, n - 1 - got, 0)) > 0;) got += (size_t)r;
        answer[got] = 0;
    }
    close(fd);
    return strncmp(answer, "HTTP/1.1 ", 9) ? 0 : atoi(answer + 9);
}

/* the address and the code on share's screen */
static int web_shown(const screen *s, char code[8])
{
    int found = 0;
    for (int i = 0; i < s->n; i++) {
        found |= sscanf(s->label[i], "http://%31[0-9.]:%d", web_ip, &web_port) == 2;
        char a[4], b[4];
        if (sscanf(s->label[i], "%3[0-9] %3[0-9]", a, b) == 2) { snprintf(code, 8, "%s%s", a, b); found |= 2; }
    }
    return found == 3;
}

/* share: the page and the code that it needs, a file up and down again, NEW CODE, a restart,
   which keeps the code, and the end of it all once the app is left */
static void test_share(void)
{
    screen s;
    char code[8] = "", again[8] = "", answer[8192];
    if (start("share", &s)) return;
    if (!web_shown(&s, code)) { printf("(skipped: the device has no Wi-Fi) "); finish(); return; }
    if (!web("GET", "/", "", 0, answer, sizeof answer)) {
        printf("(skipped: %s cannot be reached from here) ", web_ip);
        finish();
        return;
    }
    shot before = take();
    CHECK(strstr(answer, "<title>Share</title>") != NULL, "not the page: %.80s", answer);
    CHECK(web("GET", "/list", "", 0, answer, sizeof answer) == 401, "a list without the code: %.40s", answer);
    char wrong[8];
    snprintf(wrong, sizeof wrong, "%s", code);
    wrong[5] = wrong[5] == '0' ? '1' : '0';
    CHECK(web("POST", "/login", wrong, 6, answer, sizeof answer) == 403, "a wrong code: %.40s", answer);
    NEED(web("POST", "/login", code, 6, answer, sizeof answer) == 204 && strstr(answer, "Set-Cookie: "), "the code: %.40s", answer);
    if (!stopped) sscanf(strstr(answer, "Set-Cookie: "), "Set-Cookie: %63[^;]", web_cookie);
    CHECK(web("GET", "/list", "", 0, answer, sizeof answer) == 200 && strstr(answer, "\"name\":\"Download\""),
          "no Download in the list: %.40s", answer);

    /* a name that nobody has, and then has */
    static const char file[] = "/storage/emulated/0/Download/capk-test-share";
    sh("shell \"rm -f '%s.txt' '%s (1).txt'\"", file, file);
    CHECK(web("PUT", "/files/Download/capk-test-share.txt", "up and down", 11, answer, sizeof answer) == 201, "the upload: %.40s", answer);
    char *there = out(NULL, "shell cat %s.txt", file);
    CHECK(!strcmp(there, "up and down"), "on the device: %.40s", there);
    free(there);
    CHECK(web("PUT", "/files/Download/capk-test-share.txt", "twice", 5, answer, sizeof answer) == 201
          && strstr(answer, "capk-test-share (1).txt"), "the same name again: %s", answer);
    CHECK(web("GET", "/files/Download/capk-test-share.txt", "", 0, answer, sizeof answer) == 200
          && strstr(answer, "\r\n\r\nup and down"), "the download: %s", answer);
    CHECK(web("GET", "/files/../../../etc/hosts", "", 0, answer, sizeof answer) == 404, "outside of it: %.40s", answer);
    msleep(500);
    shot after = take();
    box key = {0};
    NEED(button(&s, "NEW CODE", &key), "no NEW CODE button");
    box below = { 0, key.y + key.h, s.w, s.h - s.bottom - key.y - key.h };     /* beside it on a wide screen */
    if (s.w > s.h) below = (box){ s.w / 2, key.y, s.w / 2 - s.right, key.h };
    CHECK(changed(&before, &after, below) > 0, "the files do not show");
    free(before.px); free(after.px);

    restart(&s);
    CHECK(web_shown(&s, again) && !strcmp(code, again), "the code after the restart: %s, not %s", again, code);
    CHECK(web("GET", "/list", "", 0, answer, sizeof answer) == 200, "the browser is still in: %.40s", answer);
    NEED(press("NEW CODE"), "no NEW CODE button");
    msleep(1000);
    CHECK(!list(&s) && web_shown(&s, again) && strcmp(code, again), "NEW CODE: still %s", again);
    CHECK(web("GET", "/list", "", 0, answer, sizeof answer) == 401, "the browser is out: %.40s", answer);
    sh("shell input keyevent HOME");
    msleep(10000);
    CHECK(!web("GET", "/", "", 0, answer, sizeof answer), "it still serves after the app was left");
    sh("shell \"rm -f '%s.txt' '%s (1).txt'\"", file, file);
    finish();
}

/* scan: the camera's picture shows. MAKE draws the code of a typed address, also after a restart. A
   screenshot of that, opened with the app as a gallery would, reads as the same address, with a
   button to open it, and it stays there when the camera is back. No code is held before the camera:
   scan_test has pictures of them. */
#define SCAN_PNG "/storage/emulated/0/Pictures/capk-test-scan.png"
static void test_scan(void)
{
    static const char address[] = "https://example.com/capk-test";
    screen s;
    sh("shell pm clear org.capk.scan");
    if (!sh("install -r %s/apps/scan/build/scan.apk", top)) sh("shell pm grant org.capk.scan " CAMERA);
    if (start("scan", &s)) return;
    char *brand = out(NULL, "shell getprop ro.product.brand");
    if (strncmp(brand, "waydroid", 8)) CHECK(wait_log(" on the screen", 5000), "no picture from the camera");
    free(brand);
    CHECK(!button(&s, "COPY", &(box){0}), "there is something to copy before any code");

    box paste = {0};
    NEED(press("MAKE") && !list(&s) && button(&s, "PASTE", &paste), "MAKE: no PASTE button");
    tap(s.w / 2, paste.y - dp(&s, 40));                 /* the text's box: the keyboard comes up */
    msleep(1000);
    sh("shell input text %s", address);
    msleep(500);
    restart(&s);                                        /* without the keyboard, and with the text */
    CHECK(button_now("PASTE"), "after a restart, not in MAKE any more");
    sh("shell screencap -p " SCAN_PNG);
    sh("shell content call --uri content://media --method scan_file --arg " SCAN_PNG);
    char *row = out(NULL, "shell \"content query --uri content://media/external/images/media --projection _id "
                    "--where \\\"_data='" SCAN_PNG "'\\\"\"");
    char *id = strstr(row, "_id=");
    NEED(id, "the screenshot is not in the media store: %.80s", row);
    int number = id ? atoi(id + 4) : 0;
    free(row);

    sh("shell am force-stop org.capk.scan");
    sh("logcat -c");
    sh("shell am start -W -a android.intent.action.VIEW -d content://media/external/images/media/%d -t image/png "
       "--grant-read-uri-permission -n org.capk.scan/android.app.NativeActivity", number);
    NEED(wait_log("scan: read QR CODE, 29 bytes", 5000), "the screenshot's code is not read");
    msleep(500);
    CHECK(button_now(address), "it does not say %s", address);
    CHECK(button_now("OPEN"), "no OPEN for an address");
    NEED(press("COPY") && press("MAKE") && press("CLEAR") && press("PASTE") && press("SCAN"), "a button is missing");
    msleep(500);
    sh("logcat -c");
    NEED(press("CAMERA"), "no CAMERA button beside a picture");
    msleep(500);
    CHECK(!button_now("CAMERA") && button_now(address), "back at the camera, %s is gone", address);
    sh("shell rm -f " SCAN_PNG);
    sh("shell content call --uri content://media --method scan_file --arg " SCAN_PNG);
    finish();
}

/* what Android's own accessibility finds on the screen, as XML */
static char *found(void)
{
    sh("shell uiautomator dump /data/local/tmp/capk.xml");
    return out(NULL, "shell cat /data/local/tmp/capk.xml");
}
/* the node of that class whose text starts so, or one with that attribute besides */
static int node(const char *xml, const char *cls, const char *text, const char *also)
{
    char a[200], b[100];
    snprintf(a, sizeof a, " text=\"%s", text);
    snprintf(b, sizeof b, "class=\"android.%s\"", cls);
    for (const char *p = xml; (p = strstr(p, "<node ")); p++) {
        const char *end = strchr(p, '>'), *t = strstr(p, a), *c = strstr(p, b), *m = also ? strstr(p, also) : p;
        if (end && t && c && m && t < end && c < end && m < end) return 1;
    }
    return 0;
}
/* a screen reader's action, through the classes that Android calls */
static int act(int action, const char *what)
{
    sh("logcat -c");
    sh("shell \"setprop debug.capk.do '%d|%s'; input keyevent F11\"", action, what);
    int done = wait_log("test: did 1", 2000);
    msleep(300);
    return done;
}

/* blue: it waits for the permission, says when Bluetooth is off, and scans while it is on the screen. What
   it hears are other people's devices, so nothing is connected here, and no picture or name is kept. */
static void test_blue(void)
{
#define NEARBY "shell pm %s org.capk.blue android.permission.BLUETOOTH_%s"
    screen s;
    sh(NEARBY, "revoke", "SCAN");
    sh(NEARBY, "revoke", "CONNECT");
    if (start("blue", &s)) return;
    if (wait_log("bluetooth: no Bluetooth LE", 1000)) {
        CHECK(!button_now("ALLOW") && !button_now("PAUSE"), "a button without Bluetooth LE");
        printf("the rest skipped: no Bluetooth LE ");
        return;
    }
    NEED(button_now("ALLOW") && !button_now("PAUSE"), "nothing asks for the permission to scan");
    sh(NEARBY, "grant", "SCAN");
    sh(NEARBY, "grant", "CONNECT");
    sh("shell input keyevent HOME");
    msleep(500);
    launch();
    NEED(wait_log("blue: may scan", 5000), "it does not see the permission");
    msleep(1000);
    char *on = out(NULL, "shell settings get global bluetooth_on");
    int off = *on != '1';
    free(on);
    if (off) {
        CHECK(button_now("TURN ON"), "it does not say that Bluetooth is off");
        printf("the rest skipped: Bluetooth is off in the phone's settings ");
        return;
    }
    NEED(wait_log("bluetooth: scanning", 3000) && button_now("PAUSE"), "with the permission it does not scan");
    if (!wait_log("blue: a device is heard", 20000)) printf("(nothing is near) ");
    sh("logcat -c");
    CHECK(press("PAUSE") && wait_log("bluetooth: scan stopped", 3000) && button_now("SCAN"), "PAUSE does not");
    sh("logcat -c");
    CHECK(press("SCAN") && wait_log("bluetooth: scanning", 35000), "SCAN does not");
    sh("logcat -c");
    sh("shell input keyevent HOME");
    CHECK(wait_log("bluetooth: scan stopped", 3000), "it scans on off the screen");
    launch();
    CHECK(wait_log("bluetooth: scanning", 35000), "back on the screen, it does not scan");
    CHECK(press("ALL") && button_now("NAMED"), "ALL does not change which are shown");
}

/* weather, with Reykjavik: a search, its forecast, and the widget with its job, if there is one on the home
   screen. HERE is tried only with Location on, at Greenwich, so that nobody is told where the phone is. */
static void use_weather(void)
{
    screen s;
    box b = {0};
    if (start("weather", &s)) return;
    NEED(button_now("SEARCH") && !button_now("REFRESH"), "without a place it does not ask for one");
    NEED(button(&s, "SEARCH", &b), "no SEARCH");
    tap(b.x / 2, b.y + b.h / 2);
    msleep(1000);
    sh("shell input text Reykjavik");
    sh("shell input keyevent ENTER");
    if (!wait_log(" places", 20000)) {
        printf("the rest skipped: no answer to the search (no network?) ");
        finish();
        return;
    }
    msleep(500);
    CHECK(!log_has("weather: 0 places"), "Reykjavik is not found");
    NEED(!list(&s) && button(&s, "SEARCH", &b), "no SEARCH");
    tap(s.w / 3, b.y + b.h + dp(&s, 60));
    NEED(wait_log("weather: 192 hours, 8 days", 20000), "no forecast comes");
    msleep(500);
    CHECK(button_now("REFRESH") && on_screen("Today", &b), "it does not show the days");
    CHECK(!log_has("latitude"), "the log says where");
    sh("logcat -c");
    CHECK(press("REFRESH") && wait_log("weather: 192 hours", 20000), "REFRESH does not");
    int metric = button_now("C, KM/H");
    CHECK(press(metric ? "C, KM/H" : "F, MPH") && button_now(metric ? "F, MPH" : "C, KM/H"), "the units do not change");

    sh("logcat -c");
    if (button_now("ADD WIDGET")) {
        NEED(press("ADD WIDGET"), "no ADD WIDGET");
        msleep(2500);
        CHECK(on_screen("Add to home", &b), "the launcher does not ask about a widget");
        sh("shell input keyevent BACK");
        printf("(no widget on the home screen: only the dialog) ");
    } else {
        /* in a new process, with no activity */
        char *jobs = out(NULL, "shell dumpsys jobscheduler org.capk.weather");
        CHECK(strstr(jobs, "org.capk.weather/capk.Job"), "there is a widget, but no job");
        free(jobs);
        sh("shell input keyevent HOME");
        msleep(1500);
        sh("shell am kill org.capk.weather");
        msleep(500);
        sh("logcat -c");
        sh("shell cmd jobscheduler run -f org.capk.weather 27506");
        CHECK(wait_log("job: done", 25000) && log_has("weather: 192 hours") && !log_has("onCreate"), "the job does not fetch");
        CHECK(!log_has(": failed"), "the widget is not drawn after it");
        launch();
        msleep(1500);
    }

    char *d = out(NULL, "shell cmd location is-location-enabled");
    int off = strncmp(d, "true", 4) != 0;
    free(d);
    if (off) { printf("(HERE skipped: Location is off in the phone's settings) "); finish(); return; }
    sh("shell appops set com.android.shell android:mock_location allow");
    sh("shell cmd location providers add-test-provider fused");
    sh("shell cmd location providers set-test-provider-enabled fused true");
    sh("shell cmd location providers set-test-provider-location fused --location 51.477900,-0.001500 --accuracy 900");
    sh("shell pm grant org.capk.weather android.permission.ACCESS_COARSE_LOCATION");
    msleep(500);
    sh("logcat -c");
    CHECK(press("PLACES") && press("HERE") && wait_log("location: found, about", 32000), "HERE does not find the place");
    CHECK(wait_log("weather: 192 hours", 20000) && button_now("REFRESH"), "no forecast for it");
    d = out(NULL, "shell run-as org.capk.weather od -An -v -t f8 files/places");
    CHECK(strstr(d, "5.14799999999999") || strstr(d, "5.14800000000000"), "the place kept is not 51.48, on two decimals");
    free(d);
    sh("shell cmd location providers remove-test-provider fused");
    sh("shell appops set com.android.shell android:mock_location default");
    finish();
}
/* with none of the places that the phone's owner has: they are put aside, and back at the end. Those put
   aside by a run that was broken off are still the owner's. */
static void test_weather(void)
{
#define IN_FILES "shell \"run-as org.capk.weather sh -c 'cd files && { %s }'\""
    sh("shell am force-stop org.capk.weather");
    sh(IN_FILES, "[ -e places.theirs ] || mv places places.theirs; [ -e forecast.theirs ] || mv forecast forecast.theirs; rm -f places forecast;");
    use_weather();
    stopped = 0;
    sh("shell am force-stop org.capk.weather");
    sh(IN_FILES, "rm -f places forecast; mv places.theirs places; mv forecast.theirs forecast;");
}

/* typed and entered; %s is a space for `input text`, and $ is for the shell in the app, not this one's or adb's */
static void type_line(const char *line)
{
    char s[600];
    size_t n = 0;
    for (; *line && n < sizeof s - 8; line++) {
        if (*line == ' ') n += (size_t)sprintf(s + n, "%%s");
        else if (*line == '$') n += (size_t)sprintf(s + n, "\\$");
        else s[n++] = *line;
    }
    s[n] = 0;
    sh("shell \"input text '%s'; input keyevent ENTER\"", s);
}

/* term: what the shell in it does is seen in the log, where that writes with Android's own log command */
static void test_term(void)
{
    screen s;
    char v[32], w[32];
    if (start("term", &s)) return;
    NEED(wait_log("term: a shell runs, ", 3000), "no shell runs");
    msleep(500);
    shot a = take();
    type_line("log -p i -t capk got$((6*7))");
    NEED(wait_log("got42", 5000), "the shell does not do what is typed");
    box view = { 0, s.top + dp(&s, 48), s.w, s.h / 3 };
    shot b = take();
    CHECK(changed(&a, &b, view) > 0, "what is typed does not show");
    /* the keyboard takes a part of the screen, and the shell knows */
    sh("logcat -c");
    tap(s.w / 2, s.top + dp(&s, 200));
    NEED(wait_log("term: ", 5000) && log_value("term: ", " x", v, sizeof v), "a tap does not bring the keyboard up");
    msleep(500);
    type_line("log -p i -t capk size $(stty size)");
    CHECK(wait_log("size ", 5000) && log_value("size ", " ", w, sizeof w), "stty does not tell the size");
    char *log = out(NULL, "logcat -d -s capk:I"), want[64], *last = NULL;
    for (char *p = log; (p = strstr(p, "term: ")); p++) last = p;
    int cols = 0, rows = 0;
    if (last) sscanf(last, "term: %d x %d", &cols, &rows);
    snprintf(want, sizeof want, "size %d %d", rows, cols);
    CHECK(strstr(log, want), "the shell does not have %s", want);
    free(log);
    /* the keyboard closed, and typed on as on a hardware one: it goes to the shell, and the keyboard stays closed */
    sh("logcat -c");
    sh("shell input keyevent BACK");
    NEED(wait_log("keyboard: closed by the user", 3000), "BACK does not close the keyboard");
    msleep(500);
    type_line("log -p i -t capk hard$((5*5))");
    CHECK(wait_log("hard25", 5000), "keys are lost after the keyboard was closed");
    /* ctrl c, with the key below the text */
    type_line("sleep 100");
    msleep(500);
    NEED(press("CTRL"), "no CTRL key");
    sh("shell input text c");
    msleep(500);
    type_line("log -p i -t capk status$?");
    CHECK(wait_log("status130", 5000), "ctrl c does not stop a program");
    /* a word picked and copied */
    type_line("clear; echo capk-copied");
    msleep(800);
    sh("shell input swipe %d %d %d %d 800", dp(&s, 40), s.top + dp(&s, 52), dp(&s, 40), s.top + dp(&s, 52));
    CHECK(press("COPY") && wait_log("term: copied 11 bytes", 3000), "a long press and COPY do not copy the word");
    /* vi has the screen to itself, and gives it back */
    msleep(500);
    shot before = take();
    type_line("vi");
    msleep(1200);
    shot vi = take();
    CHECK(changed(&before, &vi, view) > 0, "vi does not show");
    sh("shell input keyevent ESCAPE");         /* over the ESC key Android shows what was copied, for a while */
    type_line(":q!");
    msleep(500);
    type_line("log -p i -t capk after$((40+2))vi");
    CHECK(wait_log("after42vi", 5000), "vi does not end");
    /* the size of the text; it is put back */
    CHECK(press("A+") && wait_log("term: text of ", 3000), "A+ does nothing");
    CHECK(press("A-"), "no A-");
    msleep(500);
    /* a second shell beside it, each with what is typed into it; closed, the first is as it was */
    sh("logcat -c");
    type_line("cd /system; who=first");
    NEED(press("+") && wait_log("term: a shell runs, ", 3000), "+ starts no other shell");
    msleep(800);
    type_line("log -p i -t capk $PWD-$who-");
    CHECK(wait_log("/system--", 5000), "the second shell is not in the first one's folder, or not its own");
    type_line("sleep 100");
    msleep(500);
    NEED(press("SHELL 1"), "there is no tab");
    type_line("log -p i -t capk is$who");
    CHECK(wait_log("isfirst", 5000), "the first shell is not the one it was");
    NEED(press("SHELL 2") && press("CLOSE SHELL") && !log_has("term: 1 shells"), "a running program is ended at once");
    NEED(press("CLOSE SHELL") && wait_log("term: 1 shells", 2000), "a second press does not close the shell");
    type_line("log -p i -t capk still$who");
    CHECK(wait_log("stillfirst", 5000), "the first shell does not go on");
    /* left with the screen off, a program runs on, and the notification goes when it ends */
    sh("logcat -c");
    sh("shell input keyevent HOME");
    msleep(1500);
    CHECK(!log_has("app: also in the background"), "a shell that only waits keeps the app going");
    launch();
    msleep(1000);
    type_line("i=0; while [ $i -lt 14 ]; do sleep 1; i=$((i+1)); log -p i -t capk tick$i; done");
    msleep(1000);
    sh("shell input keyevent BACK");                    /* the keyboard, if it is there, and the app */
    sh("shell input keyevent HOME");
    CHECK(wait_log("app: also in the background", 3000), "a program does not keep the app going");
    char *left = out(NULL, "shell dumpsys activity services org.capk.term");
    CHECK(strstr(left, "capk.Stay") && strstr(left, "isForeground=true"), "there is no service in the foreground");
    free(left);
    CHECK(wait_log("tick14", 20000), "the program does not run on");
    CHECK(wait_log("app: only on the screen", 6000), "the notification stays after its end");
    launch();
    msleep(1000);
    /* the end of the shell, and another */
    sh("logcat -c");
    type_line("exit 3");
    CHECK(wait_log("term: the shell has ended, 3", 5000), "exit does not end it");
    sh("shell input keyevent ENTER");
    CHECK(wait_log("term: a shell runs, ", 5000), "a key starts no other");
    free(a.px); free(b.px); free(before.px); free(vi.px);
    finish();
}

static void test_access(void)
{
    enum { CLICK = 16, READ = 64, FORWARD = 4096, BACK = 8192, SET_TEXT = 0x200000 };
    screen s;
    if (start("fetch", &s)) return;
    char *d = found();
    NEED(node(d, "widget.Button", "GO", "clickable=\"true\""), "Android does not find the button GO");
    CHECK(node(d, "widget.EditText", "https://", NULL) && node(d, "widget.TextView", "FETCH", NULL), "nor the address or the title");
    CHECK(!node(d, "widget.TextView", "C Fetch", NULL), "but it finds the title bar that nobody sees");
    free(d);
    CHECK(act(SET_TEXT, "https|abc \303\251 def"), "the text of the address cannot be set");
    shot before = take();
    CHECK(act(READ, "HEADERS"), "a screen reader cannot come to HEADERS");
    shot after = take();
    box b = { 0 };
    CHECK(button(&s, "HEADERS", &b) && changed(&before, &after, b) > b.w, "no frame is drawn around it");
    free(before.px);
    free(after.px);
    CHECK(act(CLICK, "HEADERS"), "HEADERS cannot be clicked");
    d = found();
    CHECK(node(d, "widget.EditText", "abc \303\251 def", NULL), "the address is not the text that was set");
    CHECK(node(d, "widget.Button", "BODY", NULL), "the click on HEADERS did nothing");
    free(d);
    finish();

    if (start("devinfo", &s)) return;
    CHECK(act(FORWARD, ""), "the list does not scroll");
    d = found();
    CHECK(node(d, "widget.ScrollView", "", "scrollable=\"true\"") && !node(d, "widget.TextView", "MODEL, ", NULL), "it is where it was");
    free(d);
    CHECK(act(BACK, ""), "it does not scroll back");
    d = found();
    CHECK(node(d, "widget.TextView", "MODEL, ", NULL), "a name and its value are not read as one, or it did not scroll back");
    free(d);
    finish();

    if (start("noise", &s)) return;
    CHECK(act(FORWARD, "How loud: FAN") && wait_log("Fan", 2000), "a slider does not move");
    d = found();
    CHECK(node(d, "widget.SeekBar", "How loud: FAN", NULL) && node(d, "widget.Switch", "FAN", "checked=\"true\""), "it did not turn the fan on");
    free(d);
    CHECK(act(CLICK, "FAN"), "the fan cannot be turned off");
    finish();

    /* a PDF's text, which Android has since 15 */
    char *sdk = out(NULL, "shell getprop ro.build.version.sdk");
    int reads = atoi(sdk) >= 35;
    free(sdk);
    if (start("read", &s)) return;
    char *mode = out(NULL, "shell appops get org.capk.read MANAGE_EXTERNAL_STORAGE");
    int had = strstr(mode, "allow") != NULL;
    free(mode);
    if (!had) sh("shell appops set org.capk.read MANAGE_EXTERNAL_STORAGE allow");
    bytes p = make_pdf(40);
    sh("shell mkdir -p " BOOKS);
    CHECK(!put(BOOKS "/capk-access.pdf", p.d, p.n), "the PDF does not copy");
    free(p.d);
    CHECK(open_test_book("capk-access.pdf", "application/pdf") && wait_log("pdf: 40 pages", 3000), "the PDF does not open");
    free(found());                          /* only once something asks are the pages read */
    /* it knows the book again from an earlier test, and where that left it */
    for (int i = 0; i < 40 && act(BACK, ""); i++) msleep(500);
    free(found());
    msleep(500);
    d = found();
    CHECK(node(d, "widget.Button", reads ? "Page 1 of 40\"" : "Page 1 of 40, as a picture", NULL), "the page has no number");
    CHECK(node(d, "widget.TextView", "This is page 1 of the sample.", NULL) == reads, "the page's text is %s", reads ? "not found" : "there");
    free(d);
    CHECK(act(FORWARD, ""), "the pages do not scroll");
    msleep(1000);
    d = found();
    CHECK(!node(d, "widget.Button", "Page 1 of", NULL) && node(d, "widget.TextView", "This is page 2 of the sample", NULL) == reads, "it is where it was, or page 2 is not read");
    free(d);
    sh("shell rm -r " BOOKS);
    finish();
    if (!had) sh("shell appops set org.capk.read MANAGE_EXTERNAL_STORAGE default");
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: device_test CAPK_TOP [APP...]\n"); return 2; }
    top = argv[1];
    static char dir[512];
    snprintf(dir, sizeof dir, "%s/tests/build/shots", top);
    shots_dir = dir;
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s'", dir, dir);
    if (system(cmd)) { fprintf(stderr, "cannot make %s\n", dir); return 2; }
    if (getenv("ADB")) adb = getenv("ADB");
    char *state = out(NULL, "get-state");
    if (strncmp(state, "device", 6)) {
        printf("device: no device (adb get-state: %s); start Waydroid (scripts/waydroid.sh "
               "start) and set ANDROID_SERIAL\n", *state ? state : "nothing");
        return 1;
    }
    free(state);
    char *model = out(NULL, "shell getprop ro.product.model");
    model[strcspn(model, "\r\n")] = 0;
    printf("device: %s\n", model);
    free(model);
    sh("shell setprop debug.capk.test 1");
    sh("shell input keyevent WAKEUP");

    static const struct { const char *name; void (*fn)(void); } tests[] = {
        { "hello", test_hello }, { "bounce", test_bounce }, { "paint", test_paint },
        { "tilt", test_tilt }, { "keys", test_keys }, { "pad", test_pad }, { "fetch", test_fetch },
        { "devinfo", test_devinfo }, { "timer", test_timer }, { "calc", test_calc },
        { "snake", test_snake }, { "tuner", test_tuner }, { "view", test_view },
        { "camera", test_camera }, { "film", test_film }, { "fonts", test_fonts }, { "gltests", test_gltests },
        { "notes", test_notes }, { "widget", test_widget }, { "sheet", test_sheet }, { "read", test_read }, { "share", test_share },
        { "scan", test_scan }, { "music", test_music }, { "video", test_video },
        { "compass", test_compass }, { "track", test_track }, { "noise", test_noise }, { "recorder", test_recorder }, { "term", test_term }, { "blue", test_blue },
        { "weather", test_weather },
        { "maze", test_maze }, { "access", test_access },
        { "sound", test_sound }, { "rotation", test_rotation },
    };
    asked = argv + 2;
    nasked = argc - 2;
    for (size_t i = 0; i < sizeof tests / sizeof *tests; i++) {
        int wanted = argc == 2;
        for (int k = 2; k < argc; k++) wanted |= !strcmp(argv[k], tests[i].name);
        if (wanted) tests[i].fn();
    }

    sh("shell setprop debug.capk.test 0");
    sh("shell rm -f /data/local/tmp/capk-test.raw");
    sh("shell input keyevent HOME");
    if (fails) { printf("device: %d of %d checks failed\n", fails, checks); return 1; }
    printf("device: all %d checks passed\n", checks);
    return 0;
}
