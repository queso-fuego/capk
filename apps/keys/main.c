/* keys: a small polyphonic synthesizer with an on-screen piano (capk_audio_start).
 * Up to 16 notes at once, from fingers and keys; slide a finger across the keys to change its
 * note.
 * With a hardware keyboard: A W S E D F T G Y H U J K O L P play C up to D# one octave higher,
 * Z and X change the octave, 1-4 pick the wave.
 *
 * The main thread owns the touch state; the audio thread owns the oscillators. Between them
 * there are only a few int32 per voice (note, gate, strike count) and the wave, written and
 * read with atomic builtins. A strike count, not just the gate, so a tap shorter than one
 * audio buffer still sounds. */
#include "capk.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define VOICES 16
#define FREE (-1)
#define KEY_OWNER 1000                  /* owner ids: pointer id, or KEY_OWNER + keycode */

/* ---- shared with the audio thread */
typedef struct { int32_t note, gate, strikes; } voice_ctl;
static voice_ctl ctl[VOICES];
static int32_t wave_ctl;

/* ---- main thread */
enum { SINE, TRIANGLE, SQUARE, SAW, NWAVES };
static const char *wave_names[NWAVES] = {"SINE", "TRI", "SQUARE", "SAW"};
/* about even loudness: square and saw have strong upper harmonics, which the ear (and a phone
   speaker) favours; a sine has none */
static const float wave_gain[NWAVES] = {0.45f, 0.45f, 0.2f, 0.25f};
static int owner[VOICES], held_note[VOICES];
static struct { int wave, octave; } kept = { TRIANGLE, 3 };  /* survives a restart: capk_keep */
static int rate;                        /* lowest key: C(octave) = MIDI 12 * (octave + 1) */

/* ------------------------------------------------------------------ audio thread */

enum { IDLE, ATTACK, DECAY, RELEASE };
typedef struct { float phase, env; int32_t strikes; int stage, hold; } voice_dsp;
static voice_dsp dsp[VOICES];

/* PolyBLEP: removes most of the aliasing from the jumps in saw and square waves */
static float blep(float t, float dt)
{
    if (t < dt) { t /= dt; return t + t - t * t - 1; }
    if (t > 1 - dt) { t = (t - 1) / dt; return t * t + t + t + 1; }
    return 0;
}

static float osc(int w, float t, float dt)
{
    switch (w) {
    case SINE:     return sinf(6.2831853f * t);
    case TRIANGLE: return 4 * fabsf(t - 0.5f) - 1;
    case SQUARE: {
        float t2 = t + 0.5f >= 1 ? t - 0.5f : t + 0.5f;
        return (t < 0.5f ? 1.0f : -1.0f) + blep(t, dt) - blep(t2, dt);
    }
    default:       return 2 * t - 1 - blep(t, dt);
    }
}

static void fill(void *user, float *out, int frames, int channels, int sr)
{
    (void)user;
    const float attack = 1 / (0.004f * sr);                 /* linear, 4 ms */
    const float decay = expf(-1 / (0.5f * sr)), sustain = 0.55f;
    const float release = expf(-1 / (0.12f * sr));
    int w = GET(&wave_ctl);
    float gain = wave_gain[w];
    memset(out, 0, sizeof *out * (size_t)frames * (size_t)channels);
    for (int v = 0; v < VOICES; v++) {
        voice_dsp *d = &dsp[v];
        int32_t strikes = GET(&ctl[v].strikes);
        int gate = GET(&ctl[v].gate), note = GET(&ctl[v].note);
        if (strikes != d->strikes) {            /* a new press: attack from the current level */
            d->strikes = strikes;
            d->stage = ATTACK;
            d->hold = sr / 40;                  /* sound for at least 25 ms */
        }
        if (d->stage == IDLE) continue;
        float dt = 440 * powf(2, (float)(note - 69) / 12) / (float)sr;
        if (dt > 0.45f) dt = 0.45f;
        for (int i = 0; i < frames; i++) {
            if (d->hold > 0) d->hold--;
            else if (!gate && d->stage != RELEASE) d->stage = RELEASE;
            if (d->stage == ATTACK) {
                d->env += attack;
                if (d->env >= 1) { d->env = 1; d->stage = DECAY; }
            } else if (d->stage == DECAY) {
                d->env = sustain + (d->env - sustain) * decay;
            } else {
                d->env *= release;
                if (d->env < 1e-3f) { d->env = 0; d->stage = IDLE; break; }
            }
            out[i * channels] += gain * d->env * osc(w, d->phase, dt);
            d->phase += dt;
            if (d->phase >= 1) d->phase -= 1;
        }
    }
    for (int i = 0; i < frames; i++) {          /* soft clip the mix, copy to every channel */
        float y = tanhf(out[i * channels]);
        for (int c = 0; c < channels; c++) out[i * channels + c] = y;
    }
}

/* ------------------------------------------------------------------ voices (main thread) */

static int voice_of(int who)
{
    for (int v = 0; v < VOICES; v++) if (owner[v] == who) return v;
    return -1;
}

static void release_voice(int who);

static void press(int who, int note)
{
    release_voice(who);                              /* a lost UP must not leave it stuck */
    int v = voice_of(FREE);
    if (v < 0 || note < 0 || note > 127) return;     /* all voices busy: ignore */
    owner[v] = who;
    held_note[v] = note;
    PUT(&ctl[v].note, note);
    PUT(&ctl[v].gate, 1);
    PUT(&ctl[v].strikes, ctl[v].strikes + 1);         /* only this thread writes it */
}

static void slide(int who, int note)
{
    int v = voice_of(who);
    if (v < 0 || note < 0 || note == held_note[v]) return;
    held_note[v] = note;
    PUT(&ctl[v].note, note);
}

static void release_voice(int who)
{
    int v = voice_of(who);
    if (v < 0) return;
    owner[v] = FREE;
    PUT(&ctl[v].gate, 0);
}

static void release_touches(void)
{
    for (int v = 0; v < VOICES; v++)
        if (owner[v] != FREE && owner[v] < KEY_OWNER) release_voice(owner[v]);
}

static int is_held(int note)
{
    for (int v = 0; v < VOICES; v++) if (owner[v] != FREE && held_note[v] == note) return 1;
    return 0;
}

void app_init(capk_app *a)
{
    if (capk_keep(a, &kept, sizeof kept)
        && (kept.wave < 0 || kept.wave >= NWAVES || kept.octave < 1 || kept.octave > 6)) {
        kept.wave = TRIANGLE;
        kept.octave = 3;
    }
    for (int v = 0; v < VOICES; v++) { owner[v] = FREE; PUT(&ctl[v].gate, 0); }
    PUT(&wave_ctl, kept.wave);
    rate = capk_audio_start(a, 2, fill, NULL);
    LOGI("keys: audio %s", rate > 0 ? "on" : "unavailable");
}

/* ------------------------------------------------------------------ layout */

enum { HIT_NONE = -1, HIT_OCT_DOWN = 200, HIT_OCT_UP, HIT_THEME, HIT_WAVE };  /* < 200: a note */

static int margin(capk_app *a) { return capk_dp(a, 6); }
static int row_h(capk_app *a) { return capk_dp(a, 44); }
static int scale(capk_app *a) { return capk_dp(a, 3); }
static int status_y(capk_app *a) { return a->safe_top + margin(a); }
static int row1_y(capk_app *a) { return status_y(a) + 7 * scale(a) + 2 * margin(a); }
static int row2_y(capk_app *a) { return row1_y(a) + row_h(a) + margin(a); }
static int kb_bottom(capk_app *a) { return a->height - a->safe_bottom; }
static int nwhite(capk_app *a);
/* keys at most 6.5 times as tall as wide (about a real piano), at the bottom */
static int kb_top(capk_app *a)
{
    int below_bar = row2_y(a) + row_h(a) + 2 * margin(a);
    int tall = kb_bottom(a) - a->width / nwhite(a) * 13 / 2;
    return tall > below_bar ? tall : below_bar;
}

static capk_box cell(capk_app *a, int y, int i, int n)
{
    capk_box s = capk_safe(a);
    int m = margin(a);
    capk_box row = { s.x + m, y, s.w - 2 * m, row_h(a) };
    return capk_cell(row, i, n, m);
}
static capk_box wave_box(capk_app *a, int i) { return cell(a, row1_y(a), i, NWAVES); }
/* the second row: 0 octave down, 1 the octave, 2 up, 3 the theme */
static capk_box oct_box(capk_app *a, int i) { return cell(a, row2_y(a), i, 4); }

/* white keys: about 56dp wide, 7 to 21 of them */
static int nwhite(capk_app *a)
{
    int n = a->width * 160 / (a->dpi * 56);
    return n < 7 ? 7 : n > 21 ? 21 : n;
}
static int white_x(capk_app *a, int i) { return i * a->width / nwhite(a); }
static int white_note(int i)
{
    static const int off[7] = {0, 2, 4, 5, 7, 9, 11};
    return 12 * (kept.octave + 1) + 12 * (i / 7) + off[i % 7];
}
static int has_black(capk_app *a, int i)      /* a black key between white keys i and i+1 */
{
    int k = i % 7;
    return i + 1 < nwhite(a) && k != 2 && k != 6;
}
static capk_box black_box(capk_app *a, int i)
{
    int ww = a->width / nwhite(a), bw = ww * 6 / 10;
    capk_box b = { white_x(a, i + 1) - bw / 2, kb_top(a), bw, (kb_bottom(a) - kb_top(a)) * 62 / 100 };
    return b;
}

static int hit(capk_app *a, int x, int y)
{
    if (y >= kb_top(a)) {
        if (y >= kb_bottom(a)) return HIT_NONE;
        for (int i = 0; i < nwhite(a); i++)
            if (has_black(a, i) && capk_inside(black_box(a, i), x, y)) return white_note(i) + 1;
        int i = x * nwhite(a) / (a->width > 0 ? a->width : 1);
        return i >= 0 && i < nwhite(a) ? white_note(i) : HIT_NONE;
    }
    for (int i = 0; i < NWAVES; i++) if (capk_inside(wave_box(a, i), x, y)) return HIT_WAVE + i;
    if (capk_inside(oct_box(a, 0), x, y)) return HIT_OCT_DOWN;
    if (capk_inside(oct_box(a, 2), x, y)) return HIT_OCT_UP;
    if (capk_inside(oct_box(a, 3), x, y)) return HIT_THEME;
    return HIT_NONE;
}

static void set_octave(int o) { if (o >= 1 && o <= 6) kept.octave = o; }
static void set_wave(int w) { kept.wave = w; PUT(&wave_ctl, w); }

/* ------------------------------------------------------------------ draw */

/* the colors, light and dark */
typedef struct {
    uint32_t bg, fg, button, on, on_fg, status, white, held, label, black;
} palette;
static const palette light = {
    RGB(226, 229, 236), RGB(30, 34, 44), RGB(206, 211, 222), RGB(70, 130, 220),
    RGB(255, 255, 255), RGB(100, 110, 130), RGB(255, 255, 255), RGB(150, 190, 250),
    RGB(140, 140, 150), RGB(30, 30, 36),
};
static const palette dark = {
    RGB(26, 28, 34), RGB(235, 238, 245), RGB(52, 56, 66), RGB(70, 130, 220),
    RGB(235, 238, 245), RGB(150, 160, 180), RGB(245, 245, 240), RGB(150, 190, 250),
    RGB(140, 140, 150), RGB(20, 20, 24),
};

static void name_note(char *s, size_t n, int note)       /* for a screen reader */
{
    static const char *const names[] = { "C", "C sharp", "D", "D sharp", "E", "F", "F sharp", "G", "G sharp", "A", "A sharp", "B" };
    snprintf(s, n, "%s %d", names[note % 12], note / 12 - 1);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    int s = scale(a), m = margin(a);
    capk_clear(c, p->bg);
    char line[64];
    if (rate > 0) snprintf(line, sizeof line, "KEYS   %d HZ", rate);
    else snprintf(line, sizeof line, "KEYS   NO AUDIO OUTPUT");
    capk_text(c, capk_safe(a).x + m, status_y(a), s, rate > 0 ? p->status : RGB(230, 90, 80), line);

    for (int i = 0; i < NWAVES; i++) {
        int on = i == kept.wave;
        capk_button(c, wave_box(a, i), s, on ? p->on : p->button, on ? p->on_fg : p->fg,
                    wave_names[i]);
        capk_access_is(on ? CAPK_CHOSEN : 0, NULL);
    }
    capk_button(c, oct_box(a, 0), s, p->button, p->fg, "OCT -");
    capk_access_is(0, "An octave lower");
    capk_button(c, oct_box(a, 2), s, p->button, p->fg, "OCT +");
    capk_access_is(0, "An octave higher");
    snprintf(line, sizeof line, "C%d", kept.octave);
    capk_text_center(c, oct_box(a, 1), s, p->fg, line);
    capk_theme_button(c, a, oct_box(a, 3), s, p->button, p->fg);

    /* the selected wave, two periods, in the space above the keys (if there is any) */
    int y0 = row2_y(a) + row_h(a) + 2 * m, y1 = kb_top(a) - 2 * m;
    if (y1 - y0 > capk_dp(a, 60)) {
        int mid_y = (y0 + y1) / 2, amp = (y1 - y0) * 3 / 10, w = c->w - 4 * m, px = 0, py = 0;
        int thick = capk_dp(a, 3);
        for (int i = 0; i <= w; i += 2) {
            float t = (float)i * 2 / (float)w;
            int x = 2 * m + i, y = mid_y - (int)(amp * osc(kept.wave, t - (int)t, 2.0f / (float)w));
            if (i) capk_line(c, px, py, x, y, thick, p->on);
            px = x;
            py = y;
        }
    }

    int top = kb_top(a), bottom = kb_bottom(a), gap = capk_dp(a, 2);
    int ls = s > 1 ? s - 1 : 1;
    for (int i = 0; i < nwhite(a); i++) {
        int x0 = white_x(a, i), x1 = white_x(a, i + 1), note = white_note(i);
        capk_rect(c, x0 + gap / 2, top, x1 - x0 - gap, bottom - top,
                  is_held(note) ? p->held : p->white);
        if (note % 12 == 0) {                   /* label each C */
            snprintf(line, sizeof line, "C%d", note / 12 - 1);
            capk_text(c, x0 + (x1 - x0 - capk_text_width(ls, line)) / 2, bottom - 7 * ls - m, ls,
                      p->label, line);
        }
        name_note(line, sizeof line, note);     /* where no black key is */
        capk_box low = { x0, bottom - (bottom - top) * 38 / 100, x1 - x0, (bottom - top) * 38 / 100 };
        capk_access(c, low, CAPK_BUTTON, line);
    }
    for (int i = 0; i < nwhite(a); i++) {
        if (!has_black(a, i)) continue;
        capk_box b = black_box(a, i);
        capk_rect(c, b.x, b.y, b.w, b.h, is_held(white_note(i) + 1) ? p->on : p->black);
        name_note(line, sizeof line, white_note(i) + 1);
        capk_access(c, b, CAPK_BUTTON, line);
    }
}

/* ------------------------------------------------------------------ input */

static int motion(capk_app *a, const AInputEvent *e)
{
    int32_t action = AMotionEvent_getAction(e);
    size_t idx = (size_t)(action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK)
                 >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    int id = AMotionEvent_getPointerId(e, idx);
    switch (action & AMOTION_EVENT_ACTION_MASK) {
    case AMOTION_EVENT_ACTION_DOWN:              /* first finger: no other touch is down */
        release_touches();
        /* fall through */
    case AMOTION_EVENT_ACTION_POINTER_DOWN: {
        int h = hit(a, (int)AMotionEvent_getX(e, idx), (int)AMotionEvent_getY(e, idx));
        if (h >= HIT_WAVE) set_wave(h - HIT_WAVE);
        else if (h == HIT_OCT_DOWN) set_octave(kept.octave - 1);
        else if (h == HIT_OCT_UP) set_octave(kept.octave + 1);
        else if (h == HIT_THEME) capk_set_theme(a, a->theme + 1);
        else if (h != HIT_NONE) press(id, h);
        break;
    }
    case AMOTION_EVENT_ACTION_MOVE:
        for (size_t p = 0; p < AMotionEvent_getPointerCount(e); p++) {
            int h = hit(a, (int)AMotionEvent_getX(e, p), (int)AMotionEvent_getY(e, p));
            if (h >= 0 && h < HIT_OCT_DOWN) slide(AMotionEvent_getPointerId(e, p), h);
        }
        break;
    case AMOTION_EVENT_ACTION_UP:
    case AMOTION_EVENT_ACTION_POINTER_UP:
        release_voice(id);
        break;
    case AMOTION_EVENT_ACTION_CANCEL:
        release_touches();
        break;
    default:
        return 0;
    }
    return 1;
}

static int key(const AInputEvent *e)
{
    static const char piano[] = "awsedftgyhujkolp";   /* C, C#, D, ... D# an octave up */
    int code = AKeyEvent_getKeyCode(e), down = AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN;
    if (code < AKEYCODE_A || code > AKEYCODE_A + 25) {
        if (code < AKEYCODE_0 + 1 || code > AKEYCODE_0 + NWAVES) return 0;
        if (down) set_wave(code - AKEYCODE_0 - 1);
        return 1;
    }
    char ch = (char)('a' + code - AKEYCODE_A);
    if (ch == 'z' || ch == 'x') {
        if (down && !AKeyEvent_getRepeatCount(e)) set_octave(kept.octave + (ch == 'x' ? 1 : -1));
        return 1;
    }
    const char *p = strchr(piano, ch);
    if (!p) return 0;
    if (!down) release_voice(KEY_OWNER + code);
    else if (!AKeyEvent_getRepeatCount(e))
        press(KEY_OWNER + code, white_note(0) + (int)(p - piano));
    return 1;
}

int app_input(capk_app *a, const AInputEvent *e)
{
    int type = AInputEvent_getType(e);
    int handled = type == AINPUT_EVENT_TYPE_MOTION ? motion(a, e)
                : type == AINPUT_EVENT_TYPE_KEY ? key(e) : 0;
    if (handled) capk_redraw(a);
    return handled;
}
