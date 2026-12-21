/* view: an image viewer. It starts on four pictures in the APK's assets, one in each format
 * every Android decodes (JPEG, PNG, WebP, GIF), and OPEN browses the phone's shared storage for
 * more: an image tapped there opens, and PREV and NEXT then go through the images of its folder.
 * Each image there has a small preview, decoded on a thread of its own once its row shows.
 * Images open with capk_anim_open, which plays an animated GIF or WebP, and capk_image_draw
 * draws them over a checkerboard that shows through where they are see-through. An image starts
 * fitted to the screen; two fingers, a double tap, a mouse wheel or + and - zoom it, and a drag
 * moves it. PREV and NEXT, a swipe while it fits, or the arrow keys go to another. SHARE sends the
 * image to another app, and one that another app shares or opens with this one is shown: a copy of
 * it, in a folder of the app's own that keeps only the last. */
#include "capk.h"
#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *const samples[] = { "mandelbrot.jpg", "bubbles.png", "aurora.webp", "tiles.gif" };
#define N_SAMPLES (int)(sizeof samples / sizeof *samples)
#define MAX_SIDE 4096                   /* bigger images are decoded smaller */
#define STORAGE "/storage/emulated/0"   /* shared storage: DCIM, Pictures, Download ... */
#define PATH 512

static struct {                         /* survives a restart: see capk_keep */
    int index;                          /* the image shown, in its folder */
    float zoom;                         /* 1: fits the screen */
    float cx, cy;                       /* the image point at the middle of the view, 0..1 */
    char folder[PATH];                  /* the image's folder, "" for the samples */
    char file[256];                     /* its name, to find it again if the folder changed */
    int browsing;                       /* the browser is open ... */
    char dir[PATH];                     /* ... on this folder */
    float scroll;                       /* rows scrolled off its top */
} kept = { 0, 1, 0.5f, 0.5f, "", "", 0, "", 0 };

static capk_app *app;
static capk_anim *anim;                 /* the image, or NULL if it did not decode */
static capk_canvas img;                 /* its frame: the next is decoded into the same pixels */
static char loaded[PATH + 256];         /* folder/name of what anim holds */

typedef struct { char name[256]; int folder; } entry;
typedef struct { entry *e; int n; } list;
static list pics;                       /* the images of kept.folder */
static list rows;                       /* the browser's: folders first, then images */
static int allowed;                     /* holds the permission to read the user's images */
#define MAY_READ "android.permission.READ_MEDIA_IMAGES"

/* ------------------------------------------------------------------ layout */

static int scale(capk_app *a) { return capk_dp(a, 2.0f); }
static int bar_h(capk_app *a) { return capk_dp(a, 56); }
static int row_h(capk_app *a) { return capk_dp(a, 60); }
static int thumb_side(capk_app *a) { return capk_dp(a, 48); }

static capk_box top_bar(capk_app *a)            /* the name and the format, size and zoom */
{
    capk_box b = { 0, 0, a->width, a->safe_top + bar_h(a) };
    return b;
}
static capk_box bottom_bar(capk_app *a)         /* the buttons */
{
    int h = a->safe_bottom + bar_h(a);
    capk_box b = { 0, a->height - h, a->width, h };
    return b;
}
static capk_box view(capk_app *a)               /* where the image or the browser goes */
{
    capk_box t = top_bar(a), b = bottom_bar(a);
    capk_box v = { 0, t.h, a->width, b.y - t.h };
    return v;
}
static capk_box button(capk_app *a, int i, int n)
{
    capk_box s = capk_safe(a), b = bottom_bar(a);
    int m = capk_dp(a, 8);
    capk_box row = { s.x + m, b.y + m, s.w - 2 * m, bar_h(a) - 2 * m };
    return capk_cell(row, i, n, m);
}
static capk_box theme_box(capk_app *a)
{
    return capk_theme_box(a, scale(a), bar_h(a), capk_dp(a, 8), capk_dp(a, 8));
}
static capk_box allow_box(capk_app *a)          /* ALLOW, when the browser cannot see images */
{
    capk_box v = view(a);
    int w = capk_dp(a, 160), h = capk_dp(a, 48);
    capk_box b = { v.x + (v.w - w) / 2, v.y + v.h / 2, w, h };
    return b;
}

/* ------------------------------------------------------------------ folders */

/* the format of an image file by its name, NULL if it is not one */
static const char *format_of(const char *name)
{
    static const char *const known[][2] = {
        { "jpg", "JPEG" }, { "jpeg", "JPEG" }, { "png", "PNG" }, { "webp", "WEBP" },
        { "gif", "GIF" }, { "bmp", "BMP" }, { "heic", "HEIF" }, { "heif", "HEIF" },
        { "avif", "AVIF" },
    };
    const char *dot = strrchr(name, '.');
    for (size_t i = 0; dot && i < sizeof known / sizeof *known; i++)
        if (!strcasecmp(dot + 1, known[i][0])) return known[i][1];
    return NULL;
}

static int by_name(const void *x, const void *y)               /* folders first */
{
    const entry *a = x, *b = y;
    if (a->folder != b->folder) return b->folder - a->folder;
    return strcasecmp(a->name, b->name);
}

static int is_folder(const char *dir, const struct dirent *d)
{
    if (d->d_type != DT_UNKNOWN) return d->d_type == DT_DIR;
    char path[PATH + 256];                      /* the file system did not say: try it */
    snprintf(path, sizeof path, "%s/%s", dir, d->d_name);
    DIR *sub = opendir(path);
    if (sub) closedir(sub);
    return sub != NULL;
}

/* The image files in dir, and its folders too if folders is set, sorted by name; -1 if dir
   cannot be read. Without the permission, Android shows the folders but not the images. */
static int scan(const char *dir, int folders, list *out)
{
    free(out->e);
    out->e = NULL;
    out->n = 0;
    DIR *d = opendir(dir);
    if (!d) return -1;
    int cap = 0;
    for (struct dirent *de; (de = readdir(d)); ) {
        if (de->d_name[0] == '.') continue;                     /* ., .. and hidden ones */
        int f = is_folder(dir, de);
        if ((f ? !folders : !format_of(de->d_name)) || strlen(de->d_name) >= sizeof out->e->name)
            continue;
        if (out->n == cap) {
            entry *more = realloc(out->e, (size_t)(cap = cap ? 2 * cap : 64) * sizeof *more);
            if (!more) break;
            out->e = more;
        }
        snprintf(out->e[out->n].name, sizeof out->e->name, "%s", de->d_name);
        out->e[out->n++].folder = f;
    }
    closedir(d);
    if (out->n) qsort(out->e, (size_t)out->n, sizeof *out->e, by_name);
    return out->n;
}

/* ------------------------------------------------------------------ previews */

/* The browser's small images, the latest N_THUMBS shown. Drawing a row without one starts a
   job: a thread reads and decodes the file, and hands the job back through a pipe to the main
   thread, the only one to touch thumbs. At most N_JOBS run, and a redraw after each starts the
   next, so rows scrolled past quickly are never decoded. */
#define N_THUMBS 96                     /* more than a screen has rows */
#define N_JOBS 3
enum { THUMB_NONE, THUMB_LOADING, THUMB_READY, THUMB_FAILED };
typedef struct {
    char path[PATH + 256];
    int state;
    unsigned used;                      /* when it was last drawn: the oldest makes room */
    capk_canvas img;
} thumb;
static thumb thumbs[N_THUMBS];
static unsigned thumb_clock;
static int jobs;

typedef struct { char path[PATH + 256]; int side, ms; capk_canvas img; } job;

static thumb *find_thumb(const char *path)
{
    for (int i = 0; i < N_THUMBS; i++)
        if (thumbs[i].state != THUMB_NONE && !strcmp(thumbs[i].path, path)) return &thumbs[i];
    return NULL;
}

static void thumb_worker(void *arg)            /* img.px stays NULL if it does not decode */
{
    job *j = arg;
    int64_t t0 = capk_now_ns();
    size_t size;
    void *data = capk_load(app, j->path, &size);
    if (data) capk_image_decode(data, size, j->side, j->side, &j->img);
    free(data);
    j->ms = (int)((capk_now_ns() - t0) / 1000000);
}

static void on_thumb(void *data)
{
    job *j = data;
    jobs--;
    thumb *t = find_thumb(j->path);
    if (t && t->state == THUMB_LOADING) {
        t->state = j->img.px ? THUMB_READY : THUMB_FAILED;
        t->img = j->img;
        LOGI("view: preview of %s %dx%d in %d ms", strrchr(j->path, '/') + 1, t->img.w, t->img.h, j->ms);
    } else {
        capk_image_free(&j->img);           /* forgotten meanwhile */
    }
    free(j);
    if (kept.browsing) capk_redraw(app);
}

/* the preview of the image at path, started if it is new; NULL while too many are under way */
static thumb *get_thumb(capk_app *a, const char *path)
{
    thumb *t = find_thumb(path);
    if (!t) {
        if (jobs >= N_JOBS) return NULL;
        for (int i = 0; i < N_THUMBS; i++)      /* a free one (used 0), or the oldest */
            if (thumbs[i].state != THUMB_LOADING && (!t || thumbs[i].used < t->used)) t = &thumbs[i];
        job *j = calloc(1, sizeof *j);
        if (!j) return NULL;
        capk_image_free(&t->img);
        snprintf(t->path, sizeof t->path, "%s", path);
        snprintf(j->path, sizeof j->path, "%s", path);
        j->side = thumb_side(a);
        if (!capk_thread(thumb_worker, on_thumb, j)) {
            t->state = THUMB_LOADING;
            jobs++;
        } else {
            t->state = THUMB_FAILED;
            free(j);
        }
    }
    t->used = ++thumb_clock;
    return t;
}

static void forget_thumbs(void)
{
    for (int i = 0; i < N_THUMBS; i++) {
        capk_image_free(&thumbs[i].img);
        thumbs[i].state = THUMB_NONE;
        thumbs[i].used = 0;
    }
}

/* ------------------------------------------------------------------ the image and the view */

static int count(void) { return kept.folder[0] ? pics.n : N_SAMPLES; }
static const char *name_at(int i) { return kept.folder[0] ? pics.e[i].name : samples[i]; }

static void load(capk_app *a)
{
    if (!count()) kept.folder[0] = 0;                           /* the folder is gone */
    if (kept.index < 0 || kept.index >= count()) kept.index = 0;
    const char *name = name_at(kept.index);
    char path[sizeof loaded];
    snprintf(path, sizeof path, "%s/%s", kept.folder, name);
    if (!strcmp(path, loaded)) return;
    capk_anim_close(anim);
    anim = NULL;
    img = (capk_canvas){ NULL, 0, 0, 0 };
    snprintf(loaded, sizeof loaded, "%s", path);
    snprintf(kept.file, sizeof kept.file, "%s", name);
    size_t size;
    void *data = kept.folder[0] ? capk_load(a, path, &size) : capk_asset(a, name, &size);
    if (!data) { LOGE("view: cannot read %s", path); return; }
    int64_t t0 = capk_now_ns();
    anim = capk_anim_open(a, data, size, MAX_SIDE, MAX_SIDE);
    int ms = (int)((capk_now_ns() - t0) / 1000000);
    free(data);
    if (!anim) { LOGE("view: %s did not decode", name); return; }
    img = *capk_anim_frame(anim);
    LOGI("view: %s %s %dx%d decoded in %d ms%s", name, format_of(name), img.w, img.h, ms,
         capk_anim_animated(anim) ? ", animated" : "");
}

static void go(capk_app *a, int index)
{
    int n = count();
    kept.index = n ? (index % n + n) % n : 0;
    kept.zoom = 1;
    kept.cx = kept.cy = 0.5f;
    load(a);
    capk_redraw(a);
}

/* the images of folder (STORAGE/...) or, with folder "", the samples; then the one named */
static void open_folder(capk_app *a, const char *folder, const char *name)
{
    char f[PATH];
    snprintf(f, sizeof f, "%s", folder);
    snprintf(kept.folder, sizeof kept.folder, "%s", f);
    int index = 0;
    if (f[0]) scan(f, 0, &pics);
    for (int i = 0; i < count(); i++)
        if (!strcmp(name_at(i), name)) index = i;
    go(a, index);
}

/* ------------------------------------------------------------------ from and to other apps */

static void share(capk_app *a)
{
    char path[sizeof loaded];
    int ok = 0;
    if (kept.folder[0]) {
        snprintf(path, sizeof path, "%s", loaded);
        ok = 1;
    } else {                                    /* a sample is in the APK: share a copy */
        size_t size;
        snprintf(path, sizeof path, "%s", name_at(kept.index));
        void *d = capk_asset(a, path, &size);
        ok = d && !capk_save(a, path, d, size);
        free(d);
    }
    if (!ok || capk_share_file(a, path)) capk_toast(a, "It could not be shared");
}

/* the ending that the file should have, by its first bytes: the browser and load() go by names */
static const char *ending(const unsigned char *d, size_t n)
{
    static const char *const heif[] = { "ftyphei", "ftyphev", "ftypmif1", "ftypmsf1" };
    if (n >= 4 && !memcmp(d, "\x89PNG", 4)) return "png";
    if (n >= 4 && !memcmp(d, "GIF8", 4)) return "gif";
    if (n >= 2 && !memcmp(d, "BM", 2)) return "bmp";
    if (n >= 12 && !memcmp(d + 8, "WEBP", 4)) return "webp";
    if (n >= 12 && !memcmp(d + 4, "ftypavi", 7)) return "avif";
    for (size_t i = 0; n >= 12 && i < sizeof heif / sizeof *heif; i++)
        if (!memcmp(d + 4, heif[i], strlen(heif[i]))) return "heic";
    return "jpg";
}

/* the image another app shared or opened with this one, copied to the folder "opened" and shown */
static int take_opened(capk_app *a)
{
    char name[200], dir[PATH], path[PATH + 256];
    int in = capk_opened_file(a, name, sizeof name);
    if (in == -1) return 0;
    snprintf(dir, sizeof dir, "%s/opened", a->activity->internalDataPath);
    mkdir(dir, 0700);
    if (scan(dir, 0, &pics) > 0)
        for (int i = 0; i < pics.n; i++) {
            snprintf(path, sizeof path, "%s/%s", dir, pics.e[i].name);
            unlink(path);
        }
    static unsigned char part[1 << 16];
    ssize_t got = in < 0 ? -1 : read(in, part, sizeof part);
    int out = -1;
    if (got > 0) {
        for (char *p = name; *p; p++) if (*p == '/' || (p == name && *p == '.')) *p = '_';
        if (!format_of(name)) {
            size_t n = capk_utf8_start(name, strlen(name) < 190 ? strlen(name) : 190);
            snprintf(name + n, sizeof name - n, ".%s", ending(part, (size_t)got));
        }
        snprintf(path, sizeof path, "%s/%s", dir, name);
        out = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    }
    int ok = out >= 0;
    for (; ok && got > 0; got = read(in, part, sizeof part))
        for (ssize_t k = 0, w; ok && k < got; k += w) if ((w = write(out, part + k, (size_t)(got - k))) <= 0) ok = 0;
    if (got < 0) ok = 0;
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    if (out >= 0 && !ok) unlink(path);
    if (!ok) { capk_toast(a, "That picture could not be opened"); return 0; }
    LOGI("view: another app's picture, %s", name);
    kept.browsing = 0;
    loaded[0] = 0;                              /* another one may have had the same name */
    open_folder(a, dir, name);
    return 1;
}

/* ------------------------------------------------------------------ the browser */

static int visible_rows(capk_app *a) { return view(a).h / row_h(a); }

static void clamp_scroll(capk_app *a)
{
    float most = (float)rows.n - (float)view(a).h / row_h(a);
    if (kept.scroll > most) kept.scroll = most;
    if (kept.scroll < 0) kept.scroll = 0;
}

/* open the browser on dir, read afresh (an image may have come, or the permission) */
static void browse(capk_app *a, const char *dir)
{
    char d[PATH];
    snprintf(d, sizeof d, "%s", dir);
    if (strcmp(d, kept.dir)) kept.scroll = 0;
    snprintf(kept.dir, sizeof kept.dir, "%s", d);
    kept.browsing = 1;
    allowed = capk_permission(a, MAY_READ, 0);
    if (scan(kept.dir, 1, &rows) < 0 && strcmp(kept.dir, STORAGE)) {     /* gone: the top */
        snprintf(kept.dir, sizeof kept.dir, "%s", STORAGE);
        kept.scroll = 0;
        scan(kept.dir, 1, &rows);
    }
    int folders = 0;
    while (folders < rows.n && rows.e[folders].folder) folders++;
    LOGI("view: browsing %s, %d folders and %d images%s", kept.dir, folders, rows.n - folders,
         allowed ? "" : ", not allowed");
    clamp_scroll(a);
    capk_redraw(a);
}

static void close_browser(capk_app *a) { kept.browsing = 0; capk_redraw(a); }

static void up(capk_app *a)                     /* to the parent folder; at the top, close */
{
    if (!strcmp(kept.dir, STORAGE)) { close_browser(a); return; }
    char d[PATH];
    snprintf(d, sizeof d, "%s", kept.dir);
    char *slash = strrchr(d, '/');
    if (slash) *slash = 0;
    browse(a, d);
}

static void pick(capk_app *a, int i)            /* a row tapped */
{
    if (i < 0 || i >= rows.n) return;
    char path[PATH];
    if (snprintf(path, sizeof path, "%s/%s", kept.dir, rows.e[i].name) >= (int)sizeof path) return;
    if (rows.e[i].folder) { browse(a, path); return; }
    kept.browsing = 0;
    open_folder(a, kept.dir, rows.e[i].name);
}

static void on_lifecycle(int resumed)           /* back from the permission dialog, say */
{
    if (!resumed) return;
    forget_thumbs();                            /* another app may have changed the files */
    if (kept.browsing) browse(app, kept.dir);
}

/* screen pixels per image pixel when the image fits the view */
static float fit(capk_app *a)
{
    capk_box v = view(a);
    if (!img.px) return 1;
    float fx = (float)v.w / img.w, fy = (float)v.h / img.h;
    return fx < fy ? fx : fy;
}
static float max_zoom(capk_app *a)              /* up to 8 screen pixels per image pixel */
{
    float z = 8 / fit(a);
    return z > 4 ? z : 4;
}

/* Keep the zoom in range, and the view on the image: a side smaller than the view is
   centered, a bigger one covers it. */
static void clamp(capk_app *a)
{
    if (kept.zoom < 1) kept.zoom = 1;
    if (kept.zoom > max_zoom(a)) kept.zoom = max_zoom(a);
    if (!img.px) return;
    capk_box v = view(a);
    float s = fit(a) * kept.zoom;
    float hw = v.w / (2 * s * img.w), hh = v.h / (2 * s * img.h);   /* half the view, 0..1 */
    kept.cx = hw >= 0.5f ? 0.5f : kept.cx < hw ? hw : kept.cx > 1 - hw ? 1 - hw : kept.cx;
    kept.cy = hh >= 0.5f ? 0.5f : kept.cy < hh ? hh : kept.cy > 1 - hh ? 1 - hh : kept.cy;
}

/* zoom to z, keeping the image point under screen x, y where it is */
static void zoom_at(capk_app *a, float z, float x, float y)
{
    if (!img.px) return;
    capk_box v = view(a);
    float s0 = fit(a) * kept.zoom;
    float ix = kept.cx + (x - (v.x + v.w / 2.0f)) / (s0 * img.w);
    float iy = kept.cy + (y - (v.y + v.h / 2.0f)) / (s0 * img.h);
    kept.zoom = z;
    clamp(a);
    float s1 = fit(a) * kept.zoom;
    kept.cx = ix - (x - (v.x + v.w / 2.0f)) / (s1 * img.w);
    kept.cy = iy - (y - (v.y + v.h / 2.0f)) / (s1 * img.h);
    clamp(a);
    capk_redraw(a);
}

static void pan(capk_app *a, float dx, float dy)
{
    if (!img.px) return;
    float s = fit(a) * kept.zoom;
    kept.cx -= dx / (s * img.w);
    kept.cy -= dy / (s * img.h);
    clamp(a);
    capk_redraw(a);
}

static int fitted(void) { return kept.zoom < 1.001f; }

void app_init(capk_app *a)
{
    app = a;
    int restored = capk_keep(a, &kept, sizeof kept);
    capk_on_lifecycle(on_lifecycle);
    kept.folder[sizeof kept.folder - 1] = kept.dir[sizeof kept.dir - 1] = 0;
    kept.file[sizeof kept.file - 1] = 0;
    if (!restored && take_opened(a)) return;
    float zoom = kept.zoom, cx = kept.cx, cy = kept.cy;
    open_folder(a, kept.folder, kept.file);             /* it may have changed meanwhile */
    kept.zoom = zoom; kept.cx = cx; kept.cy = cy;
    if (kept.browsing) browse(a, kept.dir[0] ? kept.dir : STORAGE);
}

/* ------------------------------------------------------------------ draw */

typedef struct { uint32_t bar, key, ink, dim, check_a, check_b; } palette;
static const palette light = {
    RGB(236, 238, 242), RGB(214, 218, 226), RGB(30, 34, 44), RGB(100, 106, 120),
    RGB(250, 250, 252), RGB(226, 228, 234),
};
static const palette dark = {
    RGB(24, 26, 32), RGB(48, 52, 62), RGB(232, 234, 240), RGB(150, 156, 170),
    RGB(44, 46, 52), RGB(34, 36, 42),
};

static float swipe;                     /* a swipe in progress, at fit: the image follows it */

/* the top bar: a name and a line under it, and the theme button */
static void top(capk_app *a, capk_canvas *c, const palette *p, const char *name, const char *info)
{
    int s = scale(a);
    capk_box t = top_bar(a), safe = capk_safe(a);
    capk_rect(c, t.x, t.y, t.w, t.h, p->bar);
    int m = capk_dp(a, 12), tx = safe.x + m, line = (bar_h(a) - 2 * 7 * s - 3 * s) / 2;
    int room = theme_box(a).x - tx - m;
    capk_text(c, tx, safe.y + line, capk_text_fit(s, 1, room, name), p->ink, name);
    capk_text(c, tx, safe.y + line + 7 * s + 3 * s, capk_text_fit(s, 1, room, info), p->dim, info);
    capk_theme_button(c, a, theme_box(a), s, p->key, p->ink);
}

/* a row's picture, in the square b: a folder, or the image's preview, fitted */
static void draw_thumb(capk_app *a, capk_canvas *c, const palette *p, capk_box b, const entry *e)
{
    if (e->folder) {
        int w = b.w * 3 / 4, h = b.w / 2, x = b.x + (b.w - w) / 2, y = b.y + (b.h - h) / 2;
        capk_rect(c, x, y - b.h / 12, w * 2 / 5, b.h / 12, p->dim);          /* its tab */
        capk_rect(c, x, y, w, h, p->dim);
        return;
    }
    char path[PATH + 256];
    snprintf(path, sizeof path, "%s/%s", kept.dir, e->name);
    const thumb *t = get_thumb(a, path);
    capk_rect(c, b.x, b.y, b.w, b.h, p->check_b);
    if (t && t->state == THUMB_READY) {
        float fx = (float)b.w / t->img.w, fy = (float)b.h / t->img.h, f = fx < fy ? fx : fy;
        int w = (int)lroundf(t->img.w * f), h = (int)lroundf(t->img.h * f);
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        capk_image_draw(c, &t->img, b.x + (b.w - w) / 2, b.y + (b.h - h) / 2, w, h);
    } else if (t && t->state == THUMB_FAILED) {
        capk_text_center(c, b, scale(a), p->dim, "?");
    }
}

static void draw_browser(capk_app *a, capk_canvas *c, const palette *p)
{
    int s = scale(a), rh = row_h(a), m = capk_dp(a, 16);
    capk_box v = view(a), safe = capk_safe(a);
    capk_rect(c, v.x, v.y, v.w, v.h, p->check_a);
    clamp_scroll(a);
    capk_access_list(c, v, kept.scroll * (float)rh, (float)(rows.n * rh - v.h));
    int first = (int)kept.scroll;
    for (int i = first; allowed && i < rows.n && i <= first + visible_rows(a) + 1; i++) {
        int y = v.y + (int)lroundf((i - kept.scroll) * rh);
        capk_box r = { safe.x, y, safe.w, rh };
        char label[260];
        snprintf(label, sizeof label, "%s%s", rows.e[i].name, rows.e[i].folder ? "/" : "");
        capk_button(c, r, s, p->check_a, p->check_a, label);   /* a tap target, for tests too */
        capk_rect(c, r.x + m, y + rh - capk_dp(a, 1), r.w - 2 * m, capk_dp(a, 1), p->key);
        int side = thumb_side(a), tx = r.x + 2 * m + side;
        capk_box pic = { r.x + m, y + (rh - side) / 2, side, side };
        draw_thumb(a, c, p, pic, &rows.e[i]);
        int ts = capk_text_fit(s, 1, r.x + r.w - m - tx, label);
        capk_text(c, tx, y + (rh - 7 * ts) / 2, ts, rows.e[i].folder ? p->ink : p->dim, label);
    }
    if (!allowed) {
        capk_box msg = { safe.x + m, v.y + v.h / 2 - capk_dp(a, 96), safe.w - 2 * m, capk_dp(a, 80) };
        capk_text_wrap(c, msg, s, p->ink, "VIEW NEEDS YOUR PERMISSION TO SEE THE IMAGES HERE. "
                       "IF NOTHING ASKS, ALLOW PHOTOS IN THE APP'S SETTINGS.", NULL, NULL);
        capk_button(c, allow_box(a), s, p->key, p->ink, "ALLOW");
    } else if (!rows.n) {
        capk_text_center(c, v, s, p->dim, "NO FOLDERS OR IMAGES HERE");
    }

    const char *slash = strrchr(kept.dir, '/');
    char info[64];
    int folders = 0;
    while (folders < rows.n && rows.e[folders].folder) folders++;
    snprintf(info, sizeof info, "%d FOLDER%s, %d IMAGE%s", folders, folders == 1 ? "" : "S",
             rows.n - folders, rows.n - folders == 1 ? "" : "S");
    top(a, c, p, !strcmp(kept.dir, STORAGE) || !slash ? "STORAGE" : slash + 1, info);
    capk_box b = bottom_bar(a);
    capk_rect(c, b.x, b.y, b.w, b.h, p->bar);
    int top_folder = !strcmp(kept.dir, STORAGE);
    capk_button(c, button(a, 0, 3), s, p->key, top_folder ? p->dim : p->ink, "UP");
    capk_button(c, button(a, 1, 3), s, p->key, p->ink, "SAMPLES");
    capk_button(c, button(a, 2, 3), s, p->key, p->ink, "CLOSE");
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    int s = scale(a);
    if (kept.browsing) { draw_browser(a, c, p); return; }
    clamp(a);

    capk_box v = view(a);
    int sq = capk_dp(a, 12);                        /* the checkerboard, fixed to the view */
    for (int y = v.y; y < v.y + v.h; y += sq)
        for (int x = v.x; x < v.x + v.w; x += sq)
            capk_rect(c, x, y, sq, sq, ((x - v.x) / sq + (y - v.y) / sq) % 2 ? p->check_b : p->check_a);
    if (anim) {
        capk_anim_frame(anim);                      /* on to the next frame, when it is time */
        float sc = fit(a) * kept.zoom;
        int w = (int)lroundf(img.w * sc), h = (int)lroundf(img.h * sc);
        int x = (int)lroundf(v.x + v.w / 2.0f - kept.cx * w + swipe);
        int y = (int)lroundf(v.y + v.h / 2.0f - kept.cy * h);
        capk_image_draw(c, &img, x, y, w, h);
    } else {
        capk_text_center(c, v, s, p->ink, "CANNOT OPEN THIS ONE");
    }

    /* the bars, over an image that reaches under them */
    char info[64], name[300];
    const char *file = name_at(kept.index), *format = format_of(file);
    snprintf(name, sizeof name, "%d/%d %s", kept.index + 1, count(), file);
    if (img.px)
        snprintf(info, sizeof info, "%s %dx%d%s AT %d%%", format, img.w, img.h,
                 capk_anim_animated(anim) ? " ANIMATED" : "", (int)lroundf(fit(a) * kept.zoom * 100));
    else
        snprintf(info, sizeof info, "%s", format);
    top(a, c, p, name, info);
    capk_box b = bottom_bar(a);
    capk_rect(c, b.x, b.y, b.w, b.h, p->bar);
    capk_access(c, v, CAPK_PICTURE, file);
    capk_button_fit(c, a, button(a, 0, 5), s, p->key, p->ink, "PREV");
    capk_button_fit(c, a, button(a, 1, 5), s, p->key, p->ink, "OPEN");
    capk_button_fit(c, a, button(a, 2, 5), s, p->key, p->ink, "SHARE");
    capk_button_fit(c, a, button(a, 3, 5), s, p->key, p->ink, fitted() ? "1:1" : "FIT");
    capk_access_is(0, fitted() ? "Zoom to 1 to 1" : "Fit to the screen");
    capk_button_fit(c, a, button(a, 4, 5), s, p->key, p->ink, "NEXT");
}

/* ------------------------------------------------------------------ input */

static void toggle_zoom(capk_app *a, float x, float y)     /* FIT, 1:1, double tap */
{
    float one = 1 / fit(a);                                 /* the zoom of 1:1 pixels */
    zoom_at(a, fitted() ? (one > 1.5f ? one : 3) : 1, x, y);
}

static void open_browser(capk_app *a)          /* OPEN: where the image is, or was last */
{
    int shared = !strncmp(kept.folder, STORAGE, strlen(STORAGE));     /* not the samples, or another app's */
    browse(a, shared ? kept.folder : kept.dir[0] ? kept.dir : STORAGE);
    if (!allowed) capk_permission(a, MAY_READ, 1);
}

static void scroll_by(capk_app *a, float rows_down)
{
    kept.scroll += rows_down;
    clamp_scroll(a);
    capk_redraw(a);
}

static int key(capk_app *a, const AInputEvent *e)
{
    int code = AKeyEvent_getKeyCode(e), down = AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN;
    if (kept.browsing) {                    /* BACK goes up a folder, and from the top closes */
        if (code == AKEYCODE_BACK) { if (!down) up(a); return 1; }
        if (!down) return 0;
        float page = visible_rows(a) > 1 ? visible_rows(a) - 1 : 1;
        switch (code) {
        case AKEYCODE_DPAD_UP:   scroll_by(a, -1); break;
        case AKEYCODE_DPAD_DOWN: scroll_by(a, 1); break;
        case AKEYCODE_PAGE_UP:   scroll_by(a, -page); break;
        case AKEYCODE_PAGE_DOWN: case AKEYCODE_SPACE: scroll_by(a, page); break;
        default: return 0;
        }
        return 1;
    }
    if (!down) return 0;
    capk_box v = view(a);
    float mx = v.x + v.w / 2.0f, my = v.y + v.h / 2.0f, step = capk_dp(a, 48);
    switch (code) {
    case AKEYCODE_DPAD_LEFT:  if (fitted()) go(a, kept.index - 1); else pan(a, step, 0); break;
    case AKEYCODE_DPAD_RIGHT: if (fitted()) go(a, kept.index + 1); else pan(a, -step, 0); break;
    case AKEYCODE_DPAD_UP:    pan(a, 0, step); break;
    case AKEYCODE_DPAD_DOWN:  pan(a, 0, -step); break;
    case AKEYCODE_PAGE_UP:    go(a, kept.index - 1); break;
    case AKEYCODE_PAGE_DOWN: case AKEYCODE_SPACE: go(a, kept.index + 1); break;
    case AKEYCODE_PLUS: case AKEYCODE_EQUALS: case AKEYCODE_NUMPAD_ADD:
        zoom_at(a, kept.zoom * 1.25f, mx, my); break;
    case AKEYCODE_MINUS: case AKEYCODE_NUMPAD_SUBTRACT:
        zoom_at(a, kept.zoom / 1.25f, mx, my); break;
    case AKEYCODE_0: toggle_zoom(a, mx, my); break;
    default: return 0;
    }
    return 1;
}

/* the gesture in progress */
static struct {
    int on;                             /* a finger is down in the view */
    float last_x, last_y, start_x, start_y;     /* the first finger */
    int pinch;                          /* two fingers: zooming */
    float dist0, zoom0;                 /* at the pinch's start */
    int64_t last_tap;                   /* ns: for a double tap */
    float tap_x, tap_y;
    int moved;
} g;

static float spread(const AInputEvent *e, float *mx, float *my)   /* fingers 0 and 1 */
{
    float x0 = AMotionEvent_getX(e, 0), y0 = AMotionEvent_getY(e, 0);
    float x1 = AMotionEvent_getX(e, 1), y1 = AMotionEvent_getY(e, 1);
    *mx = (x0 + x1) / 2;
    *my = (y0 + y1) / 2;
    return hypotf(x1 - x0, y1 - y0);
}

/* the browser: a drag scrolls it, a tap opens a row */
static int browser_input(capk_app *a, const AInputEvent *e)
{
    int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0), rh = (float)row_h(a);
    if (action == AMOTION_EVENT_ACTION_SCROLL) {
        scroll_by(a, -3 * AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_VSCROLL, 0));
        return 1;
    }
    if (action == AMOTION_EVENT_ACTION_DOWN) {
        g.on = 0;
        if (capk_inside(theme_box(a), x, y)) capk_set_theme(a, a->theme + 1);
        else if (capk_inside(button(a, 0, 3), x, y)) { if (strcmp(kept.dir, STORAGE)) up(a); }
        else if (capk_inside(button(a, 1, 3), x, y)) { kept.browsing = 0; open_folder(a, "", ""); }
        else if (capk_inside(button(a, 2, 3), x, y)) close_browser(a);
        else if (!allowed) { if (capk_inside(allow_box(a), x, y)) capk_permission(a, MAY_READ, 1); }
        else if (capk_inside(view(a), x, y)) { g.on = 1; g.moved = 0; g.start_y = g.last_y = y; }
        return 1;
    }
    if (!g.on) return 1;
    if (action == AMOTION_EVENT_ACTION_MOVE) {
        if (fabsf(y - g.start_y) > capk_dp(a, 8)) g.moved = 1;
        if (g.moved) scroll_by(a, -(y - g.last_y) / rh);
        g.last_y = y;
    } else if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) {
        g.on = 0;
        if (!g.moved && action == AMOTION_EVENT_ACTION_UP)
            pick(a, (int)floorf(kept.scroll + (y - view(a).y) / rh));
    }
    return 1;
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) return key(a, e);
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    if (kept.browsing) return browser_input(a, e);
    int32_t act = AMotionEvent_getAction(e);
    int action = act & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);

    if (action == AMOTION_EVENT_ACTION_SCROLL) {                     /* a mouse wheel */
        float notches = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_VSCROLL, 0);
        if (notches) zoom_at(a, kept.zoom * powf(1.25f, notches), x, y);
        return 1;
    }
    if (action == AMOTION_EVENT_ACTION_DOWN) {
        g.on = 0;
        if (capk_inside(theme_box(a), x, y)) { capk_set_theme(a, a->theme + 1); return 1; }
        capk_box v = view(a);
        if (capk_inside(button(a, 0, 5), x, y)) go(a, kept.index - 1);
        else if (capk_inside(button(a, 1, 5), x, y)) open_browser(a);
        else if (capk_inside(button(a, 2, 5), x, y)) share(a);
        else if (capk_inside(button(a, 3, 5), x, y)) toggle_zoom(a, v.x + v.w / 2.0f, v.y + v.h / 2.0f);
        else if (capk_inside(button(a, 4, 5), x, y)) go(a, kept.index + 1);
        if (!capk_inside(v, x, y)) return 1;
        int64_t now = AMotionEvent_getEventTime(e);
        if (now - g.last_tap < 300000000LL && hypotf(x - g.tap_x, y - g.tap_y) < capk_dp(a, 40)) {
            toggle_zoom(a, x, y);
            g.last_tap = 0;
            return 1;
        }
        g.on = 1; g.pinch = 0; g.moved = 0;
        g.last_x = g.start_x = x; g.last_y = y;
        g.last_tap = now; g.tap_x = x; g.tap_y = y;
        return 1;
    }
    if (!g.on) return 1;
    if (action == AMOTION_EVENT_ACTION_POINTER_DOWN && AMotionEvent_getPointerCount(e) >= 2) {
        float mx, my;
        g.dist0 = spread(e, &mx, &my);
        g.zoom0 = kept.zoom;
        g.pinch = 1; g.moved = 1;
        g.last_x = mx; g.last_y = my;
        swipe = 0;
    } else if (action == AMOTION_EVENT_ACTION_MOVE) {
        if (g.pinch && AMotionEvent_getPointerCount(e) >= 2) {
            float mx, my, d = spread(e, &mx, &my);
            pan(a, mx - g.last_x, my - g.last_y);                    /* the fingers move it */
            if (g.dist0 > 0) zoom_at(a, g.zoom0 * d / g.dist0, mx, my); /* and spread it */
            g.last_x = mx; g.last_y = my;
        } else if (!g.pinch) {
            if (fabsf(x - g.start_x) > capk_dp(a, 8)) g.moved = 1;
            if (fitted()) swipe = x - g.start_x;
            else pan(a, x - g.last_x, y - g.last_y);
            g.last_x = x; g.last_y = y;
            capk_redraw(a);
        }
    } else if (action == AMOTION_EVENT_ACTION_POINTER_UP) {
        /* back to one finger: it pans from where it is, whichever one lifted */
        int up = (act & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
        int left = up == 0 ? 1 : 0;
        g.pinch = 0;
        g.last_x = g.start_x = AMotionEvent_getX(e, left);
        g.last_y = AMotionEvent_getY(e, left);
    } else if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) {
        g.on = 0;
        if (g.moved) g.last_tap = 0;                                 /* a drag is not a tap */
        if (swipe && action == AMOTION_EVENT_ACTION_UP && fabsf(swipe) > view(a).w / 5.0f) {
            int dir = swipe < 0 ? 1 : -1;
            swipe = 0;
            go(a, kept.index + dir);
        } else {
            swipe = 0;
            capk_redraw(a);
        }
    }
    return 1;
}
