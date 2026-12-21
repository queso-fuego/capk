/* Host-side test of apps/recorder under ASan/UBSan: main.c is in here, with sound.c, its threads and
 * runtime/mp4.c as they are; the microphone, the encoder, the decoder and the touches are faked. The
 * encoder's frames hold the samples' numbers, so that what was said is found again in the files.
 *   recorder_test DIR SANS BOLD      its screens go to DIR/NAME.png, its files to DIR/Recordings */
#define TEST "recorder"
#include "check.h"
#define RECORDINGS "Recordings"                     /* in DIR, the test's working directory */
#include "../apps/recorder/main.c"
#include "phone.h"
#include <media/NdkMediaExtractor.h>
#include <pthread.h>

/* ---- threads: their ends run on the main thread, in settle() */
typedef struct { capk_call *work, *done; void *data; pthread_t t; int over; } job;
static job jobs[32];
static int njobs;
static void *run_job(void *p) { job *j = p; j->work(j->data); PUT(&j->over, 1); return NULL; }
int capk_thread(capk_call *work, capk_call *done, void *data)
{
    if (njobs == 32) return -1;
    job *j = &jobs[njobs++];
    *j = (job){ .work = work, .done = done, .data = data };
    return pthread_create(&j->t, NULL, run_job, j) ? -1 : 0;
}
static void settle(void)                            /* until all are over, and what they start in turn */
{
    for (int i = 0; i < njobs; i++) {
        job j = jobs[i];
        pthread_join(j.t, NULL);
        if (j.done) j.done(j.data);
    }
    njobs = 0;
}

/* ---- the microphone and the loudspeaker */
static capk_audio_take *mic;
static capk_audio_fill *speaker;
static int no_mic, granted = 1, asked, behind, focus, toasts, scans, full;
static int odd;                                     /* what the threads asked for was not as it should be */
static double said;                                 /* the number of the next sample; times STEP, it is the sample */
#define STEP (1.f / (1 << 20))
int  capk_audio_record(capk_app *a, int channels, capk_audio_take *take, void *user) { (void)a; (void)channels; (void)user; mic = no_mic ? NULL : take; return no_mic ? -1 : 48000; }
void capk_audio_record_stop(capk_app *a) { (void)a; mic = NULL; }
int  capk_audio_start(capk_app *a, int channels, capk_audio_fill *fill, void *user) { (void)a; (void)channels; (void)user; speaker = fill; return 48000; }
void capk_audio_stop(capk_app *a) { (void)a; speaker = NULL; }
void capk_audio_relaxed(int on) { (void)on; }
int  capk_audio_focus(capk_app *a, int on) { (void)a; focus = on; return 0; }
static void say(int ms, int rate)                   /* a rate of 48000 is what was promised */
{
    float d[480];
    for (int n = ms * (rate / 1000); n > 0; n -= 480) {
        int k = n < 480 ? n : 480;
        for (int i = 0; i < k; i++) d[i] = (float)said * STEP, said += 48000.0 / rate;
        mic(NULL, d, k, 1, rate);
        usleep(200);                                /* faster than the clock, but the ring is not to overflow */
    }
}

/* ---- the encoder: a frame of 1024 samples holds the first one's value; and the decoder */
struct capk_encoder { int fd, n; float first; };
capk_encoder *capk_encode_open(int fd, int rate, int channels, int kbps)
{
    if (rate != 48000 || channels != 1 || kbps < 64) PUT(&odd, 1);
    capk_encoder *e = calloc(1, sizeof *e);
    e->fd = fd;
    return e;
}
int capk_encode_write(capk_encoder *e, const float *in, int frames)
{
    if (GET(&full)) return -1;
    for (int i = 0; i < frames; i++) {
        if (e->n == 0) e->first = in[i];
        if (++e->n < 1024) continue;
        uint8_t f[11] = { 0xff, 0xf1, 1 << 6 | 3 << 2, 1 << 6, 11 >> 3, (11 & 7) << 5 | 0x1f, 0xfc };
        memcpy(f + 7, &e->first, 4);
        if (write(e->fd, f, 11) != 11) return -1;
        e->n = 0;
    }
    return 0;
}
int capk_encode_close(capk_encoder *e) { close(e->fd); free(e); return GET(&full) ? -1 : 0; }

static unsigned be32(const uint8_t *p) { return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]; }
static int64_t read_memo(int fd, float *first, int most)        /* its length in frames of 1024, and their values */
{
    enum { MOST = 1 << 20 };
    uint8_t *d = malloc(MOST);
    int64_t frames = -1;
    ssize_t n = fd < 0 ? 0 : pread(fd, d, MOST, 0);
    if (fd >= 0) close(fd);
    for (ssize_t i = 0; i + 24 < n; i++) {
        if (memcmp(d + i, "mvhd", 4)) continue;
        frames = be32(d + i + 20) / 1024;
        if (be32(d + i + 16) != 48000) PUT(&odd, 1);
        for (int k = 0; k < frames && k < most; k++) memcpy(&first[k], d + 24 + 16 + 4 * k, 4);
        break;
    }
    free(d);
    return frames;
}
struct AMediaExtractor { int64_t frames; };
AMediaExtractor *capk__codec_file(int fd, int64_t *size)
{
    int64_t n = read_memo(fd, NULL, 0);
    *size = 0;
    if (n < 0) return NULL;
    AMediaExtractor *ex = malloc(sizeof *ex);
    ex->frames = n;
    return ex;
}
size_t AMediaExtractor_getTrackCount(AMediaExtractor *ex) { (void)ex; return 1; }
AMediaFormat *AMediaExtractor_getTrackFormat(AMediaExtractor *ex, size_t i) { (void)i; return (AMediaFormat *)ex; }
media_status_t AMediaExtractor_delete(AMediaExtractor *ex) { free(ex); return AMEDIA_OK; }
media_status_t AMediaFormat_delete(AMediaFormat *f) { (void)f; return AMEDIA_OK; }
bool AMediaFormat_getInt64(AMediaFormat *f, const char *key, int64_t *v) { (void)key; *v = ((AMediaExtractor *)f)->frames * 1024 * 1000000 / 48000; return 1; }

struct capk_decoder { int64_t at, all; };           /* its sample k is k * STEP */
capk_decoder *capk_decode_open(int fd, int rate, int channels)
{
    int64_t n = read_memo(fd, NULL, 0);
    if (rate != 48000 || channels != 1) PUT(&odd, 1);
    if (n < 0) return NULL;
    capk_decoder *d = malloc(sizeof *d);
    *d = (capk_decoder){ 0, n * 1024 };
    return d;
}
int capk_decode_read(capk_decoder *d, float *out, int frames)
{
    int n = 0;
    for (; n < frames && d->at < d->all; n++, d->at++) out[n] = (float)d->at * STEP;
    return n;
}
int capk_decode_seek(capk_decoder *d, int64_t ms) { d->at = ms * 48; return 0; }
void capk_decode_close(capk_decoder *d) { free(d); }

/* ---- the rest of the runtime */
static int64_t clock_ns = 5000000000000;
static char noticed[64], shared[PATH];
static int64_t notice_clock;
static capk_call *ticking;
static void (*life)(int resumed);
int capk_record_background(capk_app *a, const capk_notice *n)
{
    (void)a;
    behind = n != NULL;
    notice_clock = n ? n->clock : 0;
    snprintf(noticed, sizeof noticed, "%s", n ? n->title : "");
    return 0;
}
int capk_permission(capk_app *a, const char *name, int ask) { (void)a; if (ask && !strcmp(name, MIC)) asked++; return granted; }
void capk_toast(capk_app *a, const char *text) { (void)a; (void)text; toasts++; }
int capk_media_scan(capk_app *a, const char *path) { (void)a; (void)path; scans++; return 0; }
int capk_share_file(capk_app *a, const char *name) { (void)a; snprintf(shared, sizeof shared, "%s", name); return 0; }
void capk_redraw(capk_app *a) { (void)a; }
void capk_animate(capk_app *a, int on) { (void)a; (void)on; }
void capk_on_lifecycle(void (*fn)(int)) { life = fn; }
int capk_timer_start(capk_timer *t, int ms, capk_call *fn, void *data) { (void)t; (void)ms; (void)data; ticking = fn; return 0; }
void capk_timer_stop(capk_timer *t) { (void)t; ticking = NULL; }
int64_t capk_now_ns(void) { return GET(&clock_ns); }
int64_t capk_boot_ns(void) { return clock_ns; }
void capk_keyboard(capk_app *a, int on, capk_edit *e) { (void)a; (void)on; (void)e; }
int  capk_edit_input(capk_app *a, capk_edit *e, const AInputEvent *ev) { (void)a; (void)e; (void)ev; return 0; }
void capk_edit_select(capk_app *a, capk_edit *e, int from, int to) { (void)a; (void)e; (void)from; (void)to; }
void capk_edit_over(capk_app *a, capk_canvas *c, const capk_edit *e, uint32_t color) { (void)a; (void)c; (void)e; (void)color; }
void capk_edit_draw(capk_app *a, capk_canvas *c, capk_edit *e, uint32_t ink, uint32_t mark, int caret)
{
    (void)mark; (void)caret;
    capk_box b = e->box(a);
    capk_font_text(c, e->font, b.x, b.y, e->px, ink, e->text);
}
static char state[sizeof kept];                     /* what Android keeps over a restart */
static int have_state;
int capk_keep(capk_app *a, void *s, size_t n) { (void)a; if (have_state) memcpy(s, state, n); return have_state; }

int32_t AInputEvent_getSource(const AInputEvent *e) { (void)e; return AINPUT_SOURCE_TOUCHSCREEN; }
float AMotionEvent_getAxisValue(const AInputEvent *e, int32_t axis, size_t i) { (void)e; (void)axis; (void)i; return 0; }
int64_t AMotionEvent_getEventTime(const AInputEvent *e) { (void)e; return clock_ns; }

static void touch(int x, int y)
{
    AInputEvent e = { (float)x, (float)y, AMOTION_EVENT_ACTION_DOWN, 0 };
    app_input(&fake, &e);
    PUT(&clock_ns, clock_ns + 50000000);
    e.action = AMOTION_EVENT_ACTION_UP;
    app_input(&fake, &e);
}
static int shown(const char *want, capk_box *b)
{
    const char *label;
    draw();
    for (int i = 0; capk__ui_drawn(i, b, &label); i++) if (!strcmp(label, want)) return 1;
    return 0;
}
static int press(const char *want)
{
    capk_box b;
    if (!shown(want, &b)) return 0;
    touch(b.x + b.w / 2, b.y + b.h / 2);
    return 1;
}
static void go_back(void)
{
    AInputEvent e = { 0, 0, AKEY_EVENT_ACTION_UP, AKEYCODE_BACK };
    app_input(&fake, &e);
}
static int files(const char *dir)                   /* how many are in it, hidden ones too */
{
    int n = 0;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d)); ) n += strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
    if (d) closedir(d);
    return n;
}

/* ---- the tests */
static float first[4096];
static int64_t memo(void) { char path[PATH]; path_of(path, kept.name); return read_memo(open(path, O_RDONLY), first, 4096); }

static void test_record(void)
{
    CHECK(kept.screen == LIST && !nlist && shown("RECORD", &(capk_box){ 0 }), "it does not start with an empty list");
    shot("empty");
    granted = 0;
    press("RECORD");
    CHECK(!mic && asked == 1, "without the permission it records, or does not ask");
    life(0);
    life(1);
    CHECK(!mic && !rec.on, "denied, it records");
    press("RECORD");
    life(0);
    granted = 1;
    life(1);
    NEED(mic && rec.on && kept.screen == REC && behind && focus, "granted, it does not start");
    say(3000, 48000);
    usleep(100000);
    CHECK(rec_ms() == 3000, "after 3000 ms it shows %lld", (long long)rec_ms());
    tell(&fake);
    CHECK(notice_clock == clock_ns - 3000000000, "its notice's clock is off by %lld ns", (long long)(clock_ns - 3000000000 - notice_clock));
    uint8_t level[512];
    CHECK(rec_levels(level, 512) == 60 && level[59] > level[0], "it has %d levels", rec_levels(level, 512));
    shot("recording");
    size(2400, 1080, 60, 0, 120, 0); shot("recording-wide"); upright();
    go_back();
    CHECK(rec.on, "BACK ends it");
    press("HOLD");
    CHECK(rec.held && !notice_clock && !strcmp(noticed, "The recording is on hold"), "on hold, its notice says %s", noticed);
    double held = said;
    say(1000, 48000);
    shot("held");
    press("GO ON");
    said = held;                                    /* as if nothing had been said */
    say(1000, 48000);
    press("DONE");
    CHECK(!mic && !behind && !focus && rec.ending, "DONE does not end it");
    shot("saving");
    settle();
    NEED(kept.screen == MEMO && !rec.on && length == 187 * 1024 / 48, "it is %lld ms long", (long long)length);
    CHECK(memo() == 187, "it has %lld frames", (long long)memo());     /* 4 s are 187.5 */
    for (int i = 0; i < 187; i++) CHECK(first[i] == (float)(i * 1024) * STEP, "frame %d has another sound", i);
    CHECK(files("private") == 0 && files(DIR_NAME) == 1 && scans, "files are left over");
    CHECK(peaks_done() == PEAKS && peaks[200] > peaks[20], "its waveform is not there");
}

static void test_rates(void)                        /* a headset is plugged in: the microphone has another rate */
{
    go_back();
    said = 0;
    press("RECORD");
    NEED(mic, "it does not start again");
    say(1000, 48000);
    say(2000, 16000);
    say(1000, 44000);
    press("DONE");
    settle();
    CHECK(llabs(length - 3980) < 45, "4 s at three rates are %lld ms", (long long)length);
    int64_t n = memo();
    for (int i = 0; i < n; i++) CHECK(fabsf(first[i] / STEP - (float)(i * 1024)) < 8, "frame %d is off by %.1f samples", i, first[i] / STEP - (float)(i * 1024));
}

static int hear(int ms, int64_t *at)                /* plays so long; how much of it was sound, from where */
{
    float d[480];
    int n = 0;
    *at = -1;
    for (int k = 0; k < ms / 10 && speaker; k++) {
        usleep(300);
        speaker(NULL, d, 480, 1, 48000);
        for (int i = 0; i < 480; i++) if (d[i] != 0) {
            if (*at < 0) *at = (int64_t)(d[i] / STEP) / 48;
            else CHECK(!i || !d[i - 1] || d[i] - d[i - 1] == STEP, "a jump in the sound");
            n++;
        }
    }
    return n / 48;
}
static void test_play(void)
{
    int64_t at;
    capk_box w = lay(&fake).wave;
    press("PLAY");
    NEED(speaker && focus && ticking, "PLAY does not");
    usleep(50000);
    int n = hear(1000, &at);
    CHECK(n > 900 && at == 0, "of a second %d ms were sound, from %lld", n, (long long)at);
    CHECK(llabs(play_ms() - n) < 12, "it is at %lld ms", (long long)play_ms());
    shot("playing");
    touch(w.x + w.w / 2, w.y + w.h / 2);
    CHECK(llabs(play_ms() - length / 2) < 30, "a tap in the middle goes to %lld ms", (long long)play_ms());
    usleep(50000);
    hear(200, &at);
    CHECK(llabs(at - length / 2) < 30, "from there it plays %lld ms", (long long)at);
    press("HOLD");
    CHECK(!speaker && !focus && play_ms() > length / 2, "HOLD does not, or loses the place");
    press("PLAY");
    usleep(50000);
    hear((int)length, &at);
    CHECK(at > length / 2 && !play_on(&fake) && !speaker && !play_ms(), "it goes on from %lld, and does not hold at the end", (long long)at);
    touch(w.x + gap(&fake) + (w.w - 2 * gap(&fake)) / 4, w.y + 5);       /* held, too */
    CHECK(llabs(play_ms() - length / 4) < 30, "held, a tap goes to %lld ms", (long long)play_ms());
    press("PLAY");
    life(0);
    CHECK(!speaker && llabs(kept.ms - length / 4) < 100, "left, it plays on, or loses %lld ms", (long long)kept.ms);
    memcpy(state, &kept, sizeof kept);              /* Android ends it, and starts it again */
    have_state = 1;
    app_init(&fake);
    settle();
    CHECK(kept.screen == MEMO && play_ms() == kept.ms && kept.ms, "the place is not kept");
    have_state = 0;
    life(1);
}

static void test_long(void)                         /* 150 s: of its waveform's parts only a bit is heard */
{
    static float d[48000];
    capk_encoder *e = capk_encode_open(open("long.aac", O_WRONLY | O_CREAT, 0600), 48000, 1, 96);
    for (int i = 0; i < 150; i++) capk_encode_write(e, d, 48000);
    capk_encode_close(e);
    CHECK(!capk_encode_m4a(open("long.aac", O_RDONLY), open("long.m4a", O_WRONLY | O_CREAT, 0600)), "no long file");
    peaks_of("long.m4a");
    settle();
    CHECK(peaks_done() == PEAKS, "%d parts", peaks_done());
    for (int k = 0; k < PEAKS; k++) {
        double last = 7031 * 1024. * k / PEAKS + 8192;          /* the loudest of what is heard there */
        int want = (int)(255 * (1 + 20 * log10(last * STEP) / 54));
        want = want > 255 ? 255 : want;
        CHECK(abs(peaks[k] - want) < 2, "part %d is %d, not %d", k, peaks[k], want);
    }
    peaks_of(NULL);
}

static void test_names(void)
{
    char was[NAME];
    snprintf(was, sizeof was, "%s", kept.name);
    press("RENAME");
    NEED(renaming && shown("SAVE", &(capk_box){ 0 }), "RENAME does not");
    CHECK(!strncmp(typed, was, strlen(typed)) && strlen(typed) == strlen(was) - 4, "it starts with %s", typed);
    shot("rename");
    go_back();
    CHECK(!renaming && kept.screen == MEMO, "BACK does not cancel it");
    press("RENAME");
    snprintf(typed, sizeof typed, "  A/B: 100%% f\xc3\xbcr \xe2\x82\xac 5  ");
    press("SAVE");
    settle();
    CHECK(!strcmp(kept.name, "A-B- 100% f\xc3\xbcr \xe2\x82\xac 5" END) && !renaming && memo() > 0, "it is called %s", kept.name);
    press("RENAME");
    snprintf(typed, sizeof typed, "   ");
    press("SAVE");
    CHECK(!renaming && memo() > 0, "an empty name does something");
    press("SHARE");
    CHECK(strstr(shared, "f\xc3\xbcr"), "it shares %s", shared);
    go_back();
    settle();
    NEED(nlist == 2, "%d memos", nlist);
    int other = !strcmp(list[0].name, kept.name);
    CHECK(list[0].ms > 3000 && list[1].ms > 3000, "their lengths are not there");
    shot("list");
    size(2400, 1080, 60, 0, 120, 0); shot("list-wide"); upright();
    char mine[NAME];
    snprintf(mine, sizeof mine, "%s", kept.name);
    capk_box r = lay(&fake).rows;
    touch(r.x + 50, r.y + other * row_h(&fake) + 20);
    settle();
    NEED(kept.screen == MEMO && strcmp(kept.name, mine), "the other row opens %s", kept.name);
    press("RENAME");
    snprintf(typed, sizeof typed, "%.*s", (int)strlen(mine) - 4, mine);
    toasts = 0;
    press("SAVE");
    CHECK(renaming && toasts == 1 && files(DIR_NAME) == 2, "a name that is taken writes over the other");
    press("CANCEL");
    size(2400, 1080, 60, 0, 120, 0); shot("memo-wide");
    size(1080, 1100, 60, 60, 0, 0); draw();         /* half of a split screen */
    upright();
    press("DELETE");
    press("SHARE");
    CHECK(files(DIR_NAME) == 2 && !sure, "DELETE does not ask");
    press("DELETE");
    press("REALLY?");
    settle();
    CHECK(files(DIR_NAME) == 1 && kept.screen == LIST && nlist == 1, "DELETE does not");
}

static void test_trouble(void)
{
    no_mic = 1;
    toasts = 0;
    press("RECORD");
    CHECK(toasts == 1 && !rec.on && kept.screen == LIST && files("private") == 0, "without a microphone it records");
    no_mic = 0;

    press("RECORD");                                /* the phone is full after a second: what there is is kept */
    NEED(mic, "it does not start");
    say(1000, 48000);
    usleep(100000);
    PUT(&full, 1);
    say(500, 48000);
    usleep(100000);
    ticking(NULL);
    CHECK(rec.ending && !mic && !behind, "with the phone full it goes on");
    settle();
    CHECK(kept.screen == MEMO && memo() == 46, "of a second there are %lld frames", (long long)memo());
    full = 0;

    go_back();                                      /* the app is ended by the phone in a memo's middle */
    press("RECORD");
    say(1000, 48000);
    usleep(100000);
    char name[NAME], stream[PATH + 4], cut[PATH + 8];
    snprintf(name, sizeof name, "%s", rec.name);
    snprintf(stream, sizeof stream, "%s", rec.stream);
    int in = open(stream, O_RDONLY);
    char d[4096];
    ssize_t n = read(in, d, sizeof d);
    close(in);
    press("DONE");
    settle();
    int before = files(DIR_NAME);
    snprintf(cut, sizeof cut, "%s", stream);        /* its stream is still there, cut off, and one with nothing */
    write_file(cut, d, (size_t)n - 5);
    write_file("private/2020-01-01.aac", d, 0);
    int k = 1;                                      /* the one of before may have begun in the same second */
    do snprintf(cut, sizeof cut, DIR_NAME "/%.*s %d" END, (int)strlen(name) - 4, name, ++k); while (!access(cut, F_OK));
    finish_late("private");
    settle();
    CHECK(files(DIR_NAME) == before + 1 && files("private") == 0, "it is not finished");
    CHECK(read_memo(open(cut, O_RDONLY), first, 4096) == 45, "%s, beside the one of that name, does not have what was said", cut);

    fake.activity = NULL;                           /* BACK closed the app, and the recording is over later */
    go_back();
    fake.activity = &activity;
    press("RECORD");
    say(200, 48000);
    fake.resumed = 0;
    rec_finish(&fake);
    fake.activity = NULL;
    settle();
    CHECK(kept.screen == LIST && !rec.on, "without an activity it opens the memo");
    fake.activity = &activity;
    fake.resumed = 1;
}

static void test_sizes(void)                        /* phones, upright and lying, at three densities */
{
    static const int w[][2] = { { 720, 1280 }, { 1080, 2400 }, { 1440, 3120 }, { 1280, 720 }, { 2400, 1080 } };
    for (int dpi = 320; dpi <= 560; dpi += 120)
        for (size_t i = 0; i < sizeof w / sizeof *w; i++) {
            if (w[i][0] * 160 / dpi < 320 || w[i][1] * 160 / dpi < 320) continue;
            fake.dpi = dpi;
            size(w[i][0], w[i][1], 60, 60, 0, 0);
            for (kept.screen = LIST; kept.screen <= MEMO; kept.screen++) draw();
        }
    fake.dpi = 420;
    upright();
    kept.screen = LIST;
}

int main(int argc, char **argv)
{
    if (argc < 4 || chdir(argv[1])) return 2;
    font_path[0] = argv[2];
    font_path[1] = argv[3];
    mkdir("private", 0700);
    activity.internalDataPath = "private";
    fake.resumed = 1;
    fake.theme = fake.dark = 1;
    upright();
    app_init(&fake);
    life(1);
    test_record();
    test_rates();
    test_play();
    test_long();
    test_names();
    test_trouble();
    test_sizes();
    CHECK(!odd, "a codec is asked for another rate, or more channels");
    free(screen.px);
    free(list);
    if (!fails) printf("ok   recorder: %d checks\n", checks);
    return fails != 0;
}
