/* camera: the camera's live picture, and photos saved to DCIM/capk in shared storage, where
 * the gallery finds them. The shutter, the volume keys or a hardware camera key take one;
 * FRONT / BACK changes camera; the last photo shows small beside the shutter, and a tap on it
 * shows it whole, with a button to SHARE it. The first start asks for the camera; if refused, an ALLOW button. */
#include "capk.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#define PERM "android.permission.CAMERA"
#define DIR "/storage/emulated/0/DCIM/capk"
#define FLASH_NS 150000000

/* ------------------------------------------------------------------ state */

#define MAGIC 0x63616d32u           /* "cam2": change with the layout */
static struct {
    uint32_t magic;
    int cam;                          /* the camera in use */
} kept;

static char last[256];                /* the last photo's path, kept in the file "last" */
static capk_canvas thumb, whole;      /* the last photo small, and screen-sized for review */
static int reviewing;                 /* showing the last photo whole */
static int busy;                      /* a photo is on its way */
static int64_t flash_until;           /* CLOCK_MONOTONIC: the white flash after the shutter */
static int saved;                     /* photos saved this run, for the log */

static void start(capk_app *a)
{
    int n = capk_camera_count(a);
    if (kept.cam < 0 || kept.cam >= n) kept.cam = 0;
    /* frames as large as the screen, either way round */
    capk_camera_start(a, kept.cam, a->width ? a->width : 1080, a->height ? a->height : 1920);
}

/* the last photo, small, from its file */
static void load_thumb(capk_app *a)
{
    capk_image_free(&thumb);
    size_t n;
    void *jpeg = last[0] ? capk_load(a, last, &n) : NULL;
    if (jpeg) capk_image_decode(jpeg, n, capk_dp(a, 64), capk_dp(a, 64), &thumb);
    free(jpeg);
}

void app_init(capk_app *a)
{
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
    start(a);
}

/* ------------------------------------------------------------------ photos */

/* write the JPEG to DCIM/capk/CAPK_YYYYMMDD_HHMMSS.jpg (_2, _3... if taken), into path */
static int save_photo(const void *jpeg, size_t size, char *path, size_t n)
{
    if (mkdir(DIR, 0775) != 0 && errno != EEXIST) {
        LOGE("camera: cannot make %s: %s", DIR, strerror(errno));
        return -1;
    }
    time_t t = time(NULL);
    struct tm tm;
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", localtime_r(&t, &tm));
    int fd = -1;
    for (int k = 1; fd < 0 && k < 100; k++) {
        if (k == 1) snprintf(path, n, "%s/CAPK_%s.jpg", DIR, stamp);
        else snprintf(path, n, "%s/CAPK_%s_%d.jpg", DIR, stamp, k);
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
    capk_media_scan(a, path);                   /* for the gallery */
    memcpy(last, path, sizeof last);
    capk_save(a, "last", last, strlen(last));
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
    size_t n;
    void *jpeg = capk_load(a, last, &n);
    if (jpeg && capk_image_decode(jpeg, n, a->width, a->height, &whole) == 0) reviewing = 1;
    else LOGE("camera: cannot show %s", last);
    free(jpeg);
    capk_redraw(a);
}

/* ------------------------------------------------------------------ drawing */

typedef struct { uint32_t bg, bar, ink, dim, key, ring; } palette;
static const palette light = {
    RGB(236, 238, 240), RGB(250, 251, 252), RGB(24, 28, 34), RGB(110, 118, 128),
    RGB(214, 220, 228), RGB(40, 44, 52),
};
static const palette dark = {
    RGB(0, 0, 0), RGB(18, 20, 24), RGB(236, 238, 242), RGB(130, 138, 150),
    RGB(46, 52, 62), RGB(236, 238, 242),
};

static int scale(capk_app *a) { return capk_dp(a, 2.5f); }

/* The picture fills what the bars leave; the controls go under it, or beside it when the
   screen is wider than tall. */
typedef struct { capk_box top, theme, view, controls, shutter, flip, thumb, allow; } layout;

static layout lay(capk_app *a)
{
    layout L;
    capk_box S = capk_safe(a);
    int m = capk_dp(a, 12), bh = capk_dp(a, 48), ctl = capk_dp(a, 120);
    int tw = CAPK_THEME_W * scale(a) * 3 / 4, d = capk_dp(a, 72), k = capk_dp(a, 56);
    L.top = (capk_box){ S.x + m, S.y, S.w - 2 * m, bh };
    L.theme = (capk_box){ L.top.x + L.top.w - tw, S.y + capk_dp(a, 4), tw, bh - capk_dp(a, 8) };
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

static capk_box share_box(capk_app *a)          /* over the last photo, shown whole */
{
    capk_box s = capk_safe(a);
    int w = capk_dp(a, 140), h = capk_dp(a, 52);
    return (capk_box){ s.x + (s.w - w) / 2, s.y + s.h - h - capk_dp(a, 16), w, h };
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
    if (reviewing) {                /* the last photo, whole: a tap beside SHARE goes back */
        capk_clear(c, RGB(0, 0, 0));
        capk_box b = capk_fit((capk_box){ 0, 0, c->w, c->h }, whole.w, whole.h, 0);
        capk_image_draw(c, &whole, b.x, b.y, b.w, b.h);
        capk_button(c, share_box(a), s, p->key, p->ink, "SHARE");
        return;
    }
    layout L = lay(a);
    capk_clear(c, p->bg);
    capk_rect(c, 0, 0, c->w, L.top.y + L.top.h, p->bar);
    capk_text(c, L.top.x, L.top.y + (L.top.h - 7 * s) / 2, s, p->ink, "CAMERA");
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
    /* the shutter: a ring around a disc, gray while a photo is on its way. Drawn as buttons
       with their labels unseen, so the device tests find them. */
    capk_box sh = L.shutter;
    int r = sh.w / 2;
    capk_button(c, sh, s, p->bar, p->bar, "SHOOT");
    capk_circle(c, sh.x + r, sh.y + r, r, p->ring);
    capk_circle(c, sh.x + r, sh.y + r, r - capk_dp(a, 4), p->bar);
    capk_circle(c, sh.x + r, sh.y + r, r - capk_dp(a, 8),
                busy || st != CAPK_CAMERA_ON ? p->dim : p->ring);
    if (thumb.px) {
        capk_button(c, L.thumb, s, p->key, p->key, "LAST");
        capk_box t = capk_fit(L.thumb, thumb.w, thumb.h, 0);
        capk_image_draw(c, &thumb, t.x, t.y, t.w, t.h);
    }
    if (capk_camera_count(a) > 1)
        capk_button(c, L.flip, s, p->key, p->ink, facing_name(capk_camera_facing(a, kept.cam)));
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
            if (down && AKeyEvent_getRepeatCount(e) == 0 && !reviewing) shoot(a);
            return 1;
        }
        return 0;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    if ((AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN)
        return 1;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    if (reviewing) {
        if (!capk_inside(share_box(a), x, y)) review(a, 0);
        else if (capk_share_file(a, last)) capk_toast(a, "The photo could not be shared");
        return 1;
    }
    layout L = lay(a);
    int st = capk_camera_state(a);
    if (capk_inside(L.theme, x, y)) capk_set_theme(a, a->theme + 1);
    else if (capk_inside(L.shutter, x, y)) shoot(a);
    else if (thumb.px && capk_inside(L.thumb, x, y)) review(a, 1);
    else if (!busy && capk_camera_count(a) > 1 && capk_inside(L.flip, x, y)) {
        kept.cam = (kept.cam + 1) % capk_camera_count(a);
        start(a);
        capk_redraw(a);
    } else if (st == CAPK_CAMERA_WAITING && capk_inside(L.allow, x, y)) capk_permission(a, PERM, 1);
    return 1;
}
