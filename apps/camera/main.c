/* camera: the camera's live picture, and photos and videos saved to DCIM/capk in shared storage, where
 * the gallery finds them. The shutter, the volume keys or a hardware camera key take one, or start and
 * stop a video; PHOTO / VIDEO says which; FRONT / BACK changes camera; the last one shows small beside the
 * shutter, and a tap on it shows it whole, with buttons to SHARE it and to PLAY a video. The first start
 * asks for the camera; if refused, an ALLOW button.
 *
 * A video has a hidden name until it is whole. If the app is ended while it records, the next start makes
 * one of what there is: see capk_camera_rescue. */
#include "capk.h"
#include <android/window.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#define PERM "android.permission.CAMERA"
#define MIC "android.permission.RECORD_AUDIO"
#define PHOTOS "/storage/emulated/0/DCIM/capk"
#define FLASH_NS 150000000

/* ------------------------------------------------------------------ state */

#define MAGIC 0x63616d33u           /* "cam3": change with the layout */
static struct {
    uint32_t magic;
    int cam;                          /* the camera in use */
    int video;                        /* it takes videos, not photos */
} kept;

static capk_app *app;
static char own[384];                 /* the app's directory, also when BACK closed the activity */
static char last[256];                /* the last photo's or video's path, kept in the file "last" */
static capk_canvas thumb, whole;      /* that one small, and screen-sized for review */
static int reviewing;                 /* showing it whole */
static int busy;                      /* a photo is on its way, or a video being finished */
static int recording;
static char film[64];                 /* the video's name, without its ending */
static int64_t flash_until;           /* CLOCK_MONOTONIC: the white flash after the shutter */
static int saved;                     /* photos and videos saved this run, for the log */

static void start(capk_app *a)
{
    int n = capk_camera_count(a);
    if (kept.cam < 0 || kept.cam >= n) kept.cam = 0;
    /* frames as large as the screen, either way round */
    capk_camera_start(a, kept.cam, a->width ? a->width : 1080, a->height ? a->height : 1920);
}

static int is_video(const char *path)
{
    size_t n = strlen(path);
    return n > 4 && !strcmp(path + n - 4, ".mp4");
}

/* a video's first picture, on a thread: that takes a tenth of a second or so */
typedef struct { char path[sizeof last]; int big, max; capk_canvas img; } still;
static void still_work(void *data)
{
    still *s = data;
    if (capk_video_still(open(s->path, O_RDONLY | O_CLOEXEC), 0, s->max, &s->img, NULL)) capk_image_free(&s->img);
}
static void still_done(void *data)
{
    still *s = data;
    capk_canvas *to = s->big ? &whole : &thumb;
    if (!s->img.px) LOGE("camera: cannot show %s", s->path);
    if (s->img.px && !strcmp(s->path, last)) {
        capk_image_free(to);
        *to = s->img;
        if (s->big) reviewing = 1;
    } else capk_image_free(&s->img);
    free(s);
    capk_redraw(app);
}
static void load_still(int big, int max)
{
    still *s = calloc(1, sizeof *s);
    if (!s) return;
    memcpy(s->path, last, sizeof last);
    s->big = big;
    s->max = max;
    if (capk_thread(still_work, still_done, s)) free(s);
}

/* the last photo or video, small, from its file */
static void load_thumb(capk_app *a)
{
    capk_image_free(&thumb);
    if (is_video(last)) { load_still(0, capk_dp(a, 64)); return; }
    size_t n;
    void *jpeg = last[0] ? capk_load(a, last, &n) : NULL;
    if (jpeg) capk_image_decode(jpeg, n, capk_dp(a, 64), capk_dp(a, 64), &thumb);
    free(jpeg);
}

static void film_rescue(void);

void app_init(capk_app *a)
{
    static int once;
    app = a;
    snprintf(own, sizeof own, "%s", a->activity->internalDataPath);
    if (!capk_keep(a, &kept, sizeof kept) || kept.magic != MAGIC) {
        memset(&kept, 0, sizeof kept);
        kept.magic = MAGIC;
        /* a back camera first, if there is one */
        for (int i = capk_camera_count(a) - 1; i >= 0; i--)
            if (capk_camera_facing(a, i) == CAPK_FACING_BACK) kept.cam = i;
    }
    size_t n;
    char *s = capk_load(a, "last", &n);
    if (s && n < sizeof last) memcpy(last, s, n + 1);
    free(s);
    load_thumb(a);
    if (!once) film_rescue();
    once = 1;
    capk_camera_video(a, kept.video);
    start(a);
}

/* ------------------------------------------------------------------ photos */

/* the newest: it is shown small, and is what the next start shows */
static void now_last(capk_app *a, const char *path)
{
    capk_media_scan(a, path);                   /* for the gallery */
    snprintf(last, sizeof last, "%s", path);
    capk_save(a, "last", last, strlen(last));
}

/* write the JPEG to DCIM/capk/CAPK_YYYYMMDD_HHMMSS.jpg (_2, _3... if taken), into path */
static int save_photo(const void *jpeg, size_t size, char *path, size_t n)
{
    if (mkdir(PHOTOS, 0775) != 0 && errno != EEXIST) {
        LOGE("camera: cannot make %s: %s", PHOTOS, strerror(errno));
        return -1;
    }
    time_t t = time(NULL);
    struct tm tm;
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", localtime_r(&t, &tm));
    int fd = -1;
    for (int k = 1; fd < 0 && k < 100; k++) {
        if (k == 1) snprintf(path, n, "%s/CAPK_%s.jpg", PHOTOS, stamp);
        else snprintf(path, n, "%s/CAPK_%s_%d.jpg", PHOTOS, stamp, k);
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0664);
        if (fd < 0 && errno != EEXIST) break;
    }
    if (fd < 0) { LOGE("camera: cannot create %s: %s", path, strerror(errno)); return -1; }
    const char *p = jpeg;
    for (size_t left = size; left;) {
        ssize_t w = write(fd, p, left);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) {
            LOGE("camera: writing %s: %s", path, w < 0 ? strerror(errno) : "disk full");
            close(fd);
            unlink(path);
            return -1;
        }
        p += w;
        left -= (size_t)w;
    }
    return close(fd);
}

static void on_photo(capk_app *a, void *user, const void *jpeg, size_t size)
{
    (void)user;
    busy = 0;
    char path[sizeof last];
    if (!jpeg || save_photo(jpeg, size, path, sizeof path) != 0) {
        capk_toast(a, "The photo failed");
        capk_redraw(a);
        return;
    }
    LOGI("camera: saved %s, %zu bytes (%d this run)", path, size, ++saved);
    now_last(a, path);
    capk_image_free(&thumb);
    capk_image_decode(jpeg, size, capk_dp(a, 64), capk_dp(a, 64), &thumb);
    capk_toast(a, path + strlen("/storage/emulated/0/"));
    capk_redraw(a);
}

static void shoot(capk_app *a)
{
    if (busy || capk_camera_photo(a, on_photo, NULL) != 0) return;
    busy = 1;
    flash_until = capk_now_ns() + FLASH_NS;
    capk_animate(a, 1);                  /* until the flash is over */
}

static void review(capk_app *a, int on)
{
    capk_image_free(&whole);
    reviewing = 0;
    if (!on || !last[0]) { capk_redraw(a); return; }
    if (is_video(last)) { load_still(1, a->width > a->height ? a->width : a->height); return; }
    size_t n;
    void *jpeg = capk_load(a, last, &n);
    if (jpeg && capk_image_decode(jpeg, n, a->width, a->height, &whole) == 0) reviewing = 1;
    else LOGE("camera: cannot show %s", last);
    free(jpeg);
    capk_redraw(a);
}

/* ------------------------------------------------------------------ videos */

static void film_paths(const char *name, char *hidden, char *index, size_t n)
{
    snprintf(hidden, n, PHOTOS "/.%s.mp4", name);
    snprintf(index, n, "%s/%s.index", own, name);
}

/* it is written, or not: it gets its name */
static int film_keep(capk_app *a, const char *name, int bad)
{
    char hidden[512], index[512], path[sizeof last];
    film_paths(name, hidden, index, sizeof hidden);
    snprintf(path, sizeof path, PHOTOS "/%s.mp4", name);
    if (bad < 0) LOGE("camera: nothing of %s could be kept", name);
    else if (rename(hidden, path)) { LOGE("camera: rename: %s", strerror(errno)); bad = -1; }
    unlink(index);
    if (bad < 0) { unlink(hidden); return -1; }
    now_last(a, path);
    load_thumb(a);
    LOGI("camera: saved %s (%d this run)", path, ++saved);
    return 0;
}

static void awake(capk_app *a, int on)
{
    if (a->activity) ANativeActivity_setWindowFlags(a->activity, on ? AWINDOW_FLAG_KEEP_SCREEN_ON : 0, on ? 0 : AWINDOW_FLAG_KEEP_SCREEN_ON);
}

static void film_over(capk_app *a, void *user, int bad)
{
    char *name = user;
    if (film_keep(a, name, bad)) capk_toast(a, "The video failed");
    else if (bad) capk_toast(a, "The phone is full: the video's end is missing");
    else capk_toast(a, last + strlen("/storage/emulated/0/"));
    if (recording) awake(a, 0);
    recording = busy = 0;                       /* a pause ends it with nobody asking film_ms */
    free(name);
}

static void film_start(capk_app *a)
{
    char hidden[512], index[512];
    if (busy || recording || !capk_camera_frame(a)) return;
    time_t t = time(NULL);
    struct tm tm;
    strftime(film, sizeof film, "CAPK_%Y%m%d_%H%M%S", localtime_r(&t, &tm));
    film_paths(film, hidden, index, sizeof hidden);
    if (mkdir(PHOTOS, 0775) && errno != EEXIST) LOGE("camera: cannot make %s: %s", PHOTOS, strerror(errno));
    int to = open(hidden, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0664);
    int lines = open(index, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    char *name = strdup(film);
    if (!name || capk_camera_record(a, to, lines, film_over, name)) {
        free(name);
        unlink(hidden);
        unlink(index);
        capk_toast(a, "The video does not start");
        return;
    }
    recording = 1;
    awake(a, 1);
}

/* how long it is, ms, or -1: also asks if it goes on, as a pause or a full phone ends it */
static int64_t film_ms(capk_app *a)
{
    int64_t ms = capk_camera_record_ms(a);
    if (recording && ms < 0) {
        recording = 0;
        busy = 1;                               /* until film_over */
        awake(a, 0);
    }
    return ms;
}

/* what an app that was ended in the middle of a video has left */
typedef struct { char name[64]; int bad; } rescue;
static void rescue_work(void *data)
{
    rescue *r = data;
    char hidden[512], index[512];
    film_paths(r->name, hidden, index, sizeof hidden);
    r->bad = capk_camera_rescue(open(hidden, O_RDWR | O_CLOEXEC), open(index, O_RDWR | O_CLOEXEC));
}
static void rescue_done(void *data)
{
    rescue *r = data;
    if (!film_keep(app, r->name, r->bad)) capk_toast(app, "A video that was cut short is saved");
    free(r);
}
static void film_rescue(void)
{
    DIR *d = opendir(own);
    for (struct dirent *e; d && (e = readdir(d)); ) {
        size_t n = strlen(e->d_name);
        rescue *r = n > 6 && n < sizeof r->name && !strcmp(e->d_name + n - 6, ".index") ? calloc(1, sizeof *r) : NULL;
        if (!r) continue;
        memcpy(r->name, e->d_name, n - 6);
        if (capk_thread(rescue_work, rescue_done, r)) free(r);
    }
    if (d) closedir(d);
}

/* the shutter */
static void press(capk_app *a)
{
    if (!kept.video) shoot(a);
    else if (!recording) film_start(a);
    else { capk_camera_record_stop(a); film_ms(a); }
}

static void set_video(capk_app *a, int on)
{
    kept.video = on;
    capk_camera_video(a, on);
    if (on) capk_permission(a, MIC, 1);         /* without it, a video has no sound */
    LOGI("camera: takes %s", on ? "videos" : "photos");
}

/* ------------------------------------------------------------------ drawing */

typedef struct { uint32_t bg, bar, ink, dim, key, ring, red; } palette;
static const palette light = {
    RGB(236, 238, 240), RGB(250, 251, 252), RGB(24, 28, 34), RGB(110, 118, 128),
    RGB(214, 220, 228), RGB(40, 44, 52), RGB(212, 44, 40),
};
static const palette dark = {
    RGB(0, 0, 0), RGB(18, 20, 24), RGB(236, 238, 242), RGB(130, 138, 150),
    RGB(46, 52, 62), RGB(236, 238, 242), RGB(232, 60, 52),
};

static int scale(capk_app *a) { return capk_dp(a, 2.5f); }

/* The picture fills what the bars leave; the controls go under it, or beside it when the
   screen is wider than tall. */
typedef struct { capk_box top, mode, theme, view, controls, shutter, flip, thumb, allow; } layout;

static layout lay(capk_app *a)
{
    layout L;
    capk_box S = capk_safe(a);
    int m = capk_dp(a, 12), bh = capk_dp(a, 48), ctl = capk_dp(a, 120);
    int tw = CAPK_THEME_W * scale(a) * 3 / 4, d = capk_dp(a, 72), k = capk_dp(a, 56);
    L.top = (capk_box){ S.x + m, S.y, S.w - 2 * m, bh };
    L.theme = (capk_box){ L.top.x + L.top.w - tw, S.y + capk_dp(a, 4), tw, bh - capk_dp(a, 8) };
    L.mode = (capk_box){ L.top.x, L.theme.y, capk_dp(a, 104), L.theme.h };
    int wide = S.w > S.h;
    if (wide) {
        L.view = (capk_box){ S.x, S.y + bh, S.w - ctl, S.h - bh };
        L.controls = (capk_box){ S.x + S.w - ctl, S.y + bh, ctl, S.h - bh };
    } else {
        L.view = (capk_box){ S.x, S.y + bh, S.w, S.h - bh - ctl };
        L.controls = (capk_box){ S.x, S.y + S.h - ctl, S.w, ctl };
    }
    capk_box C = L.controls;
    int cx = C.x + C.w / 2, cy = C.y + C.h / 2;
    L.shutter = (capk_box){ cx - d / 2, cy - d / 2, d, d };
    /* the thumbnail before the shutter, the camera button after it */
    int off = (wide ? C.h : C.w) * 3 / 10;
    if (off < d / 2 + k / 2 + m) off = d / 2 + k / 2 + m;
    if (wide) {
        L.thumb = (capk_box){ cx - k / 2, cy + off - k / 2, k, k };
        L.flip = (capk_box){ C.x + m, cy - off - k / 2, C.w - 2 * m, k };
    } else {
        L.thumb = (capk_box){ cx - off - k / 2, cy - k / 2, k, k };
        L.flip = (capk_box){ cx + off - capk_dp(a, 40), cy - k / 2, capk_dp(a, 80), k };
    }
    L.allow = (capk_box){ L.view.x + L.view.w / 4, L.view.y + L.view.h / 2, L.view.w / 2,
                          capk_dp(a, 56) };
    return L;
}

/* over the last one, shown whole: SHARE, and beside it PLAY for a video */
static capk_box share_box(capk_app *a, int i)
{
    capk_box s = capk_safe(a);
    int w = capk_dp(a, 140), h = capk_dp(a, 52), m = capk_dp(a, 12), n = is_video(last) ? 2 : 1;
    return (capk_box){ s.x + (s.w - n * w - (n - 1) * m) / 2 + i * (w + m), s.y + s.h - h - capk_dp(a, 16), w, h };
}

static void say(capk_canvas *c, capk_app *a, capk_box b, uint32_t color, const char *s, int dy)
{
    capk_box t = { b.x, b.y + b.h / 2 + dy, b.w, 7 * scale(a) };
    capk_text_center(c, t, capk_text_fit(scale(a), 1, t.w - capk_dp(a, 16), s), color, s);
}

static const char *facing_name(int f)
{
    return f == CAPK_FACING_FRONT ? "FRONT" : f == CAPK_FACING_BACK ? "BACK" : "OTHER";
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    int s = scale(a);
    int64_t ms = film_ms(a);        /* first: it may close the camera */
    if (reviewing) {                /* the last one, whole: a tap beside the buttons goes back */
        capk_clear(c, RGB(0, 0, 0));
        capk_box b = capk_fit((capk_box){ 0, 0, c->w, c->h }, whole.w, whole.h, 0);
        capk_image_draw(c, &whole, b.x, b.y, b.w, b.h);
        capk_button(c, share_box(a, 0), s, p->key, p->ink, "SHARE");
        if (is_video(last)) capk_button(c, share_box(a, 1), s, p->key, p->ink, "PLAY");
        return;
    }
    layout L = lay(a);
    capk_clear(c, p->bg);
    capk_rect(c, 0, 0, c->w, L.top.y + L.top.h, p->bar);
    if (recording) {
        char t[32];
        int r = capk_dp(a, 7), y = L.top.y + L.top.h / 2;
        snprintf(t, sizeof t, "%d:%02d", (int)(ms / 60000), (int)(ms / 1000 % 60));
        capk_circle(c, L.top.x + r, y, r, p->red);
        capk_text(c, L.top.x + 3 * r, y - 7 * s / 2, s, p->ink, t);
    } else {
        capk_button_fit(c, a, L.mode, s, p->key, p->ink, kept.video ? "VIDEO" : "PHOTO");
        capk_access_is(0, kept.video ? "Mode: video" : "Mode: photo");
    }
    capk_theme_button(c, a, L.theme, s, p->key, p->ink);

    int st = capk_camera_state(a);
    const capk_canvas *f = capk_camera_frame(a);
    if (f && st == CAPK_CAMERA_ON) {
        capk_box v = capk_fit(L.view, f->w, f->h, 0);
        capk_image_draw(c, f, v.x, v.y, v.w, v.h);
        if (capk_now_ns() < flash_until) capk_rect(c, v.x, v.y, v.w, v.h, RGB(255, 255, 255));
    } else if (st == CAPK_CAMERA_WAITING) {
        say(c, a, L.view, p->ink, "THE CAMERA IS OFF", -30 * s);
        say(c, a, L.view, p->dim, "ALLOW IT TO SEE", -18 * s);
        capk_button(c, L.allow, s, p->key, p->ink, "ALLOW");
    } else {
        say(c, a, L.view, p->dim,
            st == CAPK_CAMERA_BUSY ? "ANOTHER APP HAS THE CAMERA"
            : st == CAPK_CAMERA_FAILED ? (capk_camera_count(a) ? "THE CAMERA FAILED" : "NO CAMERA")
            : "STARTING", 0);
    }
    if (capk_now_ns() >= flash_until) capk_animate(a, 0);

    capk_rect(c, L.controls.x, L.controls.y, L.controls.w, L.controls.h, p->bar);
    /* the shutter: a ring around a disc, gray while a photo is on its way; red for a video. Drawn as buttons
       with their labels unseen, so the device tests find them. */
    capk_box sh = L.shutter;
    int r = sh.w / 2;
    capk_button(c, sh, s, p->bar, p->bar, !kept.video ? "SHOOT" : recording ? "STOP" : "RECORD");
    capk_access_is(0, !kept.video ? "Take a photo" : recording ? "Stop recording" : "Record a video");
    capk_circle(c, sh.x + r, sh.y + r, r, p->ring);
    capk_circle(c, sh.x + r, sh.y + r, r - capk_dp(a, 4), p->bar);
    uint32_t disc = busy || st != CAPK_CAMERA_ON ? p->dim : kept.video ? p->red : p->ring;
    if (recording) capk_rect(c, sh.x + r - r * 3 / 8, sh.y + r - r * 3 / 8, r * 3 / 4, r * 3 / 4, disc);
    else capk_circle(c, sh.x + r, sh.y + r, r - capk_dp(a, 8), disc);
    if (recording) return;
    if (thumb.px) {
        capk_button(c, L.thumb, s, p->key, p->key, "LAST");
        capk_access_is(0, "The last picture");
        capk_box t = capk_fit(L.thumb, thumb.w, thumb.h, 0);
        capk_image_draw(c, &thumb, t.x, t.y, t.w, t.h);
    }
    if (capk_camera_count(a) > 1) {
        const char *facing = facing_name(capk_camera_facing(a, kept.cam));
        char spoken[40];
        snprintf(spoken, sizeof spoken, "Camera: %s", facing);
        capk_button(c, L.flip, s, p->key, p->ink, facing);
        capk_access_is(0, spoken);
    }
}

/* ------------------------------------------------------------------ input */

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        int k = AKeyEvent_getKeyCode(e), down = AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN;
        if (k == AKEYCODE_BACK && reviewing) {
            if (!down) review(a, 0);
            return 1;
        }
        if (k == AKEYCODE_VOLUME_UP || k == AKEYCODE_VOLUME_DOWN || k == AKEYCODE_CAMERA ||
            k == AKEYCODE_SPACE || k == AKEYCODE_ENTER) {
            if (down && AKeyEvent_getRepeatCount(e) == 0 && !reviewing) press(a);
            return 1;
        }
        return 0;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    if ((AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN)
        return 1;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    if (reviewing) {
        if (is_video(last) && capk_inside(share_box(a, 1), x, y)) {
            if (capk_open_file(a, last)) capk_toast(a, "No app plays it");
        } else if (!capk_inside(share_box(a, 0), x, y)) review(a, 0);
        else if (capk_share_file(a, last)) capk_toast(a, "It could not be shared");
        return 1;
    }
    layout L = lay(a);
    int st = capk_camera_state(a);
    if (capk_inside(L.theme, x, y)) capk_set_theme(a, a->theme + 1);
    else if (capk_inside(L.shutter, x, y)) press(a);
    else if (recording) return 1;
    else if (!busy && capk_inside(L.mode, x, y)) set_video(a, !kept.video);
    else if (thumb.px && capk_inside(L.thumb, x, y)) review(a, 1);
    else if (!busy && capk_camera_count(a) > 1 && capk_inside(L.flip, x, y)) {
        kept.cam = (kept.cam + 1) % capk_camera_count(a);
        start(a);
        capk_redraw(a);
    } else if (st == CAPK_CAMERA_WAITING && capk_inside(L.allow, x, y)) capk_permission(a, PERM, 1);
    return 1;
}
