#include "library.h"
#include "tags.h"
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FILE_NAME "library.txt"
#define FIRST_LINE "capk-music 1"
#define MAX_FOUND 50000                 /* songs */
#define MAX_DEPTH 24                    /* folders in folders */

song **songs;
int nsongs;

int is_song(const char *name)
{
    static const char *const ends[] = { ".mp3", ".flac", ".ogg", ".oga", ".opus", ".m4a", ".aac", ".wav" };
    const char *dot = strrchr(name, '.');
    for (size_t i = 0; dot && i < sizeof ends / sizeof *ends; i++) if (!strcasecmp(dot, ends[i])) return 1;
    return 0;
}

/* the file's name without its folder and ending, malloc'd */
static char *name_of(const char *path)
{
    const char *s = strrchr(path, '/');
    s = s ? s + 1 : path;
    const char *dot = strrchr(s, '.');
    char *d = strndup(s, dot && dot > s ? (size_t)(dot - s) : strlen(s));
    for (char *p = d; p && *p; p++) if (*p == '_') *p = ' ';
    return d;
}

static void set(char **to, const char *s)
{
    char *d = strdup(s ? s : "");
    if (d) { free(*to); *to = d; }
}

static song *add(const char *path, const char *name)
{
    song *s = calloc(1, sizeof *s), **more = realloc(songs, (size_t)(nsongs + 1) * sizeof *more);
    if (more) songs = more;
    if (s) {
        s->path = path ? strdup(path) : NULL;
        s->title = name_of(name);
        s->artist = strdup("");
        s->album = strdup("");
    }
    if (!s || !more || (path && !s->path) || !s->title || !s->artist || !s->album) {
        if (s) { free(s->path); free(s->title); free(s->artist); free(s->album); }
        free(s);
        return NULL;
    }
    songs[nsongs++] = s;
    s->id = nsongs;
    return s;
}

song *library_path(const char *path)
{
    for (int i = 0; i < nsongs; i++) if (songs[i]->path && !strcmp(songs[i]->path, path)) return songs[i];
    return NULL;
}

static void describe(song *s, const tags *t)
{
    char *name = name_of(s->path);
    set(&s->title, t->title ? t->title : name);
    free(name);
    set(&s->artist, t->artist);
    set(&s->album, t->album);
    s->disc = t->disc;
    s->track = t->track;
    s->ms = t->ms;
}

song *library_given(int fd, const char *name)
{
    tags t;
    song *s = add(NULL, name);
    if (s && !tags_read(fd, 0, &t)) {
        if (t.title) set(&s->title, t.title);
        set(&s->artist, t.artist);
        set(&s->album, t.album);
        s->ms = t.ms;
        tags_free(&t);
    }
    return s;
}

/* ------------------------------------------------------------------ in order */

static int order;

static int by_words(const char *a, const char *b)       /* what is not said comes last */
{
    if (!*a || !*b) return !*a - !*b;
    return strcasecmp(a, b);
}

static int compare(const void *x, const void *y)
{
    const song *a = *(song *const *)x, *b = *(song *const *)y;
    int c = 0;
    if (order == BY_ARTIST) c = by_words(a->artist, b->artist);
    if (!c && order != BY_TITLE) c = by_words(a->album, b->album);
    if (!c && order != BY_TITLE && *a->album) c = a->disc != b->disc ? a->disc - b->disc : a->track - b->track;
    if (!c) c = strcasecmp(a->title, b->title);
    return c ? c : strcmp(a->path, b->path);
}

int library_list(song ***list, int by)
{
    int n = 0;
    song **more = realloc(*list, (size_t)(nsongs + 1) * sizeof *more);
    if (!more) return 0;
    *list = more;
    for (int i = 0; i < nsongs; i++) if (songs[i]->here && songs[i]->path) more[n++] = songs[i];
    order = by;
    qsort(more, (size_t)n, sizeof *more, compare);
    return n;
}

/* ------------------------------------------------------------------ library.txt */

/* After the first line, for each song:
     song SIZE CHANGED MS DISC TRACK PATH
     title TEXT / artist TEXT / album TEXT      those that are not empty
   A path with a line break in it is not kept. */
static void save(capk_app *a)
{
    size_t cap = 64, n = 0;
    for (int i = 0; i < nsongs; i++)
        if (songs[i]->path) cap += 200 + strlen(songs[i]->path) + strlen(songs[i]->title) + strlen(songs[i]->artist) + strlen(songs[i]->album);
    char *d = malloc(cap);
    if (!d) return;
    n = (size_t)snprintf(d, cap, FIRST_LINE "\n");
    for (int i = 0; i < nsongs; i++) {
        const song *s = songs[i];
        if (!s->here || !s->path || strchr(s->path, '\n')) continue;
        n += (size_t)snprintf(d + n, cap - n, "song %lld %lld %lld %d %d %s\ntitle %s\n", (long long)s->size, (long long)s->changed,
                              (long long)s->ms, s->disc, s->track, s->path, s->title);
        if (*s->artist) n += (size_t)snprintf(d + n, cap - n, "artist %s\n", s->artist);
        if (*s->album) n += (size_t)snprintf(d + n, cap - n, "album %s\n", s->album);
    }
    capk_save(a, FILE_NAME, d, n);
    free(d);
}

void library_load(capk_app *a)
{
    char *d = capk_load(a, FILE_NAME, NULL);
    if (!d) return;
    song *s = NULL;
    int lines = 0;
    for (char *p = d, *next; *p; p = next) {
        next = p + strcspn(p, "\n");
        if (*next) *next++ = 0;
        long long size, changed, ms;
        int disc, track, at = 0;
        if (!lines++) {
            if (strcmp(p, FIRST_LINE)) break;           /* not as this app writes it: they are read again */
        } else if (sscanf(p, "song %lld %lld %lld %d %d %n", &size, &changed, &ms, &disc, &track, &at) == 5 && at && p[at] == '/') {
            s = add(p + at, p + at);
            if (!s) break;
            s->size = size; s->changed = changed; s->ms = ms > 0 ? ms : 0; s->disc = disc; s->track = track;
            s->here = 1;
        } else if (s && !strncmp(p, "title ", 6)) {
            set(&s->title, p + 6);
        } else if (s && !strncmp(p, "artist ", 7)) {
            set(&s->artist, p + 7);
        } else if (s && !strncmp(p, "album ", 6)) {
            set(&s->album, p + 6);
        }
    }
    free(d);
    LOGI("music: %d songs remembered", nsongs);
}

/* ------------------------------------------------------------------ looking for songs */

typedef struct { char *path; int64_t size, changed; } known;
typedef struct { known f; tags t; int fresh; } found;
typedef struct { known *k; int nk; found *f; int n, cap, folders, read, ms; } search;
static int scanning, files, files_read;         /* the last two are the search's thread's, read atomically */
static capk_app *app;
static void (*on_change)(capk_app *a);

static int by_path(const void *x, const void *y) { return strcmp(((const known *)x)->path, ((const known *)y)->path); }

static void look_in(search *s, char *path, size_t len, int depth)
{
    DIR *d = opendir(path);
    if (!d) return;
    s->folders++;
    for (struct dirent *de; (de = readdir(d)) && s->n < MAX_FOUND; ) {
        static const char *const not[] = { "Android", "Ringtones", "Notifications", "Alarms" };
        size_t n = strlen(de->d_name);
        int skip = de->d_name[0] == '.' || len + n + 2 > PATH;
        for (size_t i = 0; depth == 0 && i < sizeof not / sizeof *not; i++) skip |= !strcmp(de->d_name, not[i]);
        if (skip) continue;
        path[len] = '/';
        memcpy(path + len + 1, de->d_name, n + 1);
        int wanted = is_song(de->d_name);
        struct statx st;
        if (de->d_type == DT_DIR || (de->d_type == DT_UNKNOWN && !wanted)) {
            if (depth < MAX_DEPTH) look_in(s, path, len + 1 + n, depth + 1);
        } else if (wanted && !statx(AT_FDCWD, path, 0, STATX_TYPE | STATX_SIZE | STATX_MTIME, &st) && S_ISREG(st.stx_mode)) {
            if (s->n == s->cap) {
                found *more = realloc(s->f, (size_t)(s->cap = 2 * s->cap + 64) * sizeof *more);
                if (!more) { s->cap = s->n; break; }
                s->f = more;
            }
            found f = { .f = { strdup(path), (int64_t)st.stx_size, st.stx_mtime.tv_sec } };
            if (f.f.path) s->f[s->n++] = f;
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
    __atomic_store_n(&files, s->n, __ATOMIC_RELAXED);
    if (s->nk) qsort(s->k, (size_t)s->nk, sizeof *s->k, by_path);
    for (int i = 0; i < s->n; i++) {
        found *f = &s->f[i];
        const known *k = s->nk ? bsearch(&f->f, s->k, (size_t)s->nk, sizeof *s->k, by_path) : NULL;
        __atomic_store_n(&files_read, i, __ATOMIC_RELAXED);
        if (k && k->size == f->f.size && k->changed == f->f.changed) continue;
        int fd = open(f->f.path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        tags_read(fd, 0, &f->t);
        f->fresh = 1;
        s->read++;
        close(fd);
    }
    s->ms = (int)((capk_now_ns() - t0) / 1000000);
}

static int songs_by_path(const void *x, const void *y)
{
    return strcmp((*(song *const *)x)->path, (*(song *const *)y)->path);
}

static void on_scan(void *data)
{
    search *s = data;
    int before = 0, same = 0;
    scanning = 0;
    song **sorted = malloc((size_t)(nsongs + 1) * sizeof *sorted);      /* to find them by: there may be thousands */
    int n = 0;
    for (int i = 0; i < nsongs && sorted; i++) {
        if (!songs[i]->path) continue;
        before += songs[i]->here;
        songs[i]->here = 0;
        sorted[n++] = songs[i];
    }
    if (n) qsort(sorted, (size_t)n, sizeof *sorted, songs_by_path);
    for (int i = 0; i < s->n; i++) {
        found *f = &s->f[i];
        song key = { .path = f->f.path }, *pk = &key;
        song **at = n ? bsearch(&pk, sorted, (size_t)n, sizeof *sorted, songs_by_path) : NULL;
        song *g = at ? *at : add(f->f.path, f->f.path);
        if (g) {
            g->here = 1;
            same += !f->fresh;
            g->size = f->f.size;
            g->changed = f->f.changed;
            if (f->fresh) { describe(g, &f->t); g->bad = 0; }
        }
        free(f->f.path);
        tags_free(&f->t);
    }
    free(sorted);
    for (int i = 0; i < s->nk; i++) free(s->k[i].path);
    int news = s->read || same != before;
    LOGI("music: found %d songs in %d folders, read %d, in %d ms", s->n, s->folders, s->read, s->ms);
    free(s->k);
    free(s->f);
    free(s);
    if (news) save(app);
    if (on_change) on_change(app);
}

void library_scan(capk_app *a, void (*changed)(capk_app *a))
{
    app = a;
    on_change = changed;
    if (scanning) return;
    search *s = calloc(1, sizeof *s);
    if (!s || !(s->k = malloc((size_t)(nsongs + 1) * sizeof *s->k))) { free(s); return; }
    for (int i = 0; i < nsongs; i++) {
        known k = { songs[i]->path ? strdup(songs[i]->path) : NULL, songs[i]->size, songs[i]->changed };
        if (k.path) s->k[s->nk++] = k;
    }
    files = files_read = 0;
    if (capk_thread(scan_work, on_scan, s)) {
        for (int i = 0; i < s->nk; i++) free(s->k[i].path);
        free(s->k);
        free(s);
        return;
    }
    scanning = 1;
}

int library_scanning(int *done, int *of)
{
    if (done) *done = __atomic_load_n(&files_read, __ATOMIC_RELAXED);
    if (of) *of = __atomic_load_n(&files, __ATOMIC_RELAXED);
    return scanning;
}
