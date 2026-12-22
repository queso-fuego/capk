/* recorder: voice memos. RECORD starts one, which goes on with the screen off and the app closed, HOLD
 * stops for a while in it, and DONE ends it. The list has them all, the newest first; one that is tapped
 * can be played, shared, renamed and deleted, and its waveform shows where in it something was said.
 *
 * What is said goes at once into a stream file of the app's own, and at the end into an M4A file in
 * Recordings/capk, for other apps too. If the app is ended in between, by the phone or an empty battery,
 * the next start finishes that. sound.c has the threads that record and play. */
#include "sound.h"
#include "../music/controls.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ state */

#ifndef RECORDINGS
#define RECORDINGS "/storage/emulated/0/Recordings"     /* an app may write there without a permission */
#endif
#define DIR_NAME RECORDINGS "/capk"
#define MIC "android.permission.RECORD_AUDIO"
#define END ".m4a"
#define NAME 160                        /* a file's name */
#define PATH 512

enum { LIST, REC, MEMO };
static struct {                         /* survives a restart: see capk_keep */
    int screen;
    float y;                            /* the list, scrolled, in pixels */
    char name[NAME];                    /* MEMO: the file */
    int64_t ms;                         /* and where in it */
} kept;

static capk_app *app;
static capk_font *sans, *bold;
static capk_timer tick;                 /* redraws what moves */
static int pending;                     /* RECORD was pressed, and waits for the permission */

static struct {                         /* the recording; it outlives the activity */
    int on, held, ending;               /* ending: it is being written into its file */
    char name[NAME], stream[PATH];
} rec;

typedef struct { char name[NAME]; int64_t changed, ms; } entry;       /* ms -1: not known yet, -2: no sound */
static entry *list;
static int nlist, list_age;
static capk_scroll scroll;

static int64_t length;                  /* MEMO: ms */
static int sure, sliding;               /* DELETE was pressed once; a finger moves the place */
static char typed[NAME - 8];            /* the new name */
static int renaming;

static void path_of(char *path, const char *name) { snprintf(path, PATH, DIR_NAME "/%s", name); }

/* ------------------------------------------------------------------ the memos */

static int is_memo(const char *name)
{
    size_t n = strlen(name);
    return name[0] != '.' && n > strlen(END) && n < NAME && !strcmp(name + n - strlen(END), END);
}
static void bare(char *d, const char *name)             /* without its ending */
{
    snprintf(d, NAME, "%.*s", (int)(strlen(name) - strlen(END)), name);
}

static int64_t changed_at(const char *path)
{
    struct statx st;
    return statx(AT_FDCWD, path, 0, STATX_MTIME, &st) ? 0 : st.stx_mtime.tv_sec;
}

static int by_age(const void *a, const void *b)         /* the newest first */
{
    const entry *x = a, *y = b;
    if (x->changed != y->changed) return x->changed < y->changed ? 1 : -1;
    return strcmp(y->name, x->name);
}

/* how long they are, on a thread: opening each file takes a few ms */
typedef struct { int age, n; entry *e; } lengths;
static void read_lengths(void *data)
{
    lengths *l = data;
    char path[PATH];
    for (int i = 0; i < l->n; i++) {
        if (l->e[i].ms != -1) continue;
        path_of(path, l->e[i].name);
        l->e[i].ms = length_of(path);
        if (l->e[i].ms < 0) l->e[i].ms = -2;
    }
}
static void got_lengths(void *data)
{
    lengths *l = data;
    if (l->age == list_age) for (int i = 0; i < l->n; i++) list[i].ms = l->e[i].ms;
    free(l->e);
    free(l);
    capk_redraw(app);
}

static void list_files(void)
{
    entry *old = list;
    int nold = nlist, unknown = 0;
    list = NULL;
    nlist = 0;
    list_age++;
    DIR *d = opendir(DIR_NAME);
    for (struct dirent *e; d && (e = readdir(d)); ) {
        char path[PATH];
        if (!is_memo(e->d_name)) continue;
        if (nlist % 64 == 0) {
            entry *more = realloc(list, (size_t)(nlist + 64) * sizeof *list);
            if (!more) break;
            list = more;
        }
        entry *f = &list[nlist++];
        strcpy(f->name, e->d_name);
        path_of(path, f->name);
        f->changed = changed_at(path);
        f->ms = -1;
        for (int i = 0; i < nold; i++)          /* its length is known from the last time */
            if (old[i].changed == f->changed && !strcmp(old[i].name, f->name)) { f->ms = old[i].ms; break; }
        unknown += f->ms == -1;
    }
    if (d) closedir(d);
    free(old);
    if (nlist) qsort(list, (size_t)nlist, sizeof *list, by_age);
    LOGI("recorder: %d memos", nlist);
    lengths *l = unknown ? malloc(sizeof *l) : NULL;
    if (!l) return;
    *l = (lengths){ list_age, nlist, malloc((size_t)nlist * sizeof *list) };
    if (l->e) memcpy(l->e, list, (size_t)nlist * sizeof *list);
    if (!l->e || capk_thread(read_lengths, got_lengths, l)) { free(l->e); free(l); }
}

/* ------------------------------------------------------------------ the screens */

static void on_tick(void *data);

static void show(capk_app *a, int screen)
{
    if (renaming) capk_keyboard(a, 0, NULL);
    if (screen != MEMO) { play_close(a); peaks_of(NULL); }
    kept.screen = screen;
    capk_scroll_stop(a, &scroll);
    sure = renaming = sliding = 0;
    if (screen == LIST) list_files();
    on_tick(NULL);
    capk_redraw(a);
}

static void open_memo(capk_app *a, const char *name, int64_t ms)
{
    char path[PATH];
    if (name != kept.name) snprintf(kept.name, sizeof kept.name, "%s", name);
    path_of(path, kept.name);
    play_close(a);
    length = length_of(path);
    if (length < 0 || play_open(path)) {
        capk_toast(a, "That file could not be read");
        show(a, LIST);
        return;
    }
    play_seek(ms);
    peaks_of(path);
    LOGI("recorder: opened, %lld ms", (long long)length);
    show(a, MEMO);
}

/* ------------------------------------------------------------------ recording */

static const capk_canvas *notice_icon(void)
{
    static uint32_t px[48 * 48];
    static capk_canvas c = { px, 48, 48, 48 };
    uint32_t on = RGB(255, 255, 255);
    capk_circle(&c, 24, 22, 14, on);                    /* the bow, */
    capk_circle(&c, 24, 22, 10, 0);
    capk_rect(&c, 8, 6, 32, 16, 0);
    capk_rect(&c, 22, 34, 4, 9, on);
    capk_circle(&c, 24, 11, 7, on);                     /* and the microphone */
    capk_rect(&c, 17, 11, 15, 11, on);
    capk_circle(&c, 24, 22, 7, on);
    return &c;
}

static int tell(capk_app *a)
{
    capk_notice n = { .title = rec.held ? "The recording is on hold" : "Recording", .icon = notice_icon() };
    if (!rec.held) n.clock = capk_boot_ns() - rec_ms() * 1000000;
    return capk_record_background(a, &n);
}

/* a stream file into an M4A file, on a thread */
typedef struct { char from[PATH], name[NAME]; int bad, late; } finish;     /* late: from an app that was ended */
static void finish_work(void *data)
{
    finish *f = data;
    char part[PATH], path[PATH], stem[NAME], hidden[NAME + 1];
    mkdir(RECORDINGS, 0775);
    mkdir(DIR_NAME, 0775);
    bare(stem, f->name);
    /* under a hidden name until it is whole: if this is ended too, the next start does it again */
    snprintf(hidden, sizeof hidden, ".%s", f->name);
    path_of(part, hidden);
    f->bad = 1;
    int to = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0664);
    if (to < 0) { LOGE("recorder: cannot make %s: %s", part, strerror(errno)); return; }
    f->bad = capk_encode_m4a(open(f->from, O_RDONLY | O_CLOEXEC), to) != 0;
    path_of(path, f->name);
    for (int k = 2; k < 100 && !access(path, F_OK); k++) {
        snprintf(f->name, sizeof f->name, "%.*s %d" END, NAME - 12, stem, k);
        path_of(path, f->name);
    }
    if (!f->bad && rename(part, path)) { LOGE("recorder: rename: %s", strerror(errno)); f->bad = 1; }
    unlink(f->bad ? part : f->from);
}
static void finish_done(void *data)
{
    finish *f = data;
    char path[PATH];
    path_of(path, f->name);
    LOGI("recorder: %s %s", f->bad ? "could not be saved:" : f->late ? "saved late:" : "saved:", f->name);
    if (!f->bad) capk_media_scan(app, path);
    if (f->late) {
        if (!f->bad) capk_toast(app, "A recording that was cut short is saved");
        if (kept.screen == LIST) list_files();
    } else {
        rec.on = rec.ending = 0;
        if (f->bad) { capk_toast(app, "It could not be saved: is the phone full?"); show(app, LIST); }
        else if (app->activity) open_memo(app, f->name, 0);
        else kept.screen = LIST;
    }
    free(f);
    capk_redraw(app);
}
static void finish_it(const char *from, const char *name, int late)
{
    finish *f = calloc(1, sizeof *f);
    if (f) {
        snprintf(f->from, sizeof f->from, "%s", from);
        snprintf(f->name, sizeof f->name, "%s", name);
        f->late = late;
        if (!capk_thread(finish_work, finish_done, f)) return;
    }
    free(f);
    rec.on = rec.ending = 0;
}

/* streams of an app that was ended while it recorded */
static void finish_late(const char *dir)
{
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d)); ) {
        char path[PATH], name[NAME];
        size_t n = strlen(e->d_name);
        if (n < 5 || n >= NAME || strcmp(e->d_name + n - 4, ".aac")) continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        snprintf(name, sizeof name, "%.*s" END, (int)n - 4, e->d_name);
        struct statx st;
        if (!statx(AT_FDCWD, path, 0, STATX_SIZE, &st) && st.stx_size < 64) unlink(path);        /* nothing was said */
        else finish_it(path, name, 1);
    }
    if (d) closedir(d);
}

static void rec_over(int bad)                           /* the stream is closed */
{
    if (bad) LOGE("recorder: the end is missing");
    finish_it(rec.stream, rec.name, 0);
}

static void rec_begin(capk_app *a)
{
    char stem[40];
    time_t t = time(NULL);
    struct tm tm;
    if (rec.on) return;
    if (!capk_permission(a, MIC, 1)) { pending = 1; return; }
    play_close(a);
    localtime_r(&t, &tm);
    strftime(stem, sizeof stem, "%Y-%m-%d %H-%M-%S", &tm);
    snprintf(rec.name, sizeof rec.name, "%s" END, stem);
    snprintf(rec.stream, sizeof rec.stream, "%s/%s.aac", a->activity->internalDataPath, stem);
    if (rec_start(a, rec.stream, rec_over)) { capk_toast(a, "The microphone does not start"); return; }
    rec.on = 1;
    rec.held = rec.ending = 0;
    capk_audio_focus(a, 1);
    if (tell(a)) capk_toast(a, "It records only while the app is open");
    capk_permission(a, "android.permission.POST_NOTIFICATIONS", 1);
    LOGI("recorder: recording");
    show(a, REC);
}
static void rec_pause(capk_app *a)
{
    rec.held = !rec.held;
    rec_hold(rec.held);
    tell(a);
    LOGI("recorder: %s, %lld ms", rec.held ? "on hold" : "goes on", (long long)rec_ms());
    on_tick(NULL);
}
static void rec_finish(capk_app *a)
{
    rec.ending = 1;
    rec_stop(a);
    capk_record_background(a, NULL);
    capk_audio_focus(a, 0);
}

/* ------------------------------------------------------------------ one memo */

static void toggle_play(capk_app *a)
{
    int on = !play_on(a);
    if (on && play_ms() >= length) play_seek(0);
    play_go(a, on);
    LOGI("recorder: %s at %lld ms", on ? "plays" : "holds", (long long)play_ms());
    on_tick(NULL);
}

static void delete_memo(capk_app *a)
{
    char path[PATH];
    if (!sure) { sure = 1; return; }
    play_close(a);
    path_of(path, kept.name);
    if (unlink(path)) capk_toast(a, "It could not be deleted");
    else { LOGI("recorder: deleted"); capk_media_scan(a, path); }
    show(a, LIST);
}

static void share_memo(capk_app *a)
{
    char path[PATH];
    path_of(path, kept.name);
    if (capk_share_file(a, path)) capk_toast(a, "It could not be shared");
}

static capk_box name_box(capk_app *a);
static void rename_it(capk_app *a);
static capk_edit edit = { .text = typed, .size = sizeof typed, .box = name_box, .enter = rename_it };

static void ask_name(capk_app *a)
{
    char stem[NAME];
    play_go(a, 0);
    bare(stem, kept.name);
    snprintf(typed, sizeof typed, "%.*s", (int)sizeof typed - 1, stem);
    renaming = 1;
    capk_edit_select(a, &edit, 0, (int)strlen(typed));
    capk_keyboard(a, 1, &edit);
}
static void end_name(capk_app *a) { renaming = 0; capk_keyboard(a, 0, NULL); capk_redraw(a); }

static void rename_it(capk_app *a)
{
    char from[PATH], to[PATH], name[NAME];
    size_t n = strlen(typed);
    while (n && typed[n - 1] == ' ') typed[--n] = 0;
    const char *s = typed + strspn(typed, " ");
    snprintf(name, sizeof name, "%s" END, s);
    for (char *p = name; *p; p++) if (strchr("/\\:*?\"<>|", *p) || (unsigned char)*p < ' ') *p = '-';       /* what no storage takes */
    if (name[0] == '.') name[0] = '-';
    if (!*s || !strcmp(name, kept.name)) { end_name(a); return; }
    path_of(from, kept.name);
    path_of(to, name);
    if (!access(to, F_OK)) { capk_toast(a, "There is one with that name"); return; }
    if (rename(from, to)) { capk_toast(a, "That name does not work"); return; }
    LOGI("recorder: renamed to %s", name);
    capk_media_scan(a, from);
    capk_media_scan(a, to);
    int64_t ms = play_ms();
    end_name(a);
    open_memo(a, name, ms);
}

/* ------------------------------------------------------------------ layout */

typedef struct {
    capk_box left, title, theme;        /* left: MEMOS */
    capk_box rows, record;              /* LIST */
    capk_box name, wave, time, keys, keys2;
} layout;

static int scale(const capk_app *a) { return capk_dp(a, 2); }
static int row_h(const capk_app *a) { return capk_dp(a, 64); }
static int gap(const capk_app *a) { return capk_dp(a, 8); }

static layout lay(const capk_app *a)
{
    layout L = { 0 };
    int g = gap(a), bh = capk_dp(a, 44), kh = capk_dp(a, 56);
    capk_box S = capk_inset(capk_safe(a), g);
    int tw = CAPK_THEME_W * scale(a) + g;
    L.theme = (capk_box){ S.x + S.w - tw, S.y, tw, bh };
    L.title = (capk_box){ S.x, S.y, S.w - tw - g, bh };
    if (kept.screen == MEMO) L.left = (capk_box){ S.x, S.y, capk_dp(a, 96), bh };
    int y = S.y + bh + g, h = S.y + S.h - y;
    L.record = (capk_box){ S.x, S.y + S.h - kh, S.w, kh };
    L.rows = (capk_box){ S.x, y, S.w, L.record.y - g - y };
    int nh = capk_dp(a, 52), th = capk_dp(a, 64);
    capk_box side = { S.x, y, S.w, h };                 /* all but the waveform */
    if (S.w > S.h) {                                    /* that at the left, the rest beside it */
        int w = (S.w - 2 * g) / 2;
        side = (capk_box){ S.x + w + 2 * g, y, S.w - w - 2 * g, h };
        L.wave = (capk_box){ S.x, y, w, h };
        if (kh > (h - nh - 3 * g) / 3) kh = (h - nh - 3 * g) / 3;
        if (th > h - nh - 2 * kh - 3 * g) th = h - nh - 2 * kh - 3 * g;
    }
    L.name = (capk_box){ side.x, side.y, side.w, nh };
    L.keys2 = (capk_box){ side.x, side.y + side.h - kh, side.w, kh };
    L.keys = L.keys2;
    if (kept.screen == MEMO) L.keys.y -= kh + g;
    L.time = (capk_box){ side.x, L.keys.y - g - th, side.w, th };
    if (S.w <= S.h) {
        int top = L.name.y + nh + g;
        L.wave = (capk_box){ S.x, top, S.w, L.time.y - g - top };
        int most = capk_dp(a, 240);                     /* no higher than it is of use, in the middle */
        if (L.wave.h > most) { L.wave.y += (L.wave.h - most) / 2; L.wave.h = most; }
    }
    return L;
}

/* renaming: the field over the name, and its keys right under it, clear of the keyboard */
static capk_box name_frame(capk_app *a)
{
    layout L = lay(a);
    return (capk_box){ L.name.x, L.name.y, L.name.w, capk_dp(a, 48) };
}
static capk_box name_box(capk_app *a) { return capk_inset(name_frame(a), capk_dp(a, 10)); }
static capk_box name_key(capk_app *a, int i)
{
    capk_box f = name_frame(a);
    return capk_cell((capk_box){ f.x, f.y + f.h + gap(a), f.w, capk_dp(a, 48) }, i, 2, gap(a));
}

/* ------------------------------------------------------------------ draw */

typedef struct { uint32_t bg, face, line, ink, dim, key, wave, rest, rec, on_rec; } palette;
static const palette light = {
    .bg = RGB(243, 239, 242), .face = RGB(253, 251, 252), .line = RGB(226, 219, 225), .ink = RGB(44, 32, 48),
    .dim = RGB(116, 104, 120), .key = RGB(224, 215, 224), .wave = RGB(196, 60, 54), .rest = RGB(204, 192, 204),
    .rec = RGB(200, 52, 46), .on_rec = RGB(255, 255, 255),
};
static const palette dark = {
    .bg = RGB(22, 16, 25), .face = RGB(33, 25, 37), .line = RGB(52, 42, 57), .ink = RGB(240, 232, 240),
    .dim = RGB(160, 146, 164), .key = RGB(58, 46, 64), .wave = RGB(244, 100, 90), .rest = RGB(84, 70, 90),
    .rec = RGB(196, 50, 46), .on_rec = RGB(255, 255, 255),
};

static void middle(capk_canvas *c, capk_font *f, capk_box b, int px, uint32_t color, const char *s)
{
    while (px > 8 && capk_font_width(f, px, s) > b.w) px = px * 9 / 10;
    capk_font_text(c, f, b.x + (b.w - capk_font_width(f, px, s)) / 2, b.y + (b.h - capk_font_line(f, px)) / 2, px, color, s);
}

/* n bars across b, up and down from its middle; those before `played` in another color */
static void draw_wave(capk_canvas *c, const capk_app *a, const palette *p, capk_box b, const uint8_t *d, int n, int have, int played)
{
    capk_rect(c, b.x, b.y, b.w, b.h, p->face);
    int in = b.w - 2 * gap(a), x0 = b.x + gap(a), thin = capk_dp(a, 1);
    for (int i = 0; i < n; i++) {
        int x = x0 + in * i / n, w = x0 + in * (i + 1) / n - x;
        int h = i < have ? (b.h - 2 * gap(a)) * d[i] / 255 : 0;
        if (h < 2 * thin) h = 2 * thin;
        capk_rect(c, x, b.y + (b.h - h) / 2, w > 2 ? w - (w > 5 ? 2 : 1) : 1, h, i < played ? p->wave : p->rest);
    }
}

static void draw_list(capk_canvas *c, capk_app *a, const palette *p, const layout *L)
{
    int rh = row_h(a), big = capk_dp(a, 18), small = capk_dp(a, 14), pad = capk_dp(a, 8);
    capk_scroll_move(a, &scroll, &kept.y, nlist * rh - L->rows.h);
    if (!nlist) capk_font_text(c, sans, L->rows.x + pad, L->rows.y + pad, big, p->dim, "No memos yet");
    for (int i = (int)(kept.y / (float)rh); i < nlist; i++) {
        const entry *e = &list[i];
        capk_box r = { L->rows.x, L->rows.y + i * rh - (int)kept.y, L->rows.w, rh }, seen = capk_cross(r, L->rows);
        if (!seen.h) break;
        char name[NAME], when[64], len[24];
        bare(name, e->name);
        if (seen.h == rh) capk_button(c, seen, 1, p->bg, p->bg, name);  /* a tap target, for tests too */
        time_t t = (time_t)e->changed;
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(when, sizeof when, "%a, %e %b %Y, %H:%M", &tm);
        if (e->ms >= 0) clock_text(len, sizeof len, e->ms);
        else snprintf(len, sizeof len, "%s", e->ms == -1 ? "" : "?");
        int lw = capk_font_width(sans, big, len), y = r.y + (rh - capk_font_line(bold, big) - capk_font_line(sans, small)) / 2;
        capk_font_cut(c, bold, r.x + pad, y, r.w - lw - 3 * pad, big, p->ink, name);
        capk_font_text(c, sans, r.x + r.w - pad - lw, y, big, p->dim, len);
        capk_font_text(c, sans, r.x + pad, y + capk_font_line(bold, big), small, p->dim, when);
        capk_rect(c, r.x, r.y + rh - 1, r.w, 1, p->line);
    }
    /* what stands out over and under the list goes */
    capk_rect(c, 0, 0, a->width, L->rows.y, p->bg);
    capk_rect(c, 0, L->rows.y + L->rows.h, a->width, a->height, p->bg);
    capk_scroll_bar(c, a, kept.y, nlist * rh, L->rows, p->dim);
    char s[32];
    snprintf(s, sizeof s, "%d MEMO%s", nlist, nlist == 1 ? "" : "S");
    capk_text(c, L->title.x + pad, L->title.y + (L->title.h - 7 * scale(a)) / 2, scale(a), p->ink, s);
    capk_button(c, L->record, scale(a) * 3 / 2, p->rec, p->on_rec, "RECORD");
}

static void draw_rec(capk_canvas *c, const capk_app *a, const palette *p, const layout *L)
{
    char s[32], name[NAME];
    int bar = capk_dp(a, 6), n = (L->wave.w - 2 * gap(a)) / bar;
    uint8_t level[256] = { 0 };
    if (n > 256) n = 256;
    int have = rec_levels(level, n);
    if (have < n) {                                     /* the newest at the right */
        memmove(level + n - have, level, (size_t)have);
        memset(level, 0, (size_t)(n - have));
    }
    capk_text(c, L->title.x + gap(a), L->title.y + (L->title.h - 7 * scale(a)) / 2, scale(a), rec.held ? p->dim : p->rec,
              rec.ending ? "SAVING" : rec.held ? "ON HOLD" : "RECORDING");
    bare(name, rec.name);
    middle(c, bold, L->name, capk_dp(a, 20), p->ink, name);
    draw_wave(c, a, p, L->wave, level, n, n, rec.held ? 0 : n);
    clock_text(s, sizeof s, rec_ms());
    middle(c, bold, L->time, capk_dp(a, 48), p->ink, s);
    if (rec.ending) return;
    capk_button_fit(c, a, capk_cell(L->keys, 0, 2, gap(a)), scale(a) * 3 / 2, p->key, p->ink, rec.held ? "GO ON" : "HOLD");
    capk_button_fit(c, a, capk_cell(L->keys, 1, 2, gap(a)), scale(a) * 3 / 2, p->rec, p->on_rec, "DONE");
}

static void draw_memo(capk_canvas *c, capk_app *a, const palette *p, const layout *L)
{
    char s[64], at[24], all[24], name[NAME];
    int g = gap(a), sc = scale(a);
    int64_t ms = play_ms();
    kept.ms = ms;
    capk_button(c, L->left, sc, p->key, p->ink, "MEMOS");
    draw_wave(c, a, p, L->wave, peaks, PEAKS, peaks_done(), length ? (int)(ms * PEAKS / length) : 0);
    if (L->wave.h > 0) {                                /* the place in it */
        int x = L->wave.x + g + (length ? (int)((L->wave.w - 2 * g) * (ms > length ? length : ms) / length) : 0);
        capk_rect(c, x - capk_dp(a, 1), L->wave.y, capk_dp(a, 2), L->wave.h, p->ink);
    }
    clock_text(at, sizeof at, ms);
    clock_text(all, sizeof all, length);
    snprintf(s, sizeof s, "%s / %s", at, all);
    middle(c, bold, L->time, capk_dp(a, 32), p->ink, s);
    if (length && L->wave.h > 0)
        capk_access_slider(c, (capk_box){ L->wave.x + g, L->wave.y, L->wave.w - 2 * g, L->wave.h }, "Place in the memo", (float)ms / (float)length, s);
    if (renaming) {
        capk_box f = name_frame(a);
        capk_rect(c, f.x, f.y, f.w, f.h + 2 * g + capk_dp(a, 48), p->bg);
        capk_rect(c, f.x, f.y, f.w, f.h, p->face);
        edit.font = sans;
        edit.px = capk_dp(a, 18);
        capk_edit_draw(a, c, &edit, p->ink, p->rec, 1);
        capk_button_fit(c, a, name_key(a, 0), sc, p->key, p->ink, "CANCEL");
        capk_button_fit(c, a, name_key(a, 1), sc, p->rec, p->on_rec, "SAVE");
        return;
    }
    bare(name, kept.name);
    if (capk_font_width(bold, capk_dp(a, 20), name) <= L->name.w) middle(c, bold, L->name, capk_dp(a, 20), p->ink, name);
    else capk_font_wrap(c, bold, L->name, capk_dp(a, 16), p->ink, name, NULL, NULL);
    capk_button_fit(c, a, L->keys, sc * 3 / 2, p->rec, p->on_rec, play_on(a) ? "HOLD" : "PLAY");
    static const char *const names[] = { "SHARE", "RENAME" };
    for (int i = 0; i < 2; i++) capk_button_fit(c, a, capk_cell(L->keys2, i, 3, g), sc, p->key, p->ink, names[i]);
    capk_button_fit(c, a, capk_cell(L->keys2, 2, 3, g), sc, sure ? p->rec : p->key, sure ? p->on_rec : p->ink, sure ? "REALLY?" : "DELETE");
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    layout L = lay(a);
    capk_clear(c, p->bg);
    if (kept.screen == LIST) draw_list(c, a, p, &L);
    else if (kept.screen == REC) draw_rec(c, a, p, &L);
    else draw_memo(c, a, p, &L);
    capk_theme_button(c, a, L.theme, scale(a), p->key, p->ink);
    if (renaming) capk_edit_over(a, c, &edit, p->rec);
}

/* what moves: a recording, what is played, and a waveform that comes */
static void on_tick(void *data)
{
    (void)data;
    if (!app->resumed) return;
    if (kept.screen == REC && rec_failed() && !rec.ending) { capk_toast(app, "The phone is full: it ends here"); rec_finish(app); }
    if (kept.screen == REC || (kept.screen == MEMO && (play_on(app) || peaks_done() < PEAKS)))
        capk_timer_start(&tick, kept.screen != REC ? 33 : rec.held && !rec.ending ? 1000 : 50, on_tick, NULL);
    capk_redraw(app);
}

/* ------------------------------------------------------------------ input */

static int key(capk_app *a, const AInputEvent *e)
{
    int code = AKeyEvent_getKeyCode(e), up = AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_UP;
    if (code == AKEYCODE_BACK && kept.screen == MEMO) {
        if (up && renaming) end_name(a);
        else if (up) show(a, LIST);
        return 1;
    }
    if (code == AKEYCODE_SPACE && kept.screen == MEMO && !renaming) { if (!up) { toggle_play(a); capk_redraw(a); } return 1; }
    return 0;                                           /* BACK closes the app, and a recording goes on */
}

static void press_memo(capk_app *a, const layout *L, float x, float y)
{
    int was_sure = sure;
    if (renaming) {
        if (capk_inside(name_key(a, 0), x, y)) end_name(a);
        else if (capk_inside(name_key(a, 1), x, y)) rename_it(a);
        return;
    }
    if (capk_inside(L->left, x, y)) show(a, LIST);
    else if (capk_inside(L->keys, x, y)) toggle_play(a);
    else if (capk_inside(capk_cell(L->keys2, 0, 3, gap(a)), x, y)) share_memo(a);
    else if (capk_inside(capk_cell(L->keys2, 1, 3, gap(a)), x, y)) ask_name(a);
    else if (capk_inside(capk_cell(L->keys2, 2, 3, gap(a)), x, y)) delete_memo(a);
    else if (capk_inside(L->wave, x, y)) sliding = 1;
    if (was_sure) sure = 0;                             /* anything else takes it back */
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (renaming && capk_edit_input(a, &edit, e)) return 1;
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) return key(a, e);
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    layout L = lay(a);
    if (kept.screen == LIST && capk_scroll_input(a, &scroll, &kept.y, e, L.rows, row_h(a))) {
        int i = (int)((y - (float)L.rows.y + kept.y) / (float)row_h(a));
        if (i >= 0 && i < nlist) open_memo(a, list[i].name, 0);
        return 1;
    }
    if (action == AMOTION_EVENT_ACTION_DOWN) {
        sliding = 0;
        if (capk_inside(L.theme, x, y)) capk_set_theme(a, a->theme + 1);
        else if (kept.screen == LIST) { if (capk_inside(L.record, x, y)) rec_begin(a); }
        else if (kept.screen == MEMO) press_memo(a, &L, x, y);
        else if (rec.ending) return 1;
        else if (capk_inside(capk_cell(L.keys, 0, 2, gap(a)), x, y)) rec_pause(a);
        else if (capk_inside(capk_cell(L.keys, 1, 2, gap(a)), x, y)) rec_finish(a);
    }
    if (sliding && kept.screen == MEMO && (action == AMOTION_EVENT_ACTION_DOWN || action == AMOTION_EVENT_ACTION_MOVE)) {
        capk_box w = { L.wave.x + gap(a), L.wave.y, L.wave.w - 2 * gap(a), L.wave.h };
        play_seek((int64_t)(seek_at(w, x) * (float)length));
    }
    if (action == AMOTION_EVENT_ACTION_UP) sliding = 0;
    capk_redraw(a);
    return 1;
}

/* ------------------------------------------------------------------ starting */

static void on_life(int resumed)
{
    if (!resumed) {
        capk_timer_stop(&tick);
        if (kept.screen == MEMO) { play_go(app, 0); kept.ms = play_ms(); }
        return;
    }
    if (rec.on && !rec.ending) tell(app);               /* it may be allowed to show it only now */
    if (pending && capk_permission(app, MIC, 0)) rec_begin(app);
    pending = 0;
    if (kept.screen == LIST) list_files();              /* another app may have changed them */
    on_tick(NULL);
}

void app_init(capk_app *a)
{
    static int once;
    app = a;
    capk_on_lifecycle(on_life);
    if (!capk_keep(a, &kept, sizeof kept) || kept.screen < LIST || kept.screen > MEMO) memset(&kept, 0, sizeof kept);
    kept.name[sizeof kept.name - 1] = 0;
    if (!once) {                        /* once per process; activities come and go */
        once = 1;
        sans = capk_font_system("sans-serif");
        bold = capk_font_system_style("sans-serif", 1, 0);
        finish_late(a->activity->internalDataPath);
    }
    if (rec.on) kept.screen = REC;
    else if (kept.screen == REC) kept.screen = LIST;
    if (kept.screen == MEMO) open_memo(a, kept.name, kept.ms);
    else show(a, kept.screen);
}
