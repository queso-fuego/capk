/* maze: lean the phone to roll a glass marble through a wooden maze, past the holes, into the green cup.
 *
 * However the phone is held when a game starts is level: a tap pauses, and the next one goes on from
 * how it is held then. A finger that moves over the board leans it too, instead of the phone, and so
 * do the arrow keys: Waydroid has no sensor. world.c has the levels and the marble, scene.c draws
 * them with the GPU, sounds.c makes the sounds; app_draw lays the bar and the messages over it. */
#include "scene.h"
#include "sounds.h"
#include <android/keycodes.h>
#include <android/window.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum { READY, PLAYING, PAUSED, WON };
#define KEPT 1
static struct {                         /* survives a restart: see capk_keep */
    int version, level, phase, falls;
    float secs;                         /* played so far */
    marble b;
} kept;

#define SCORES 1
static struct scores {                  /* the file maze.scores */
    int version, open, quiet;           /* open: the highest level one may play */
    float best[LEVELS + 1];             /* seconds, by level; 0: not solved yet */
} scores = { .version = SCORES, .open = 1 };

static capk_app *app;
static capk_font *sans, *bold;
static maze m;
static int gl_ok, have_sensor, new_best;
static float enter, won;                /* see view in scene.h */
static float behind;                    /* seconds that marble_step has still to do */
static float lean_x, lean_y;            /* the board's, in radians */
static int64_t buzzed;                  /* when the phone last did */

#define MOST 0.32f                      /* as far as the board leans */

/* ------------------------------------------------------------------ leaning */

static float held_x, held_y;            /* how the phone is held, in radians: to the right, and away */
static float level_x, level_y;          /* and how it was held when the game started */
static int heard;                       /* the sensor has said something since it was turned on */

static float half_turn(float a)         /* the same angle within half a turn either way */
{
    while (a > 3.1415927f) a -= 6.2831853f;
    while (a < -3.1415927f) a += 6.2831853f;
    return a;
}

static void on_accel(capk_app *a, const ASensorEvent *e)
{
    /* what it measures points up, in the device's axes; right and top are the screen's */
    float x = e->u.vector.x, y = e->u.vector.y, z = e->u.vector.z, right, top;
    static int64_t asked;
    static int turned;
    int64_t now = capk_now_ns();
    if (!heard || now - asked > 500000000) { asked = now; turned = capk_rotation(a); }
    switch (turned) {
    case 90:  right = -y; top = x; break;
    case 180: right = -x; top = -y; break;
    case 270: right = y; top = -x; break;
    default:  right = x; top = y;
    }
    float g = sqrtf(x * x + y * y + z * z);
    if (g < 1) return;                                      /* thrown */
    float to_x = asinf(-right / g), to_y = atan2f(-top, z), k = heard ? 0.3f : 1;
    held_x += k * (to_x - held_x);
    held_y = half_turn(held_y + k * half_turn(to_y - held_y));
    heard = 1;
}

static int finger = -1, moved;          /* the pointer on the board; it has gone far enough to lean it */
static float down_x, down_y, at_x, at_y;
static int keys;                        /* bits 1 << RIGHT... */

static void wanted(float *x, float *y)
{
    if (finger >= 0 && moved) {
        float full = (float)capk_dp(app, 90);
        *x = (at_x - down_x) / full * MOST;
        *y = (down_y - at_y) / full * MOST;
    } else if (keys) {
        *x = 0.17f * (float)((keys >> RIGHT & 1) - (keys >> LEFT & 1));
        *y = 0.17f * (float)((keys >> UP & 1) - (keys >> DOWN & 1));
    } else if (have_sensor && heard) {
        *x = held_x - level_x;
        *y = half_turn(held_y - level_y);
    } else *x = *y = 0;
    float far = hypotf(*x, *y);
    if (far > MOST) { *x *= MOST / far; *y *= MOST / far; }
}

/* ------------------------------------------------------------------ the game */

static void save_scores(void)
{
    if (capk_save(app, "maze.scores", &scores, sizeof scores)) LOGE("maze: cannot save the scores");
}

static void set_phase(int phase)
{
    kept.phase = phase;
    sounds_roll(0);
    if (app->activity)                                      /* nobody touches the screen for minutes */
        ANativeActivity_setWindowFlags(app->activity, phase == PLAYING ? AWINDOW_FLAG_KEEP_SCREEN_ON : 0,
                                       phase == PLAYING ? 0 : AWINDOW_FLAG_KEEP_SCREEN_ON);
    if (gl_ok) capk_animate(app, 1);                        /* until nothing moves: see update */
    capk_redraw(app);
}

static void go_level(int level)
{
    kept.level = level;
    kept.secs = 0;
    kept.falls = 0;
    maze_make(&m, level);
    marble_start(&m, &kept.b);
    enter = 0;
    won = -1;
    uint8_t way[MAX_W * MAX_H];
    LOGI("maze: level %d, %dx%d, %d holes, %d cells to go", level, m.w, m.h, m.holes, maze_way(&m, way));
    set_phase(READY);
}

static void play(void)
{
    level_x = held_x;
    level_y = held_y;
    behind = 0;
    kept.b.hit = 0;
    set_phase(PLAYING);
    LOGI("maze: playing level %d", kept.level);
}

static void hold(void)
{
    if (kept.phase != PLAYING) return;
    set_phase(PAUSED);
    LOGI("maze: paused at %.2f %.2f after %.1f s, %d falls", (double)kept.b.x, (double)kept.b.y, (double)kept.secs, kept.falls);
}

static void solved(void)
{
    float *best = &scores.best[kept.level];
    new_best = *best > 0 && kept.secs < *best;
    if (!(*best > 0) || kept.secs < *best) *best = kept.secs;
    if (scores.open == kept.level && kept.level < LEVELS) scores.open++;
    save_scores();
    won = 0;
    sounds_play(WIN, 1);
    capk_vibrate(app, 60);
    LOGI("maze: solved level %d in %.2f s, %d falls", kept.level, (double)kept.secs, kept.falls);
    set_phase(WON);
}

static void again(void) { go_level(kept.level); play(); }

static void tapped(void)                                    /* on the board */
{
    if (kept.phase == PLAYING) { hold(); return; }
    if (kept.phase == WON) go_level(kept.level < LEVELS ? kept.level + 1 : 1);
    play();
}

/* knocks: the harder, the louder and longer */
static void feel(float hit)
{
    if (hit < 0.9f) return;
    float strength = hit > 8 ? 1 : hit / 8;
    sounds_play(KNOCK, strength);
    int64_t now = capk_now_ns();
    if (hit < 1.8f || (now - buzzed < 70000000 && now >= buzzed)) return;
    buzzed = now;
    capk_vibrate(app, 4 + (int)(strength * 22));
}

static void roll_on(float dt)
{
    marble *b = &kept.b;
    int was = (int)kept.secs;
    kept.secs += dt;
    if (was != (int)kept.secs) capk_redraw(app);            /* the clock */
    for (behind += dt; behind >= STEP; behind -= STEP) {
        int state = b->state;
        marble_step(&m, b, lean_x, lean_y);
        if (b->state != state && b->state == FALLING) {
            kept.falls++;
            LOGI("maze: fell into the hole at %d %d", b->cx, b->cy);
            sounds_play(DROP, 1);
            capk_vibrate(app, 90);
            capk_redraw(app);
        }
        if (b->state == HOME) { solved(); return; }
        if (b->state == FALLING && b->since > 0.8f) marble_start(&m, b);
    }
    feel(b->hit);
    b->hit = 0;
    sounds_roll(b->state == ROLLING ? hypotf(b->vx, b->vy) : 0);
}

/* what moves, on by dt; nothing is drawn any more once nothing does */
static void update(float dt)
{
    float x = 0, y = 0, k = 1 - expf(-18 * dt);
    if (kept.phase == PLAYING) {
        if (enter < 1) { level_x = held_x; level_y = held_y; }      /* level is how it is held when it is there */
        else wanted(&x, &y);
    }
    lean_x += (x - lean_x) * k;
    lean_y += (y - lean_y) * k;
    if (enter < 1) enter += dt / 0.7f;
    else if (kept.phase == PLAYING) roll_on(dt);
    else if (kept.phase == WON) {
        won += dt;
        for (behind += dt; behind >= STEP && kept.b.since < 3; behind -= STEP) marble_step(&m, &kept.b, 0, 0);
    }
    if (kept.phase != PLAYING && enter >= 1 && !(won >= 0 && won < 3) && hypotf(lean_x, lean_y) < 0.0005f) {
        lean_x = lean_y = 0;
        capk_animate(app, 0);
    }
}

/* ------------------------------------------------------------------ layout */

enum { PREV, AGAIN, NEXT, SOUND, THEME, KEYS };

static int scale(const capk_app *a) { return capk_dp(a, 2.5f); }
static int bar_h(const capk_app *a) { return capk_dp(a, 108); }

static capk_box key(const capk_app *a, int i)               /* the bar's second row */
{
    capk_box s = capk_safe(a);
    int m8 = capk_dp(a, 8), h = capk_dp(a, 40), w = s.w - 2 * m8, most = capk_dp(a, 520);
    if (w > most) w = most;
    return capk_cell((capk_box){ s.x + (s.w - w) / 2, s.y + bar_h(a) - h - m8, w, h }, i, KEYS, capk_dp(a, 6));
}

static capk_box room(const capk_app *a)                     /* the board's */
{
    capk_box s = capk_safe(a);
    s.y += bar_h(a);
    s.h -= bar_h(a);
    return s;
}

/* ------------------------------------------------------------------ draw */

typedef struct { uint32_t bar, ink, dim, key, off, panel, good; } palette;
static const palette light = {
    RGB(250, 248, 244), RGB(52, 38, 28), RGB(128, 110, 96), RGB(228, 218, 205), RGB(190, 178, 165),
    RGB(250, 248, 244), RGB(20, 128, 66),
};
static const palette dark = {
    RGB(18, 18, 21), RGB(238, 230, 220), RGB(158, 148, 138), RGB(52, 48, 46), RGB(96, 90, 86),
    RGB(30, 29, 32), RGB(96, 214, 140),
};

static void scene(capk_app *a, int fresh)
{
    if (fresh) { LOGI("maze: new GL context"); scene_fresh(); }
    if (a->animating) update(a->dt);
    view v = { &m, &kept.b, lean_x, lean_y, enter, won, room(a) };
    if (scene_draw(a, &v) && gl_ok) {
        gl_ok = 0;
        LOGE("maze: this GPU cannot draw it");
        hold();
        capk_redraw(a);
    }
    static int64_t since;                                   /* how fast it draws, once per process: for tests */
    static int frames, told;
    if (kept.phase != PLAYING || told) { since = 0; return; }
    if (!since) { since = a->frame_ns; frames = 0; return; }
    frames++;
    if (a->frame_ns - since < 2000000000) return;
    told = 1;
    LOGI("maze: %.0f fps, %dx%d", frames * 1e9 / (double)(a->frame_ns - since), a->width, a->height);
}

static void say_time(char *d, size_t n, float secs, int parts)
{
    int s = (int)secs, c = (int)((secs - (float)s) * 100);
    if (parts) snprintf(d, n, "%d:%02d.%02d", s / 60, s % 60, c);
    else snprintf(d, n, "%d:%02d", s / 60, s % 60);
}

static void centered(capk_canvas *c, capk_font *f, capk_box b, int y, int px, uint32_t color, const char *s)
{
    int w = capk_font_width(f, px, s);
    if (w > b.w) { px = px * b.w / w; w = capk_font_width(f, px, s); }
    capk_font_text(c, f, b.x + (b.w - w) / 2, y, px, color, s);
}

static void message(capk_app *a, capk_canvas *c, const palette *p, uint32_t color, const char *title,
                    const char *line, const char *then)
{
    int big = capk_dp(a, 26), small = capk_dp(a, 15), pad = capk_dp(a, 16);
    capk_box r = room(a), b;
    b.w = r.w - 4 * pad < capk_dp(a, 340) ? r.w - 4 * pad : capk_dp(a, 340);
    b.h = 2 * pad + capk_font_line(bold, big) + 2 * capk_font_line(sans, small) + capk_dp(a, 6);
    b.x = r.x + (r.w - b.w) / 2;
    b.y = r.y + (r.h - b.h) / 2;
    capk_rect(c, b.x, b.y, b.w, b.h, p->panel);
    capk_rect(c, b.x, b.y, b.w, capk_dp(a, 3), color);
    capk_box in = capk_inset(b, pad);
    centered(c, bold, in, in.y, big, color, title);
    centered(c, sans, in, in.y + capk_font_line(bold, big) + capk_dp(a, 2), small, p->ink, line);
    centered(c, sans, in, b.y + b.h - pad - capk_font_line(sans, small), small, p->dim, then);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    int s = scale(a), big = capk_dp(a, 22), small = capk_dp(a, 14), m12 = capk_dp(a, 12);
    capk_box safe = capk_safe(a);
    char text[64], time[32];
    if (!gl_ok) capk_clear(c, p->bar);
    capk_rect(c, 0, 0, c->w, safe.y + bar_h(a), p->bar);

    int y = safe.y + capk_dp(a, 4), y2 = y + capk_font_line(bold, big), right = safe.x + safe.w - m12;
    snprintf(text, sizeof text, "Level %d", kept.level);
    capk_font_text(c, bold, safe.x + m12, y, big, p->ink, text);
    say_time(time, sizeof time, kept.secs, kept.phase == WON);
    capk_font_text(c, bold, right - capk_font_width(bold, big, time), y, big, p->ink, time);
    if (kept.falls) snprintf(text, sizeof text, "%d %s", kept.falls, kept.falls == 1 ? "fall" : "falls");
    else if (m.holes) snprintf(text, sizeof text, "%d %s", m.holes, m.holes == 1 ? "hole" : "holes");
    else snprintf(text, sizeof text, "no holes");
    capk_font_text(c, sans, safe.x + m12, y2, small, p->dim, text);
    if (scores.best[kept.level] > 0) {
        say_time(time, sizeof time, scores.best[kept.level], 1);
        snprintf(text, sizeof text, "best %s", time);
        capk_font_text(c, sans, right - capk_font_width(sans, small, text), y2, small, p->dim, text);
    }
    static const char *const labels[] = { "PREV", "AGAIN", "NEXT" };
    for (int i = 0; i < 3; i++) {
        int on = i == PREV ? kept.level > 1 : i == NEXT ? kept.level < scores.open : 1;
        capk_button_fit(c, a, key(a, i), s, p->key, on ? p->ink : p->off, labels[i]);
    }
    capk_button_fit(c, a, key(a, SOUND), s, p->key, p->ink, scores.quiet ? "QUIET" : "SOUND");
    capk_theme_button(c, a, key(a, THEME), s, p->key, p->ink);

    if (!gl_ok) {
        capk_font_wrap(c, sans, capk_inset(room(a), m12), small, p->ink,
                       "This phone's GPU cannot draw the maze: it takes OpenGL ES 3.", NULL, NULL);
        return;
    }
    if (kept.phase == READY)
        message(a, c, p, p->ink, "Tap to start", have_sensor ? "Lean the phone to roll the marble" : "Move a finger to lean the board",
                have_sensor ? "How you hold it now is level" : "or use the arrow keys");
    else if (kept.phase == PAUSED)
        message(a, c, p, p->ink, "Paused", "Tap to go on", have_sensor ? "How you hold the phone then is level" : "");
    else if (kept.phase == WON) {
        char line[96], falls[32] = "without a fall";
        if (kept.falls) snprintf(falls, sizeof falls, "%d %s", kept.falls, kept.falls == 1 ? "fall" : "falls");
        say_time(time, sizeof time, kept.secs, 1);
        snprintf(line, sizeof line, "%s%s, %s", time, new_best ? ", your best yet" : "", falls);
        if (kept.level < LEVELS) snprintf(text, sizeof text, "Tap for level %d", kept.level + 1);
        else snprintf(text, sizeof text, "That was the last one. Tap for the first");
        message(a, c, p, p->good, "Solved!", line, text);
    }
}

/* ------------------------------------------------------------------ input */

static void press(capk_app *a, int i)
{
    if (i == PREV && kept.level > 1) go_level(kept.level - 1);
    if (i == NEXT && kept.level < scores.open) go_level(kept.level + 1);
    if (i == AGAIN) again();
    if (i == THEME) capk_set_theme(a, a->theme + 1);
    if (i != SOUND) return;
    scores.quiet = !scores.quiet;
    sounds_on(!scores.quiet);
    sounds_play(KNOCK, 0.7f);
    save_scores();
    LOGI("maze: %s", scores.quiet ? "quiet" : "with sound");
    capk_redraw(a);
}

static int on_key(const AInputEvent *e)
{
    int k = AKeyEvent_getKeyCode(e), down = AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN, side = -1;
    switch (k) {
    case AKEYCODE_DPAD_RIGHT: side = RIGHT; break;
    case AKEYCODE_DPAD_UP: side = UP; break;
    case AKEYCODE_DPAD_LEFT: side = LEFT; break;
    case AKEYCODE_DPAD_DOWN: side = DOWN; break;
    case AKEYCODE_SPACE: case AKEYCODE_ENTER:
        if (down && !AKeyEvent_getRepeatCount(e)) tapped();
        return 1;
    default: return 0;
    }
    keys = down ? keys | 1 << side : keys & ~(1 << side);
    return 1;
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (!gl_ok) return 0;
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) return on_key(e);
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int action = AMotionEvent_getAction(e);
    size_t i = (size_t)(action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    float x = AMotionEvent_getX(e, i), y = AMotionEvent_getY(e, i);
    switch (action & AMOTION_EVENT_ACTION_MASK) {
    case AMOTION_EVENT_ACTION_DOWN:
        finger = -1;
        for (int k = 0; k < KEYS; k++) if (capk_inside(key(a, k), x, y)) { press(a, k); return 1; }
        if (y < (float)room(a).y) return 1;
        finger = AMotionEvent_getPointerId(e, i);
        moved = 0;
        down_x = at_x = x;
        down_y = at_y = y;
        return 1;
    case AMOTION_EVENT_ACTION_MOVE:
        for (size_t p = 0; finger >= 0 && p < AMotionEvent_getPointerCount(e); p++) {
            if (AMotionEvent_getPointerId(e, p) != finger) continue;
            at_x = AMotionEvent_getX(e, p);
            at_y = AMotionEvent_getY(e, p);
            if (hypotf(at_x - down_x, at_y - down_y) > (float)capk_dp(a, 12)) moved = 1;
        }
        return 1;
    case AMOTION_EVENT_ACTION_POINTER_UP:
        if (AMotionEvent_getPointerId(e, i) == finger) finger = -1;
        return 1;
    case AMOTION_EVENT_ACTION_UP:
        if (finger >= 0 && !moved) tapped();
        finger = -1;
        return 1;
    case AMOTION_EVENT_ACTION_CANCEL:
        finger = -1;
        return 1;
    default: return 1;
    }
}

/* ------------------------------------------------------------------ starting */

static void on_life(int resumed)
{
    finger = -1;
    keys = 0;
    if (!resumed) { heard = 0; hold(); }
}

static int sound_kept(const marble *b)                      /* nothing from another build, or nonsense */
{
    return b->x > 0 && b->y > 0 && b->x < (float)m.w && b->y < (float)m.h && fabsf(b->z) < 99
           && b->state >= ROLLING && b->state <= HOME && hypotf(b->vx, b->vy) < 99 && fabsf(b->vz) < 99;
}

void app_init(capk_app *a)
{
    static int once;
    app = a;
    if (!once) {                                            /* once per process; activities come and go */
        once = 1;
        sans = capk_font_system("sans-serif");
        bold = capk_font_system_style("sans-serif", 1, 0);
        if (!bold) bold = sans;
        struct scores was;
        if (capk_load_into(a, "maze.scores", &was, sizeof was) && was.version == SCORES) scores = was;
        if (scores.open < 1 || scores.open > LEVELS) scores.open = 1;
    }
    sounds_on(!scores.quiet);
    if (capk_audio_start(a, 1, sounds_fill, NULL) <= 0) LOGE("maze: no sound");
    heard = 0;
    have_sensor = capk_sensor_start(a, ASENSOR_TYPE_ACCELEROMETER, 10000, on_accel) == 0;
    LOGI("maze: %s", have_sensor ? "leans with the phone" : "no accelerometer: a finger leans it");
    capk_on_lifecycle(on_life);
    gl_ok = capk_gl(a, scene) == 0;
    lean_x = lean_y = 0;

    int again_ = capk_keep(a, &kept, sizeof kept) && kept.version == KEPT && kept.level >= 1 && kept.level <= scores.open;
    if (again_) maze_make(&m, kept.level);
    if (!again_ || !sound_kept(&kept.b) || !(kept.secs >= 0)) {
        kept.version = KEPT;
        go_level(scores.open);
        return;
    }
    enter = 1;
    won = kept.phase == WON ? 3 : -1;
    LOGI("maze: level %d again, at %.2f %.2f after %.1f s", kept.level, (double)kept.b.x, (double)kept.b.y, (double)kept.secs);
    set_phase(kept.phase == PLAYING ? PAUSED : kept.phase);
}
