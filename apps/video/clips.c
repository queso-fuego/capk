#include "clips.h"
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_FOUND 20000                 /* videos */
#define MAX_DEPTH 24                    /* folders in folders */
#define STILLS 80                       /* pictures kept */

clip **list;
int nlist;
static clip **all;                      /* ever seen, in no order */
static int nall;
static int order;
static capk_app *app;
static void (*on_change)(capk_app *a);

static int is_video(const char *name)
{
    static const char *const ends[] = { ".mp4", ".m4v", ".mkv", ".webm", ".mov", ".3gp", ".3g2", ".ts", ".mts", ".m2ts", ".avi", ".mpg", ".mpeg" };
    const char *dot = strrchr(name, '.');
    for (size_t i = 0; dot && i < sizeof ends / sizeof *ends; i++) if (!strcasecmp(dot, ends[i])) return 1;
    return 0;
}

static char *name_of(const char *path)
{
    const char *s = strrchr(path, '/'), *dot;
    s = s ? s + 1 : path;
    dot = strrchr(s, '.');
    return strndup(s, dot && dot > s ? (size_t)(dot - s) : strlen(s));
}

clip *clips_path(const char *path)
{
    for (int i = 0; i < nall; i++) if (!strcmp(all[i]->path, path)) return all[i];
    return NULL;
}

/* ------------------------------------------------------------------ in order */

static int compare(const void *x, const void *y)
{
    const clip *a = *(clip *const *)x, *b = *(clip *const *)y;
    int c = 0;
    if (order == BY_DATE) c = (a->changed < b->changed) - (a->changed > b->changed);
    if (!c) c = strcasecmp(a->name, b->name);
    return c ? c : strcmp(a->path, b->path);
}

void clips_sort(int by)
{
    clip **more = realloc(list, (size_t)(nall + 1) * sizeof *more);
    if (!more) return;
    list = more;
    nlist = 0;
    for (int i = 0; i < nall; i++) if (all[i]->here) list[nlist++] = all[i];
    order = by;
    qsort(list, (size_t)nlist, sizeof *list, compare);
}

/* ------------------------------------------------------------------ looking for them */

typedef struct { char *path; int64_t size, changed; } found;
typedef struct { found *f; int n, cap, folders, ms; } search;
static int scanning;

static void look_in(search *s, char *path, size_t len, int depth)
{
    DIR *d = opendir(path);
    if (!d) return;
    s->folders++;
    for (struct dirent *de; (de = readdir(d)) && s->n < MAX_FOUND; ) {
        size_t n = strlen(de->d_name);
        if (de->d_name[0] == '.' || len + n + 2 > PATH || (!depth && !strcmp(de->d_name, "Android"))) continue;
        path[len] = '/';
        memcpy(path + len + 1, de->d_name, n + 1);
        int wanted = is_video(de->d_name);
        struct statx st;
        if (de->d_type == DT_DIR || (de->d_type == DT_UNKNOWN && !wanted)) {
            if (depth < MAX_DEPTH) look_in(s, path, len + 1 + n, depth + 1);
        } else if (wanted && !statx(AT_FDCWD, path, 0, STATX_TYPE | STATX_SIZE | STATX_MTIME, &st) && S_ISREG(st.stx_mode)) {
            if (s->n == s->cap) {
                found *more = realloc(s->f, (size_t)(s->cap = 2 * s->cap + 64) * sizeof *more);
                if (!more) { s->cap = s->n; break; }
                s->f = more;
            }
            found f = { strdup(path), (int64_t)st.stx_size, st.stx_mtime.tv_sec };
            if (f.path) s->f[s->n++] = f;
        }
    }
    path[len] = 0;
    closedir(d);
}

static void scan_work(void *arg)
{
    search *s = arg;
    int64_t t0 = capk_now_ns();
    char path[PATH] = STORAGE;
    look_in(s, path, strlen(path), 0);
    s->ms = (int)((capk_now_ns() - t0) / 1000000);
}

static int by_path(const void *x, const void *y)
{
    return strcmp((*(clip *const *)x)->path, (*(clip *const *)y)->path);
}

static void on_scan(void *data)
{
    search *s = data;
    int known = nall;
    scanning = 0;
    if (known) qsort(all, (size_t)known, sizeof *all, by_path);
    for (int i = 0; i < known; i++) all[i]->here = 0;
    for (int i = 0; i < s->n; i++) {
        found *f = &s->f[i];
        clip key = { .path = f->path }, *pk = &key;
        clip **at = known ? bsearch(&pk, all, (size_t)known, sizeof *all, by_path) : NULL, *c = at ? *at : NULL;
        if (!c) {
            clip **more = realloc(all, (size_t)(nall + 1) * sizeof *more);
            if (more) all = more;
            char *name = more ? name_of(f->path) : NULL;
            c = name ? calloc(1, sizeof *c) : NULL;
            if (!c) { free(name); free(f->path); continue; }
            c->path = f->path;
            c->name = name;
            all[nall++] = c;
        } else {
            free(f->path);
        }
        if (c->state != ASKED && (c->size != f->size || c->changed != f->changed)) {    /* another video now */
            capk_image_free(&c->still);
            c->state = UNKNOWN;
        }
        c->here = 1;
        c->size = f->size;
        c->changed = f->changed;
    }
    LOGI("video: found %d videos in %d folders, in %d ms", s->n, s->folders, s->ms);
    free(s->f);
    free(s);
    clips_sort(order);
    on_change(app);
}

void clips_scan(capk_app *a, void (*changed)(capk_app *a))
{
    app = a;
    on_change = changed;
    search *s = scanning ? NULL : calloc(1, sizeof *s);
    if (!s) return;
    if (capk_thread(scan_work, on_scan, s)) free(s);
    else scanning = 1;
}

int clips_scanning(void) { return scanning; }

/* ------------------------------------------------------------------ their pictures */

typedef struct { clip *c; int fd, max, bad; capk_canvas img; capk_video_info about; } job;
static int busy;
static unsigned now;

static void still_work(void *data)
{
    job *j = data;
    /* not from the start, which is often black */
    j->bad = capk_video_still(j->fd, 2000, j->max, &j->img, &j->about);
}

static void still_done(void *data)
{
    job *j = data;
    clip *c = j->c, *old = NULL;
    int n = 0;
    busy = 0;
    if (j->bad) LOGE("video: no picture of %s", c->name);
    capk_image_free(&c->still);
    c->still = j->img;
    c->about = j->about;
    c->state = j->bad ? BAD : KNOWN;
    free(j);
    for (int i = 0; i < nall; i++) {
        if (!all[i]->still.px) continue;
        n++;
        if (all[i] != c && (!old || now - all[i]->drawn > now - old->drawn)) old = all[i];
    }
    if (n > STILLS && old) { capk_image_free(&old->still); old->state = UNKNOWN; }
    on_change(app);
}

void clips_show(clip *c, int max)
{
    c->drawn = ++now;
    if (busy || c->state != UNKNOWN) return;
    job *j = calloc(1, sizeof *j);
    if (!j) return;
    *j = (job){ .c = c, .fd = open(c->path, O_RDONLY | O_CLOEXEC), .max = max };
    if (capk_thread(still_work, still_done, j)) {
        if (j->fd >= 0) close(j->fd);
        free(j);
        return;
    }
    c->state = ASKED;
    busy = 1;
}
