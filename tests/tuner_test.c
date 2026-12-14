/* Host-side test of apps/tuner's pitch finding under ASan/UBSan: synthetic sound goes in
 * through take(), as AAudio would deliver it, and listen() must name the pitch within a few
 * cents, or none for silence and noise. Runs at 48, 44.1 and 16 kHz (the phone's rate,
 * another common one, and Waydroid's). */
#include "../apps/tuner/main.c"
#include <stdlib.h>

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, \
    __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

/* ---- what main.c calls in the runtime and Android, unused here */
int __android_log_print(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
    return 0;
}
int capk_permission(capk_app *a, const char *name, int ask) { (void)a; (void)name; return ask; }
int capk_audio_record(capk_app *a, int ch, capk_audio_take *t, void *u)
{
    (void)a; (void)ch; (void)t; (void)u;
    return 0;
}
void capk_on_lifecycle(void (*fn)(int resumed)) { (void)fn; }
void capk_set_theme(capk_app *a, int theme) { (void)a; (void)theme; }
void capk_animate(capk_app *a, int on) { (void)a; (void)on; }
int32_t AInputEvent_getType(const AInputEvent *e) { (void)e; return 0; }
int32_t AMotionEvent_getAction(const AInputEvent *e) { (void)e; return 0; }
float AMotionEvent_getX(const AInputEvent *e, size_t i) { (void)e; (void)i; return 0; }
float AMotionEvent_getY(const AInputEvent *e, size_t i) { (void)e; (void)i; return 0; }

enum { SINE, SAW, SQUARE };

/* a second of sound into take(), in bursts of 96 frames */
static void feed(int rate, int wave, double hz, double amp, double noise)
{
    static float buf[96];
    double phase = 0;
    __atomic_store_n(&written, 0, __ATOMIC_RELEASE);
    for (int n = 0; n < rate; n += 96) {
        for (int i = 0; i < 96; i++) {
            double v = wave == SINE ? sin(2 * M_PI * phase)
                     : wave == SAW ? 2 * phase - 1 : phase < 0.5 ? 1 : -1;
            v = amp * v + noise * ((double)rand() / RAND_MAX * 2 - 1);
            buf[i] = (float)v;
            phase += hz / rate;
            phase -= floor(phase);
        }
        take(NULL, buf, 96, 1, rate);
    }
}

static double cents_off(double got, double want) { return 1200 * log2(got / want); }

int main(void)
{
    static const int rates[] = { 48000, 44100, 16000 };
    static const double sines[] = { 55, 82.41, 110, 196, 261.63, 440, 659.26, 1000, 1318.5 };
    srand(1);
    for (int r = 0; r < 3; r++) {
        int rate = rates[r];
        for (size_t i = 0; i < sizeof sines / sizeof *sines; i++) {
            feed(rate, SINE, sines[i], 0.3, 0);
            heard h = listen();
            CHECK(h.hz > 0 && fabs(cents_off(h.hz, sines[i])) < 3,
                  "%d Hz: a sine of %.2f Hz heard as %.2f", rate, sines[i], (double)h.hz);
        }
        /* rich in harmonics: the fundamental, not an overtone */
        static const struct { int wave; double hz; } rich[] = {
            { SAW, 82.41 }, { SAW, 110 }, { SAW, 220 }, { SQUARE, 196 }, { SQUARE, 440 },
        };
        for (size_t i = 0; i < sizeof rich / sizeof *rich; i++) {
            feed(rate, rich[i].wave, rich[i].hz, 0.3, 0);
            heard h = listen();
            CHECK(h.hz > 0 && fabs(cents_off(h.hz, rich[i].hz)) < 5,
                  "%d Hz: a %s of %.2f Hz heard as %.2f", rate,
                  rich[i].wave == SAW ? "sawtooth" : "square", rich[i].hz, (double)h.hz);
        }
        feed(rate, SINE, 440, 0.3, 0.03);
        heard h = listen();
        CHECK(h.hz > 0 && fabs(cents_off(h.hz, 440)) < 5, "%d Hz: 440 Hz in noise heard as %.2f",
              rate, (double)h.hz);
        feed(rate, SINE, 440, 0, 0);
        h = listen();
        CHECK(h.hz == 0 && h.db < -90, "%d Hz: silence heard as %.2f Hz, %.1f dB", rate,
              (double)h.hz, (double)h.db);
        feed(rate, SINE, 440, 0, 0.3);
        h = listen();
        CHECK(h.hz == 0, "%d Hz: noise heard as %.2f Hz", rate, (double)h.hz);
        feed(rate, SINE, 440, 0.5, 0);
        h = listen();
        CHECK(fabs(h.db - 20 * log10(0.5 / sqrt(2))) < 0.5, "%d Hz: a 0.5 sine is %.1f dB", rate,
              (double)h.db);
    }

    float c;
    char name[8];
    int n = note_of(440, &c);
    note_name(name, sizeof name, n);
    CHECK(!strcmp(name, "A4") && fabsf(c) < 0.01f, "440 Hz is %s %+.2f", name, (double)c);
    n = note_of(277.18f, &c);
    note_name(name, sizeof name, n);
    CHECK(!strcmp(name, "C#4") && fabsf(c) < 0.1f, "277.18 Hz is %s %+.2f", name, (double)c);
    n = note_of(1000, &c);
    note_name(name, sizeof name, n);
    CHECK(!strcmp(name, "B5") && fabsf(c - 21.4f) < 0.2f, "1000 Hz is %s %+.2f", name, (double)c);

    if (fails) { printf("tuner: %d of %d checks failed\n", fails, checks); return 1; }
    printf("ok   tuner: %d checks (sines, harmonics, noise, silence, level, note names)\n", checks);
    return 0;
}
