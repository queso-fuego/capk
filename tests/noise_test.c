/* Host-side test of apps/noise under ASan/UBSan, all of it: what the sounds are like, measured; and the app
 * (main.c is in here) with the touches, the clock and the system's player faked, through whole nights.
 *   noise_test DIR SANS BOLD      its screens go to DIR/NAME.png */
#define TEST "noise"
#include "check.h"
#include <time.h>
static time_t fake_time(time_t *t);
#define time fake_time
#include "../apps/noise/main.c"
#include "../tools/png.h"
#include <android/font.h>
#include <android/font_matcher.h>
#include <math.h>
#include <stdbool.h>
#include <unistd.h>

static const char *font_path[2];
static int64_t clock_ns = 5000000000000;
static time_t fake_time(time_t *t) { (void)t; return (time_t)(1797700000 + clock_ns / SEC); }

/* ---- the runtime and Android */
static capk_audio_fill *filling;
static capk_media_fn *told_fn;
static int no_sound, no_media, media_on = -1, toasts, saves;
static int64_t media_ms, song_length;
static char song_title[80], song_artist[80];
static struct saved file;                           /* noise.state */
static int have_file;
int __android_log_print(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; return 0; }
int capk_audio_start(capk_app *a, int channels, capk_audio_fill *fn, void *user)
{
    (void)a; (void)user;
    CHECK(channels == 2, "%d channels", channels);
    if (!no_sound) filling = fn;
    return no_sound ? -1 : 48000;
}
void capk_audio_stop(capk_app *a) { (void)a; filling = NULL; }
void capk_audio_relaxed(int on) { (void)on; }
int capk_media(capk_app *a, int on, int64_t ms, capk_media_fn *fn)
{
    (void)a;
    if (no_media) return -1;
    if (on || media_on >= 0) media_on = on;
    media_ms = ms;
    told_fn = fn;
    return 0;
}
void capk_media_song(capk_app *a, const capk_song *s)
{
    (void)a;
    snprintf(song_title, sizeof song_title, "%s", s->title);
    snprintf(song_artist, sizeof song_artist, "%s", s->artist);
    song_length = s->length;
}
void capk_toast(capk_app *a, const char *text) { (void)a; (void)text; toasts++; }
void capk_redraw(capk_app *a) { (void)a; }
static void (*life)(int);
void capk_on_lifecycle(void (*fn)(int)) { life = fn; }
void capk_set_theme(capk_app *a, int theme) { a->theme = theme % 3; a->dark = a->theme == CAPK_DARK; }
int64_t capk_now_ns(void) { return clock_ns; }
int capk_save(capk_app *a, const char *n, const void *d, size_t size)
{
    (void)a; (void)n;
    CHECK(size == sizeof file, "a state of %zu bytes", size);
    memcpy(&file, d, sizeof file);
    have_file = 1;
    saves++;
    return 0;
}
int capk_load_into(capk_app *a, const char *n, void *d, size_t size) { (void)a; (void)n; if (have_file) memcpy(d, &file, size); return have_file; }

/* the timers: when each is due */
static struct { capk_timer *t; int64_t at; } due_at[4];
int capk_timer_start(capk_timer *t, int ms, capk_call *fn, void *data)
{
    int i = 0;
    while (due_at[i].t && due_at[i].t != t) i++;
    due_at[i].t = t;
    due_at[i].at = clock_ns + (int64_t)ms * 1000000;
    t->on = 1; t->fn = fn; t->data = data;
    return 0;
}
void capk_timer_stop(capk_timer *t) { t->on = 0; }
static int woken;                                   /* how often a timer fired */
static void pass(double secs)
{
    int64_t end = clock_ns + (int64_t)(secs * 1e9);
    for (;;) {
        int first = -1;
        for (int i = 0; i < 4; i++)
            if (due_at[i].t && due_at[i].t->on && due_at[i].at <= end && (first < 0 || due_at[i].at < due_at[first].at)) first = i;
        if (first < 0) break;
        if (due_at[first].at > clock_ns) clock_ns = due_at[first].at;
        capk_timer *t = due_at[first].t;
        t->on = 0;
        woken++;
        t->fn(t->data);
    }
    clock_ns = end;
}

struct AFont { int bold; };
struct AFontMatcher { struct AFont font; };
static struct AFontMatcher matcher;
AFontMatcher *AFontMatcher_create(void) { return &matcher; }
void AFontMatcher_destroy(AFontMatcher *m) { (void)m; }
void AFontMatcher_setStyle(AFontMatcher *m, uint16_t w, bool i) { (void)i; m->font.bold = w > 500; }
AFont *AFontMatcher_match(const AFontMatcher *m, const char *family, const uint16_t *text, const uint32_t n, uint32_t *run)
{
    (void)m; (void)family; (void)text; (void)n; (void)run;
    return &matcher.font;
}
uint16_t AFont_getWeight(const AFont *f) { return f->bold ? 700 : 400; }
bool AFont_isItalic(const AFont *f) { (void)f; return 0; }
size_t AFont_getAxisCount(const AFont *f) { (void)f; return 0; }
const char *AFont_getFontFilePath(const AFont *f) { return font_path[f->bold]; }
size_t AFont_getCollectionIndex(const AFont *f) { (void)f; return 0; }
void AFont_close(AFont *f) { (void)f; }

struct AInputEvent { float x, y; int action, key; };
int32_t AInputEvent_getType(const AInputEvent *e) { return e->key ? AINPUT_EVENT_TYPE_KEY : AINPUT_EVENT_TYPE_MOTION; }
int32_t AMotionEvent_getAction(const AInputEvent *e) { return e->action; }
float AMotionEvent_getX(const AInputEvent *e, size_t i) { (void)i; return e->x; }
float AMotionEvent_getY(const AInputEvent *e, size_t i) { (void)i; return e->y; }
int32_t AKeyEvent_getKeyCode(const AInputEvent *e) { return e->key; }
int32_t AKeyEvent_getAction(const AInputEvent *e) { return e->action; }

/* ---- the phone */
static ANativeActivity activity;
static capk_app fake = { .activity = &activity, .dpi = 420, .dark = 1, .resumed = 1 };
static capk_canvas screen;

static void size(int w, int h, int top, int bottom, int left_, int right)
{
    fake.width = w; fake.height = h;
    fake.safe_top = top; fake.safe_bottom = bottom; fake.safe_left = left_; fake.safe_right = right;
    free(screen.px);
    screen = (capk_canvas){ malloc((size_t)w * (size_t)h * 4), w, h, w };
}
static void upright(void) { size(1080, 2400, 120, 60, 0, 0); }

/* draws, and checks that the buttons and sliders lie in the safe area and not on each other */
static void draw(void)
{
    capk_box safe = capk_safe(&fake), b, o;
    const char *label, *other;
    capk__ui_frame();
    app_draw(&fake, &screen);
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) {
        CHECK(b.x >= safe.x && b.y >= safe.y && b.x + b.w <= safe.x + safe.w && b.y + b.h <= safe.y + safe.h,
              "%s is outside the safe area, at %dx%d", label, fake.width, fake.height);
        CHECK(b.w >= capk_dp(&fake, 32) && b.h >= capk_dp(&fake, 28), "%s is %dx%d, at %dx%d", label, b.w, b.h, fake.width, fake.height);
        for (int k = 0; k < i && capk__ui_drawn(k, &o, &other); k++)
            CHECK(b.x >= o.x + o.w || o.x >= b.x + b.w || b.y >= o.y + o.h || o.y >= b.y + b.h,
                  "%s lies on %s, at %dx%d", label, other, fake.width, fake.height);
    }
    layout L = lay(&fake);
    for (int i = 0; i < SOUNDS; i++)
        CHECK(L.track[i].w >= capk_dp(&fake, 120) && L.rows[i].y + L.rows[i].h <= L.label.y, "%s has no room for its slider, at %dx%d",
              NAME[i], fake.width, fake.height);
}
static void shot(const char *file_name)
{
    char path[512];
    draw();
    snprintf(path, sizeof path, "%s.png", file_name);
    if (png_write(path, screen.px, screen.w, screen.h, screen.stride, 0)) perror(path);
}
static void finger(int action, int x, int y)
{
    AInputEvent e = { (float)x, (float)y, action, 0 };
    app_input(&fake, &e);
}
static int shown(const char *want)
{
    const char *label;
    capk_box b;
    draw();
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) if (!strcmp(label, want)) return 1;
    return 0;
}
static void tap(const char *want)
{
    const char *label;
    capk_box b;
    draw();
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) {
        if (strcmp(label, want)) continue;
        finger(AMOTION_EVENT_ACTION_DOWN, b.x + b.w / 2, b.y + b.h / 2);
        finger(AMOTION_EVENT_ACTION_UP, b.x + b.w / 2, b.y + b.h / 2);
        return;
    }
    CHECK(0, "no button %s", want);
}
/* a finger from the middle of i's slider to f of it, 0..1 */
static void drag(int i, float f)
{
    capk_box t = lay(&fake).track[i];
    finger(AMOTION_EVENT_ACTION_DOWN, t.x + t.w / 2, t.y);
    finger(AMOTION_EVENT_ACTION_MOVE, t.x + (int)(f * (float)t.w), t.y + 500);
    finger(AMOTION_EVENT_ACTION_UP, t.x + (int)(f * (float)t.w), t.y + 500);
}
/* how loud it is now, over a few seconds that the clock does not count; 0: no stream */
static double loud(int secs)
{
    static float x[2 * 480];
    double sum = 0;
    if (!filling) return 0;
    for (int i = 0; i < 100 * secs + 200; i++) {
        filling(NULL, x, 480, 2, 48000);
        if (i >= 200) for (int k = 0; k < 2 * 480; k++) sum += (double)x[k] * (double)x[k];    /* once it has come to rest */
    }
    return sqrt(sum / (100 * secs * 960));
}

/* ---- the sounds */
#define NFFT 4096
static void fft(double *re, double *im)
{
    for (int i = 1, j = 0; i < NFFT; i++) {
        int bit = NFFT >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { double t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= NFFT; len <<= 1)
        for (int i = 0; i < NFFT; i += len)
            for (int k = 0; k < len / 2; k++) {
                double w = -2 * M_PI * k / len, c = cos(w), s = sin(w);
                double *ar = &re[i + k], *ai = &im[i + k], *br = &re[i + k + len / 2], *bi = &im[i + k + len / 2];
                double tr = *br * c - *bi * s, ti = *br * s + *bi * c;
                *br = *ar - tr; *bi = *ai - ti;
                *ar += tr; *ai += ti;
            }
}

static sounds one;
/* dB in each octave from 62.5 Hz up (8 of them), of a sound alone */
static void octaves(int which, int rate, double db[8])
{
    static float x[NFFT * 2];
    static double re[NFFT], im[NFFT];
    float level[SOUNDS] = { 0 };
    double p[8] = { 0 };
    level[which] = 1;
    sounds_seed(&one, 7);
    for (int i = 0; i < rate / NFFT * 2; i++) sounds_fill(&one, level, 1, x, NFFT, 2, rate);    /* up to loudness */
    for (int turn = 0; turn < 60; turn++) {
        sounds_fill(&one, level, 1, x, NFFT, 2, rate);
        for (int i = 0; i < NFFT; i++) { re[i] = x[2 * i] * (0.5 - 0.5 * cos(2 * M_PI * i / NFFT)); im[i] = 0; }
        fft(re, im);
        for (int k = 1; k < NFFT / 2; k++) {
            double hz = (double)k * rate / NFFT;
            int o = (int)floor(log2(hz / 62.5));
            if (o >= 0 && o < 8) p[o] += re[k] * re[k] + im[k] * im[k];
        }
    }
    for (int o = 0; o < 8; o++) db[o] = 10 * log10(p[o]);
}

static void test_colors(void)
{
    /* an octave has twice the width of the one below it: white has 3 dB more in it, pink as much, brown 3 dB less */
    static const double slope[3] = { 3.01, 0, -3.01 };
    static const int rates[] = { 44100, 48000, 96000 };
    for (int r = 0; r < 3; r++)
        for (int w = WHITE; w <= BROWN; w++) {
            double db[8];
            octaves(w, rates[r], db);
            /* brown's lowest one is where it was cut for the speaker's sake */
            for (int o = 2; o < 8; o++)
                CHECK(fabs(db[o] - db[1] - (o - 1) * slope[w]) < 1.2, "%s at %d Hz: %.1f dB from 125 Hz to %.0f, not %.1f",
                      NAME[w], rates[r], db[o] - db[1], 62.5 * (1 << o), (o - 1) * slope[w]);
        }
}

static void test_loudness(void)
{
    static const int rates[] = { 44100, 48000, 96000 };
    static const float rms[SOUNDS] = { 0.07f, 0.11f, 0.18f, 0.08f, 0.08f, 0.09f, 0.09f, 0.12f };
    static float x[2 * 997];
    for (int r = 0; r < 3; r++)
        for (int w = 0; w <= SOUNDS; w++) {                 /* SOUNDS: all at once */
            float level[SOUNDS] = { 0 }, most = 0;
            double sum = 0, mean = 0, across = 0;
            long n = 0;
            int bad = 0;
            for (int i = 0; i < SOUNDS; i++) level[i] = w == SOUNDS || i == w;
            sounds_seed(&one, 11);
            for (int i = 0; i < rates[r] / 997 * 90; i++) {
                sounds_fill(&one, level, 1, x, 997, 2, rates[r]);
                if (i < 100) continue;
                for (int k = 0; k < 997; k++) {
                    float a = x[2 * k], b = x[2 * k + 1];
                    if (!isfinite(a) || !isfinite(b)) bad = 1;
                    most = fmaxf(most, fmaxf(fabsf(a), fabsf(b)));
                    sum += (double)a * a; mean += a; across += (double)a * b;
                    n++;
                }
            }
            const char *what = w == SOUNDS ? "all at once" : NAME[w];
            double got = sqrt(sum / n), off = 20 * log10(got / (w == SOUNDS ? 0.18f : rms[w]));
            CHECK(!bad, "%s at %d Hz: not a number", what, rates[r]);
            CHECK(most <= 1, "%s at %d Hz: a peak of %.2f", what, rates[r], (double)most);
            /* the gusts are not the same from one minute to the next; white keeps the loudness that is heard: at 96 kHz there is as much again beyond it */
            CHECK(fabs(off) < (w <= PINK && rates[r] == 96000 ? 3.5 : w == WIND ? 2.5 : 1.6), "%s at %d Hz: %.3f, %+.1f dB off", what, rates[r], got, off);
            CHECK(fabs(mean / n) < 0.002, "%s at %d Hz: around %.4f, not 0", what, rates[r], mean / n);
            CHECK(fabs(across / sum) < 0.8, "%s at %d Hz: left and right are %.2f the same", what, rates[r], across / sum);
        }
}

/* turned on and off, and the sliders moved, without a jump; then it is quite silent */
static void test_smooth(void)
{
    static float x[480];
    float level[SOUNDS] = { [BROWN] = 1 }, last = 0, steady = 0, jump = 0;
    sounds_seed(&one, 3);
    for (int i = 0; i < 1000; i++) {
        sounds_fill(&one, level, 1, x, 480, 1, 48000);
        for (int k = 0; k < 480; k++) { if (i > 200) steady = fmaxf(steady, fabsf(x[k] - last)); last = x[k]; }
    }
    for (int i = 0; i < 1000; i++) {
        level[BROWN] = i / 20 % 2 ? 1 : 0;
        sounds_fill(&one, level, i / 70 % 2 ? 0 : 1, x, 480, 1, 48000);
        for (int k = 0; k < 480; k++) { jump = fmaxf(jump, fabsf(x[k] - last)); last = x[k]; }
    }
    CHECK(jump < steady * 1.25f, "a jump of %.4f; %.4f while it just plays", (double)jump, (double)steady);
    level[BROWN] = 0;
    for (int i = 0; i < 300; i++) sounds_fill(&one, level, 1, x, 480, 1, 48000);
    int loud_ones = 0;
    for (int k = 0; k < 480; k++) loud_ones += x[k] != 0;
    CHECK(!loud_ones && one.gain[BROWN] == 0, "not silent with nothing on");
    sounds_fill(&one, level, 1, x, 0, 1, 48000);
    sounds_fill(&one, level, 1, x, 1, 1, 48000);
}

/* ---- the app */
static void test_night(void)
{
    tap("PLAY");
    CHECK(playing && filling && media_on == 1 && shown("PAUSE"), "PLAY does not");
    CHECK(!strcmp(song_title, "Brown") && !strcmp(song_artist, "for 1 hour") && song_length == 3600000 && media_ms == 0,
          "the system hears of %s, %s, %lld ms", song_title, song_artist, (long long)song_length);
    double full = loud(20);
    CHECK(full > 0.18 * 0.49 * 0.9 && full < 0.18 * 0.49 * 1.1, "%.4f loud at 70%%", full);

    /* the screen goes off: nothing to do until the timer ends */
    fake.resumed = 0;
    life(0);
    woken = 0;
    pass(54 * 60);
    CHECK(fabs(loud(20) / full - 1) < 0.1, "quieter after 54 minutes");
    pass(3.5 * 60);                         /* half of the last 5 minutes are left */
    double half = loud(20) / full;
    CHECK(half > 0.22 && half < 0.28, "%.2f as loud half way through the end", half);
    pass(2 * 60);
    CHECK(loud(20) / full < 0.02, "not yet quiet with half a minute left");
    CHECK(playing && woken == 0, "woken %d times in an hour", woken);
    pass(31);
    CHECK(!playing && media_on == 0 && !filling && woken == 2, "it does not stop after an hour: %d, %d, woken %d", playing, media_on, woken);
    fake.resumed = 1;
    life(1);
    CHECK(shown("PLAY"), "no PLAY after the end");

    /* held, it keeps its place; held for long, it starts anew */
    tap("PLAY");
    CHECK(rest() == 3600 * SEC, "the next night has %lld s", (long long)(rest() / SEC));
    pass(600);
    tap("PAUSE");
    CHECK(!playing && filling, "the stream closes before it is quiet");
    pass(1);
    CHECK(!filling && media_on == 0 && media_ms == 600000, "held at %lld ms", (long long)media_ms);
    pass(60);
    told_fn(&fake, CAPK_PLAY, 0);           /* as after a call */
    CHECK(playing && rest() == 3000 * SEC && media_ms == 600000, "%lld s left after a call", (long long)(rest() / SEC));
    tap("PAUSE");
    pass(3600);
    tap("PLAY");
    CHECK(rest() == 3600 * SEC, "%lld s left after it was held for an hour", (long long)(rest() / SEC));
    tap("PAUSE");
    tap("PLAY");                            /* within the fade: the same stream */
    pass(2);
    CHECK(filling && loud(5) > full * 0.8, "PLAY right after PAUSE is silent");
}

static void test_player(void)               /* the system's */
{
    CHECK(playing, "not playing");
    told_fn(&fake, CAPK_SEEK, 1800000);
    CHECK(llabs(rest() - 1800 * SEC) < SEC && media_ms == 1800000, "the bar's middle leaves %lld s", (long long)(rest() / SEC));
    told_fn(&fake, CAPK_PREVIOUS, 0);
    CHECK(rest() == 3600 * SEC && media_ms == 0, "PREVIOUS leaves %lld s", (long long)(rest() / SEC));
    told_fn(&fake, CAPK_NEXT, 0);
    CHECK(rest() == 7200 * SEC && song_length == 7200000 && !strcmp(song_artist, "for 2 hours"), "NEXT: %s", song_artist);
    told_fn(&fake, CAPK_SEEK, 99999999);
    CHECK(rest() == SEC, "past the end: %lld ns", (long long)rest());
    told_fn(&fake, CAPK_PREVIOUS, 0);
    double full = loud(10);
    told_fn(&fake, CAPK_QUIET, 1);
    double less = loud(10) / full;
    CHECK(less > 0.17 && less < 0.23, "%.2f as loud while directions are spoken", less);
    told_fn(&fake, CAPK_QUIET, 0);

    /* with no timer it never stops */
    tap("OFF");
    CHECK(song_length == 0 && !strcmp(song_artist, "until you stop it"), "OFF: %s, %lld ms", song_artist, (long long)song_length);
    told_fn(&fake, CAPK_SEEK, 1000);
    told_fn(&fake, CAPK_PREVIOUS, 0);
    pass(30 * 3600);
    CHECK(playing && loud(10) > full * 0.8, "it stops with no timer");
    told_fn(&fake, CAPK_PAUSE, 0);
    pass(2);
    CHECK(!playing && media_ms == 0, "held with no timer at %lld ms", (long long)media_ms);
    tap("15M");
    tap("PLAY");
    CHECK(rest() == 900 * SEC, "15M: %lld s", (long long)(rest() / SEC));
    pass(901);
    CHECK(!playing, "it plays on after 15 minutes");
}

static void test_mix(void)
{
    tap("PLAY");
    tap("RAIN");
    CHECK(!strcmp(song_title, "Brown, Rain"), "the mix is %s", song_title);
    drag(WAVES, 1.4f);
    CHECK(state.on[WAVES] && state.level[WAVES] == 1 && sliding < 0, "WAVES at %.2f", (double)state.level[WAVES]);
    drag(RAIN, 0);
    CHECK(!state.on[RAIN] && !strcmp(song_title, "Brown, Waves"), "RAIN slid down: %s", song_title);
    tap("RAIN");
    CHECK(state.on[RAIN] && state.level[RAIN] == 0.5f, "RAIN comes back at %.2f", (double)state.level[RAIN]);
    tap("RAIN");
    tap("BROWN");
    tap("WAVES");
    CHECK(playing && !strcmp(song_title, "Silence") && loud(2) == 0, "nothing on: %s", song_title);
    draw();
    tap("PAUSE");
    pass(2);
    toasts = 0;
    tap("PLAY");
    CHECK(!playing && toasts == 1, "it plays nothing");
    for (int i = 0; i < SOUNDS; i++) tap(NAME[i]);
    tap("PLAY");
    CHECK(!strcmp(song_title, "White, Pink, Brown, Rain, Waves, Stream, Wind, Fan"), "all of them: %s", song_title);

    /* what was chosen is there the next time; a damaged file does no harm */
    memset(&state, 0, sizeof state);
    state = file;
    CHECK(state.on[FAN] && state.level[WAVES] == 1 && timers[state.timer].minutes == 15, "the file does not have the mix");
    tap("PAUSE");
    pass(2);

    /* refused */
    toasts = 0;
    no_sound = 1;
    tap("PLAY");
    CHECK(!playing && toasts == 1, "it plays with no sound output");
    no_sound = 0;
    no_media = 1;
    tap("PLAY");
    pass(1);
    CHECK(!playing && !filling && toasts == 2, "it plays during a call");
    no_media = 0;

    AInputEvent e = { 0, 0, AKEY_EVENT_ACTION_DOWN, AKEYCODE_SPACE };
    CHECK(app_input(&fake, &e) && playing, "the space bar does not play");
    e.key = AKEYCODE_BACK;
    CHECK(!app_input(&fake, &e), "it keeps BACK");
}

static void test_sizes(void)
{
    static const int sizes[][6] = { { 720, 1280, 48, 96, 0, 0 }, { 2400, 1080, 60, 60, 120, 0 }, { 1080, 1200, 100, 60, 0, 0 },
                                    { 1600, 2560, 60, 40, 0, 0 }, { 2160, 2400, 60, 40, 0, 0 } };
    static const int dpis[] = { 320, 420, 280, 320, 420 };
    char s[32];
    for (int i = 0; i < SOUNDS; i++) {
        static const float levels[SOUNDS] = { 0.3f, 0.4f, 0.7f, 0.6f, 0.35f, 0.5f, 0.45f, 0.25f };
        state.level[i] = levels[i];
        state.on[i] = i == BROWN || i == RAIN || i == WIND;
    }
    tap("1H");
    pass(17 * 60);
    shot("dark");
    fake.dark = 0;
    shot("light");
    for (int i = 0; i < 5; i++) {
        fake.dpi = dpis[i];
        size(sizes[i][0], sizes[i][1], sizes[i][2], sizes[i][3], sizes[i][4], sizes[i][5]);
        snprintf(s, sizeof s, "%dx%d", sizes[i][0], sizes[i][1]);
        shot(s);
    }
    fake.dpi = 420;
    upright();
}

int main(int argc, char **argv)
{
    if (argc < 4 || chdir(argv[1])) { fprintf(stderr, "usage: noise_test DIR SANS BOLD\n"); return 2; }
    font_path[0] = argv[2];
    font_path[1] = argv[3];
    upright();
    CHECK(state.on[BROWN] && timers[state.timer].minutes == 60, "not brown for an hour at the first start");
    test_colors();
    test_loudness();
    test_smooth();
    /* a file from another build, and one with nonsense in it */
    file = (struct saved){ .version = STATE, .timer = 77, .level = { NAN, -3, 0.7f, 5, 0.5f, 0.5f, 0.5f, 0.5f }, .on = { [BROWN] = 1 } };
    have_file = 1;
    app_init(&fake);
    for (int i = 0; i < SOUNDS; i++) CHECK(state.level[i] >= 0 && state.level[i] <= 1, "%s at %f", NAME[i], (double)state.level[i]);
    CHECK(state.timer == 0, "timer %d", state.timer);
    state.timer = 3;
    test_night();
    test_player();
    test_mix();
    test_sizes();
    free(screen.px);
    capk_font_free(sans);
    if (bold != sans) capk_font_free(bold);
    if (fails) { printf("noise: %d of %d checks failed\n", fails, checks); return 1; }
    printf("noise: all %d checks passed\n", checks);
    return 0;
}
