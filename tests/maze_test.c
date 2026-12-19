/* Host-side test of apps/maze under ASan/UBSan. Its levels: each a maze with one way between any two cells,
 * which a player who steers by that way gets through without a fall. Its marble, shaken at random: never
 * in a wall, nor out of the board. Its sounds. And the app (main.c is in here), with the sensor, the
 * touches and the clock faked; the GPU's part, scene.c, is left out, and device_test looks at that.
 *   maze_test DIR SANS BOLD      what app_draw lays over the scene goes to DIR/NAME.png */
#define TEST "maze"
#include "check.h"
#include "../apps/maze/main.c"
#include "../tools/png.h"
#include <android/font.h>
#include <android/font_matcher.h>
#include <stdbool.h>
#include <unistd.h>

static const char *font_path[2];
static int64_t clock_ns = 5000000000000;

/* ---- the runtime and Android */
static capk_sensor_fn *sensing;
static void (*drawn)(capk_app *, int);
static void (*life)(int);
static int no_sensor, no_gl, rotation, buzzes, saves, screen_on;
static struct scores file;                          /* maze.scores */
static int have_file, have_kept;
static char saved_state[sizeof kept];
static view last;                                   /* what scene.c was to draw */
int __android_log_print(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; return 0; }
int capk_audio_start(capk_app *a, int channels, capk_audio_fill *fn, void *user) { (void)a; (void)user; (void)fn; return channels == 1 ? 48000 : -1; }
int capk_sensor_start(capk_app *a, int type, int us, capk_sensor_fn *fn)
{
    (void)a; (void)us;
    CHECK(type == ASENSOR_TYPE_ACCELEROMETER, "sensor %d", type);
    sensing = no_sensor ? NULL : fn;
    return no_sensor ? -1 : 0;
}
int capk_rotation(capk_app *a) { (void)a; return rotation; }
int capk_vibrate(capk_app *a, int ms) { (void)a; CHECK(ms > 0 && ms <= 100, "buzzes for %d ms", ms); buzzes++; return 0; }
int capk_gl(capk_app *a, void (*fn)(capk_app *, int)) { (void)a; drawn = fn; return no_gl ? -1 : 0; }
void capk_redraw(capk_app *a) { (void)a; }
void capk_animate(capk_app *a, int on) { a->animating = on; }
void capk_on_lifecycle(void (*fn)(int)) { life = fn; }
void capk_set_theme(capk_app *a, int theme) { a->theme = theme % 3; a->dark = a->theme == CAPK_DARK; }
int64_t capk_now_ns(void) { return clock_ns; }
int capk_save(capk_app *a, const char *n, const void *d, size_t size)
{
    (void)a; (void)n;
    CHECK(size == sizeof file, "a file of %zu bytes", size);
    memcpy(&file, d, sizeof file);
    have_file = 1;
    saves++;
    return 0;
}
int capk_load_into(capk_app *a, const char *n, void *d, size_t size) { (void)a; (void)n; if (have_file) memcpy(d, &file, size); return have_file; }
int capk_keep(capk_app *a, void *d, size_t size) { (void)a; if (have_kept) memcpy(d, saved_state, size); return have_kept; }
void ANativeActivity_setWindowFlags(ANativeActivity *a, uint32_t add, uint32_t remove)
{
    (void)a;
    if (add & AWINDOW_FLAG_KEEP_SCREEN_ON) screen_on = 1;
    if (remove & AWINDOW_FLAG_KEEP_SCREEN_ON) screen_on = 0;
}
void scene_fresh(void) { }
int scene_draw(const capk_app *a, const view *v) { (void)a; last = *v; return 0; }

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
size_t AMotionEvent_getPointerCount(const AInputEvent *e) { (void)e; return 1; }
int32_t AMotionEvent_getPointerId(const AInputEvent *e, size_t i) { (void)e; (void)i; return 7; }
float AMotionEvent_getX(const AInputEvent *e, size_t i) { (void)i; return e->x; }
float AMotionEvent_getY(const AInputEvent *e, size_t i) { (void)i; return e->y; }
int32_t AKeyEvent_getKeyCode(const AInputEvent *e) { return e->key; }
int32_t AKeyEvent_getAction(const AInputEvent *e) { return e->action; }
int32_t AKeyEvent_getRepeatCount(const AInputEvent *e) { (void)e; return 0; }

/* ------------------------------------------------------------------ the levels */

static float lean_for(float a) { a /= PULL; return asinf(a < -0.3f ? -0.3f : a > 0.3f ? 0.3f : a); }

/* As a careful player: from place to place along the way, on the far side of each hole. Returns the
   seconds it takes, or -1 after a fall or two minutes. */
static float walk(const maze *z)
{
    float px[4 * MAX_W * MAX_H], py[4 * MAX_W * MAX_H];
    uint8_t way[MAX_W * MAX_H];
    int steps = maze_way(z, way), n = 0, x = z->sx, y = z->sy;
    for (int i = 0; i <= steps; i++) {
        const hole *h = &z->hole[y][x];
        float cx = (float)x + 0.5f, cy = (float)y + 0.5f;
        if (h->r > 0) {
            float ox = h->x > cx + 0.01f ? -0.2f : h->x < cx - 0.01f ? 0.2f : 0, oy = h->y > cy + 0.01f ? -0.2f : h->y < cy - 0.01f ? 0.2f : 0;
            CHECK((ox != 0) != (oy != 0), "level %d: a hole in the middle of the way, at %d %d", z->level, x, y);
            int s = way[i - 1];
            for (int k = -1; k <= 1; k++) { px[n] = cx + ox + 0.45f * (float)(k * side_x[s]); py[n++] = cy + oy + 0.45f * (float)(k * side_y[s]); }
        } else { px[n] = cx; py[n++] = cy; }
        if (i < steps) { x += side_x[way[i]]; y += side_y[way[i]]; }
    }
    marble b;
    marble_start(z, &b);
    int at = 0;
    for (float t = 0; t < 120; t += STEP) {
        float dx = px[at] - b.x, dy = py[at] - b.y;
        if (at < n - 1 && hypotf(dx, dy) < 0.07f) at++;
        marble_step(z, &b, lean_for(22 * dx - 8 * b.vx), lean_for(22 * dy - 8 * b.vy));
        if (b.state == HOME) return t;
        if (b.state == FALLING) return -1;
    }
    return -1;
}

static void test_levels(void)
{
    float longest = 0;
    int most = 0;
    for (int level = 1; level <= LEVELS; level++) {
        static maze z, same;
        maze_make(&z, level);
        maze_make(&same, level);
        CHECK(!memcmp(&z, &same, sizeof z), "level %d is not the same twice", level);
        CHECK(z.w <= MAX_W && z.h <= MAX_H && z.nwalls <= (int)(sizeof z.walls / sizeof *z.walls), "level %d: too large", level);
        /* as many ways through as a tree has, and each cell reached: one way between any two */
        int opens = 0, seen = 0, dug = 0, queue[MAX_W * MAX_H], n = 1;
        char been[MAX_H][MAX_W] = {{ 0 }};
        queue[0] = 0;
        been[0][0] = 1;
        for (; seen < n; seen++) {
            int x = queue[seen] % MAX_W, y = queue[seen] / MAX_W;
            for (int s = 0; s < 4; s++) {
                int tx = x + side_x[s], ty = y + side_y[s], open = z.open[y][x] >> s & 1;
                opens += open;
                CHECK(!open || (tx >= 0 && ty >= 0 && tx < z.w && ty < z.h && z.open[ty][tx] >> (s + 2) % 4 & 1),
                      "level %d: %d %d is open to side %d, but not the other way", level, x, y, s);
                /* the walls are where the cells say */
                float d = maze_distance(&z, (float)x + 0.5f + 0.5f * (float)side_x[s], (float)y + 0.5f + 0.5f * (float)side_y[s]);
                CHECK(open ? d > 0.3f : d < 0, "level %d: %d %d, side %d: a wall at %f", level, x, y, s, (double)d);
                if (open && !been[ty][tx]) { been[ty][tx] = 1; queue[n++] = ty * MAX_W + tx; }
            }
            const hole *h = &z.hole[y][x];
            if (!(h->r > 0)) continue;
            dug++;
            CHECK(h->r > RADIUS + 0.02f && maze_distance(&z, h->x, h->y) > h->r - 0.001f, "level %d: the hole at %d %d reaches into a wall", level, x, y);
            int dx = x - z.sx, dy = z.sy - y, beside = dx + dy < 2 && (dx + dy == 0 || z.open[z.sy][z.sx] >> (dx ? RIGHT : DOWN) & 1);
            CHECK((x != z.gx || y != z.gy) && !beside, "level %d: a hole at the start or the goal", level);
        }
        CHECK(n == z.w * z.h && opens == 2 * (n - 1), "level %d: %d of %d cells, %d ways", level, n, z.w * z.h, opens / 2);
        CHECK(dug == z.holes && (level > 1) == (dug > 0), "level %d: %d holes, not %d", level, dug, z.holes);
        if (dug > most) most = dug;
        float t = walk(&z);
        CHECK(t > 0, "level %d cannot be got through", level);
        if (t > longest) longest = t;
    }
    printf("maze: %d levels, at most %d holes; a careful player takes %.0f s at most\n", LEVELS, most, (double)longest);
}

/* ------------------------------------------------------------------ the marble */

static void test_marble(void)
{
    static maze z;
    uint32_t r = 12345;
    int falls = 0;
    float hardest = 0;
    for (int level = 1; level <= LEVELS; level += 7) {
        marble b;
        maze_make(&z, level);
        marble_start(&z, &b);
        float x = 0, y = 0;
        for (int i = 0; i < 240 * 60; i++) {
            if (i % 60 == 0) { r = r * 1664525 + 1013904223; x = MOST * ((float)(r >> 24) / 127.5f - 1); y = MOST * ((float)(r >> 16 & 255) / 127.5f - 1); }
            marble_step(&z, &b, x, y);
            if (b.hit > hardest) hardest = b.hit;
            b.hit = 0;
            NEED(isfinite(b.x + b.y + b.z + b.vx + b.vy + b.vz), "level %d: no number any more", level);
            float d = maze_distance(&z, b.x, b.y);
            if (b.state == ROLLING) CHECK(d > RADIUS - 0.005f, "level %d: in a wall by %f, at %f %f", level, (double)(RADIUS - d), (double)b.x, (double)b.y);
            else if (b.since > 0.5f) {
                const hole *h = &z.hole[b.cy][b.cx];
                if (b.state == FALLING) CHECK(b.z < -1 && hypotf(b.x - h->x, b.y - h->y) < h->r - RADIUS + 0.01f, "level %d: it does not go down the hole", level);
                falls += b.state == FALLING;
                marble_start(&z, &b);
            }
            float dot = b.turn[0] * b.turn[6] + b.turn[1] * b.turn[7] + b.turn[2] * b.turn[8], len = b.turn[6] * b.turn[6] + b.turn[7] * b.turn[7] + b.turn[8] * b.turn[8];
            CHECK(fabsf(dot) < 1e-3f && fabsf(len - 1) < 1e-3f, "its turn is no rotation any more");
        }
        /* into the cup from each of its cell's corners, and as fast as it can be: it stays there */
        for (int i = 0; i < 4; i++) {
            marble_start(&z, &b);
            b.x = (float)z.gx + (i & 1 ? 0.71f : 0.29f);
            b.y = (float)z.gy + (i & 2 ? 0.71f : 0.29f);
            b.vx = i & 1 ? -7 : 7;
            b.vy = i & 2 ? -7 : 7;
            for (int k = 0; k < 360; k++) marble_step(&z, &b, 0, 0);
            CHECK(b.state == HOME && hypotf(b.x - (float)z.gx - 0.5f, b.y - (float)z.gy - 0.5f) < 0.02f && fabsf(b.z - RADIUS + CUP_DEEP) < 0.01f,
                  "level %d: it does not lie in the cup, but at %f %f %f", level, (double)b.x, (double)b.y, (double)b.z);
        }
    }
    CHECK(falls > 20 && hardest > 4, "shaken for a quarter of an hour: %d falls, the hardest knock %f", falls, (double)hardest);

    /* it rolls without slipping: to the right by a quarter turn, what was on top is at the right */
    marble b;
    maze_make(&z, 1);
    marble_start(&z, &b);
    b.y = 0.5f;                                     /* the lowest row is open for three cells */
    float from = b.x;
    while (b.x < from + RADIUS * 1.5707963f) marble_step(&z, &b, 0.05f, 0);
    CHECK(b.turn[6] > 0.99f && fabsf(b.turn[8]) < 0.05f, "it slips: its top is now at %f %f %f", (double)b.turn[6], (double)b.turn[7], (double)b.turn[8]);
    /* level, it comes to rest; and all but level it stays there */
    for (int i = 0; i < 240 * 20; i++) marble_step(&z, &b, 0, 0);
    from = b.x;
    for (int i = 0; i < 240 * 5; i++) marble_step(&z, &b, 0.005f, 0);
    CHECK(b.vx == 0 && b.x == from, "it does not lie still");
}

/* ------------------------------------------------------------------ the sounds */

static float loud(double secs, float *peak)
{
    float out[480], sum = 0;
    int n = (int)(secs * 100);
    for (int i = 0; i < n; i++) {
        sounds_fill(NULL, out, 240, 2, 24000);
        for (int k = 0; k < 480; k++) {
            CHECK(isfinite(out[k]) && fabsf(out[k]) <= 1, "a sample of %f", (double)out[k]);
            if (k & 1) CHECK(out[k] == out[k - 1], "the two sides differ");
            sum += out[k] * out[k];
            if (peak && fabsf(out[k]) > *peak) *peak = fabsf(out[k]);
        }
    }
    return sqrtf(sum / (float)(n * 480));
}

static void test_sounds(void)
{
    float peak = 0;
    sounds_on(1);
    CHECK(loud(0.5, NULL) == 0, "it is not silent at first");
    sounds_roll(2);
    loud(0.5, NULL);
    float slow = loud(1, NULL);
    sounds_roll(8);
    loud(0.5, NULL);
    float fast = loud(1, NULL);
    sounds_roll(0);
    loud(2, NULL);
    CHECK(slow > 0.0005f && fast > 3 * slow && loud(0.5, NULL) < 0.0001f, "rolling: %f slowly, %f fast", (double)slow, (double)fast);
    sounds_play(KNOCK, 0.2f);
    float soft = loud(0.5, NULL);
    sounds_play(KNOCK, 1);
    float hard = loud(0.5, NULL);
    CHECK(soft > 0 && hard > 3 * soft, "knocks: %f and %f", (double)soft, (double)hard);
    for (int what = KNOCK; what <= WIN; what++) {
        sounds_play(what, 1);
        CHECK(loud(0.6, NULL) > 0.005f && (loud(3, NULL), loud(0.2, NULL)) < 0.0001f, "sound %d", what);
    }
    sounds_roll(12);                                /* all at once, more than there is room for */
    for (int i = 0; i < 100; i++) sounds_play(i % 3, 1);
    loud(1, &peak);
    CHECK(peak > 0.3f, "all at once: %f", (double)peak);
    sounds_roll(0);
    sounds_on(0);
    loud(0.5, NULL);
    sounds_play(WIN, 1);
    CHECK(loud(0.5, NULL) < 0.0001f, "QUIET is not");
    loud(3, NULL);
    sounds_on(1);
}

/* ------------------------------------------------------------------ the app */

static ANativeActivity activity;
static capk_app fake = { .activity = &activity, .dpi = 420, .dark = 1, .resumed = 1 };
static capk_canvas screen;

static void size(int w, int h, int top, int bottom)
{
    fake.width = w; fake.height = h;
    fake.safe_top = top; fake.safe_bottom = bottom;
    free(screen.px);
    screen = (capk_canvas){ malloc((size_t)w * (size_t)h * 4), w, h, w };
}

/* draws, and checks that the buttons lie in the safe area and not on each other */
static void draw(void)
{
    capk_box safe = capk_safe(&fake), b, o;
    const char *label, *other;
    capk__ui_frame();
    memset(screen.px, 0, (size_t)screen.w * (size_t)screen.h * 4);
    app_draw(&fake, &screen);
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) {
        CHECK(b.x >= safe.x && b.y >= safe.y && b.x + b.w <= safe.x + safe.w && b.y + b.h <= safe.y + safe.h,
              "%s is outside the safe area, at %dx%d", label, fake.width, fake.height);
        CHECK(b.w >= capk_dp(&fake, 32) && b.h >= capk_dp(&fake, 28), "%s is %dx%d, at %dx%d", label, b.w, b.h, fake.width, fake.height);
        for (int k = 0; k < i && capk__ui_drawn(k, &o, &other); k++)
            CHECK(b.x >= o.x + o.w || o.x >= b.x + b.w || b.y >= o.y + o.h || o.y >= b.y + b.h,
                  "%s lies on %s, at %dx%d", label, other, fake.width, fake.height);
    }
    CHECK(room(&fake).h > fake.height / 2, "no room for the board, at %dx%d", fake.width, fake.height);
}
static void shot(const char *name)
{
    char path[512];
    draw();
    snprintf(path, sizeof path, "%s.png", name);
    if (png_write(path, screen.px, screen.w, screen.h, screen.stride, 0)) perror(path);
}
static void touch(int action, int x, int y) { AInputEvent e = { (float)x, (float)y, action, 0 }; app_input(&fake, &e); }
static void arrow(int k, int down) { AInputEvent e = { 0, 0, down ? AKEY_EVENT_ACTION_DOWN : AKEY_EVENT_ACTION_UP, k }; app_input(&fake, &e); }
static void tap_board(void) { touch(AMOTION_EVENT_ACTION_DOWN, 500, 1500); touch(AMOTION_EVENT_ACTION_UP, 503, 1498); }
static void tap(const char *want)
{
    const char *label;
    capk_box b;
    draw();
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) {
        if (strcmp(label, want)) continue;
        touch(AMOTION_EVENT_ACTION_DOWN, b.x + b.w / 2, b.y + b.h / 2);
        touch(AMOTION_EVENT_ACTION_UP, b.x + b.w / 2, b.y + b.h / 2);
        return;
    }
    CHECK(0, "no button %s", want);
}

/* the phone: its top raised by `up`, its right side by `right` radians more than lying flat, and the
   same seen from a screen that is turned */
static float up, right_;
static void pass(double secs)
{
    for (int i = 0; i < (int)(secs * 60); i++) {
        clock_ns += 16666667;
        fake.frame_ns = clock_ns;
        fake.dt = 1 / 60.0f;
        if (sensing) {
            float r = sinf(right_), t = sinf(up) * cosf(right_), z = cosf(up) * cosf(right_), g = 9.81f;
            ASensorEvent e = { .type = ASENSOR_TYPE_ACCELEROMETER };
            e.u.vector.x = g * (rotation == 90 ? t : rotation == 180 ? -r : rotation == 270 ? -t : r);
            e.u.vector.y = g * (rotation == 90 ? -r : rotation == 180 ? -t : rotation == 270 ? r : t);
            e.u.vector.z = g * z;
            sensing(&fake, &e);
        }
        drawn(&fake, 0);
    }
}
static void begin(int clean)
{
    if (clean) { have_file = have_kept = 0; scores = (struct scores){ .version = SCORES, .open = 1 }; }
    memset(&kept, 0, sizeof kept);
    app_init(&fake);
    life(1);
    pass(1);
}

/* level 1 is solved by rolling on to the wall each time: DOWN, RIGHT, UP, LEFT, UP, RIGHT, UP */
static void solve_first(int by_keys)
{
    static const int way[] = { DOWN, RIGHT, UP, LEFT, UP, RIGHT, UP };
    static const int code[4] = { AKEYCODE_DPAD_RIGHT, AKEYCODE_DPAD_UP, AKEYCODE_DPAD_LEFT, AKEYCODE_DPAD_DOWN };
    float up0 = up, right0 = right_;
    for (size_t i = 0; i < sizeof way / sizeof *way && kept.phase == PLAYING; i++) {
        int s = way[i];
        if (by_keys) arrow(code[s], 1);
        else { right_ = right0 - 0.2f * (float)side_x[s]; up = up0 - 0.2f * (float)side_y[s]; }
        pass(1.3);
        if (by_keys) arrow(code[s], 0);
    }
    up = up0; right_ = right0;
}

static void test_app(void)
{
    /* held in some ways, on a screen turned each way */
    static const float holds[][2] = { { 0, 0 }, { 0.7f, 0 }, { 1.4f, 0.1f }, { 2.6f, -0.2f }, { 3.1f, 0 } };
    for (int i = 0; i < 5; i++) {
        rotation = i % 4 * 90;
        up = holds[i][0]; right_ = holds[i][1];
        begin(1);
        CHECK(kept.phase == READY && kept.level == 1 && !fake.animating && !screen_on, "not ready: phase %d, level %d, animating %d", kept.phase, kept.level, fake.animating);
        tap_board();
        CHECK(kept.phase == PLAYING && screen_on, "a tap does not start it");
        pass(3);
        CHECK(hypotf(kept.b.x - 0.5f, kept.b.y - 5.5f) < 0.02f, "held still at %.1f %.1f it rolls to %f %f", (double)up, (double)right_, (double)kept.b.x, (double)kept.b.y);
        solve_first(0);
        CHECK(kept.phase == WON && kept.falls == 0 && scores.open == 2 && scores.best[1] > 3 && have_file, "held at %.1f %.1f, turned by %d: level 1 is not solved, at %f %f",
              (double)up, (double)right_, rotation, (double)kept.b.x, (double)kept.b.y);
        pass(5);
        CHECK(!fake.animating && !screen_on, "it goes on drawing");
    }
    rotation = 0;
    up = 0.6f; right_ = 0;

    /* a pause, and another hold after it */
    float best = scores.best[1];
    shot("solved");
    tap_board();
    CHECK(kept.level == 2 && kept.phase == PLAYING && kept.secs == 0, "a tap does not go on to level 2");
    tap("PREV");
    CHECK(kept.level == 1 && kept.phase == READY, "no PREV");
    shot("ready");
    tap("PREV");
    CHECK(kept.level == 1, "a level before the first");
    tap_board();
    pass(2);
    float secs = kept.secs;
    tap_board();
    CHECK(kept.phase == PAUSED && secs > 1, "a tap does not pause it");
    up = 1.2f;
    pass(10);
    CHECK(kept.secs == secs && !fake.animating && hypotf(kept.b.x - 0.5f, kept.b.y - 5.5f) < 0.02f, "it goes on while paused");
    shot("paused");
    tap_board();
    pass(2);
    CHECK(hypotf(kept.b.x - 0.5f, kept.b.y - 5.5f) < 0.02f, "how it is held then is not level");
    solve_first(1);                                 /* the arrow keys win over the sensor */
    CHECK(kept.phase == WON && scores.best[1] == fminf(best, kept.secs), "not solved with the arrow keys, at %f %f", (double)kept.b.x, (double)kept.b.y);

    /* a finger leans it: as far as it goes, up to a limit, and only while it is there */
    tap("AGAIN");
    pass(1);
    touch(AMOTION_EVENT_ACTION_DOWN, 500, 1500);
    touch(AMOTION_EVENT_ACTION_MOVE, 500, 2900);
    pass(0.5);
    CHECK(fabsf(lean_y + MOST) < 0.01f && fabsf(lean_x) < 0.01f, "a finger leans it by %f %f", (double)lean_x, (double)lean_y);
    touch(AMOTION_EVENT_ACTION_UP, 500, 2900);
    pass(1);
    CHECK(kept.phase == PLAYING && fabsf(lean_y) < 0.01f, "it stays leaning, or that was a tap");

    /* into a hole: it starts again, and the clock goes on */
    tap("NEXT");
    CHECK(kept.level == 2, "no NEXT");
    tap("NEXT");
    CHECK(kept.level == 2, "a level that is not open yet");
    tap_board();
    pass(1);
    for (int y = 0; y < m.h; y++)
        for (int x = 0; x < m.w; x++)
            if (m.hole[y][x].r > 0) { kept.b.x = m.hole[y][x].x + 0.1f; kept.b.y = m.hole[y][x].y; }
    buzzes = 0;
    secs = kept.secs;
    pass(0.3);
    CHECK(kept.falls == 1 && kept.b.state == FALLING && buzzes == 1, "no fall");
    pass(1);
    CHECK(kept.b.state == ROLLING && hypotf(kept.b.x - 0.5f, kept.b.y - 7.5f) < 0.02f && kept.secs > secs + 1, "no new start after a fall");

    /* Android stops the app, and starts it again with what it kept */
    life(0);
    CHECK(kept.phase == PAUSED, "it plays on when left");
    memcpy(saved_state, &kept, sizeof kept);
    have_kept = 1;
    secs = kept.secs;
    begin(0);
    CHECK(kept.level == 2 && kept.phase == PAUSED && kept.secs == secs && kept.falls == 1 && scores.open == 2, "the game is not kept");
    tap("AGAIN");
    CHECK(kept.phase == PLAYING && kept.secs == 0 && kept.falls == 0, "no AGAIN");
    /* nonsense in what was kept, and in the file */
    memset(saved_state, 0x7f, sizeof saved_state);
    begin(0);
    CHECK(kept.level == 2 && kept.phase == READY, "nonsense is kept");
    ((struct scores *)&file)->open = 12345;
    int saved = saves;
    tap("SOUND");
    CHECK(scores.quiet && saves == saved + 1 && file.quiet, "QUIET is not kept");
    tap("QUIET");
    CHECK(!scores.quiet, "no SOUND again");
    have_kept = 0;

    /* the last level */
    scores.open = LEVELS;
    begin(0);
    CHECK(kept.level == LEVELS, "level %d", kept.level);
    tap_board();
    pass(1);
    kept.b.x = (float)m.gx + 0.5f; kept.b.y = (float)m.gy + 0.5f;
    pass(0.1);
    CHECK(kept.phase == WON && scores.open == LEVELS, "the last one is not solved, or opens another");
    shot("last");
    tap_board();
    CHECK(kept.level == 1, "after the last comes %d", kept.level);

    /* without a sensor, and without a GPU */
    no_sensor = 1;
    begin(1);
    shot("no-sensor");
    tap_board();
    solve_first(1);
    CHECK(kept.phase == READY || kept.phase == WON || kept.phase == PLAYING, "phase %d", kept.phase);
    no_sensor = 0;
    no_gl = 1;
    have_file = 0;
    app_init(&fake);
    shot("no-gpu");
    tap_board();
    CHECK(kept.phase == READY, "it plays unseen");
    no_gl = 0;
}

static void test_sizes(void)
{
    static const int sizes[][5] = { { 720, 1280, 48, 96, 320 }, { 1080, 2400, 120, 60, 480 }, { 1600, 2560, 60, 40, 320 }, { 2160, 2400, 60, 40, 420 } };
    char s[32];
    fake.dark = 0;
    begin(1);
    kept.secs = 3599.99f;
    kept.level = 88;
    kept.falls = 23;
    scores.best[88] = 1234.56f;
    kept.phase = WON;
    for (int i = 0; i < 4; i++) {
        fake.dpi = sizes[i][4];
        size(sizes[i][0], sizes[i][1], sizes[i][2], sizes[i][3]);
        snprintf(s, sizeof s, "%dx%d", sizes[i][0], sizes[i][1]);
        shot(s);
    }
}

int main(int argc, char **argv)
{
    if (argc < 4 || chdir(argv[1])) { fprintf(stderr, "usage: maze_test DIR SANS BOLD\n"); return 2; }
    font_path[0] = argv[2];
    font_path[1] = argv[3];
    size(1080, 2400, 120, 60);
    test_levels();
    test_marble();
    stopped = 0;
    test_sounds();
    test_app();
    test_sizes();
    free(screen.px);
    capk_font_free(sans);
    if (bold != sans) capk_font_free(bold);
    if (fails) { printf("maze: %d of %d checks failed\n", fails, checks); return 1; }
    printf("maze: all %d checks passed\n", checks);
    return 0;
}
