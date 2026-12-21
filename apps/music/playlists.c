#include "playlists.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* After the first line, for each playlist a line "list ID NAME", then "song PATH" for each song */
#define FILE_NAME "playlists.txt"
#define FIRST_LINE "capk-playlists 1"

playlist *lists;
int nlists;
static int dirty;

playlist *playlist_of(int id)
{
    for (int i = 0; i < nlists; i++) if (lists[i].id == id) return &lists[i];
    return NULL;
}

static playlist *add_list(int id, const char *name)
{
    playlist *more = realloc(lists, (size_t)(nlists + 1) * sizeof *more);
    if (!more) return NULL;
    lists = more;
    playlist *p = &lists[nlists++];
    *p = (playlist){ .id = id };
    snprintf(p->name, sizeof p->name, "%s", name);
    p->name[strlen(name) < sizeof p->name ? strlen(name) : capk_utf8_start(name, sizeof p->name - 1)] = 0;
    return p;
}

static int free_id(void)
{
    int id = 0;
    for (int i = 0; i < nlists; i++) if (lists[i].id > id) id = lists[i].id;
    return id + 1;
}

int playlist_new(void)
{
    char name[32];
    for (int k = 1, taken = 1; taken; k++) {
        snprintf(name, sizeof name, "Playlist %d", k);
        taken = 0;
        for (int i = 0; i < nlists; i++) taken |= !strcmp(lists[i].name, name);
    }
    playlist *p = add_list(free_id(), name);
    if (!p) return 0;
    dirty = 1;
    return p->id;
}

static void drop(playlist *p)           /* what it has */
{
    for (int i = 0; i < p->n; i++) free(p->e[i].path);
    free(p->e);
}

void playlist_delete(int id)
{
    playlist *p = playlist_of(id);
    if (!p) return;
    drop(p);
    memmove(p, p + 1, (size_t)(&lists[--nlists] - p) * sizeof *p);
    dirty = 1;
}

void playlist_rename(playlist *p, const char *name)
{
    char to[sizeof p->name];
    name += strspn(name, " ");
    size_t k = strlen(name);
    if (k >= sizeof to) k = capk_utf8_start(name, sizeof to - 1);
    while (k && name[k - 1] == ' ') k--;
    if (!k) return;
    memcpy(to, name, k);
    to[k] = 0;
    if (!strcmp(to, p->name)) return;
    strcpy(p->name, to);
    dirty = 1;
}

static int find(const playlist *p, const char *path)
{
    for (int i = 0; i < p->n; i++) if (!strcmp(p->e[i].path, path)) return i;
    return -1;
}
int playlist_find(const playlist *p, const song *s) { return s->path ? find(p, s->path) : -1; }

static int add(playlist *p, const char *path, song *s)
{
    if (find(p, path) >= 0) return 0;
    entry *more = realloc(p->e, (size_t)(p->n + 1) * sizeof *more);
    if (!more) return -1;
    p->e = more;
    char *own = strdup(path);
    if (!own) return -1;
    p->e[p->n++] = (entry){ own, s };
    return 0;
}

int playlist_add(playlist *p, song *s)
{
    if (!s->path || strchr(s->path, '\n') || add(p, s->path, s)) return -1;
    dirty = 1;
    return 0;
}

void playlist_remove(playlist *p, int i)
{
    if (i < 0 || i >= p->n) return;
    free(p->e[i].path);
    memmove(p->e + i, p->e + i + 1, (size_t)(--p->n - i) * sizeof *p->e);
    dirty = 1;
}

void playlist_move(playlist *p, int from, int to)
{
    if (from < 0 || to < 0 || from >= p->n || to >= p->n || from == to) return;
    entry e = p->e[from];
    if (from < to) memmove(p->e + from, p->e + from + 1, (size_t)(to - from) * sizeof e);
    else memmove(p->e + to + 1, p->e + to, (size_t)(from - to) * sizeof e);
    p->e[to] = e;
    dirty = 1;
}

int playlist_count(const playlist *p, int64_t *ms)
{
    int n = 0;
    *ms = 0;
    for (int i = 0; i < p->n; i++) if (p->e[i].s && p->e[i].s->here) { n++; *ms += p->e[i].s->ms; }
    return n;
}

void playlists_resolve(void)
{
    for (int i = 0; i < nlists; i++)
        for (int k = 0; k < lists[i].n; k++)
            if (!lists[i].e[k].s) lists[i].e[k].s = library_path(lists[i].e[k].path);
}

int playlists_save(capk_app *a)
{
    if (!dirty) return 0;
    size_t cap = 64, n = 0;
    for (int i = 0; i < nlists; i++) {
        cap += sizeof lists[i].name + 32;
        for (int k = 0; k < lists[i].n; k++) cap += strlen(lists[i].e[k].path) + 8;
    }
    char *d = malloc(cap);
    if (!d) return -1;
    n = (size_t)snprintf(d, cap, FIRST_LINE "\n");
    for (int i = 0; i < nlists; i++) {
        n += (size_t)snprintf(d + n, cap - n, "list %d %s\n", lists[i].id, lists[i].name);
        for (int k = 0; k < lists[i].n; k++) n += (size_t)snprintf(d + n, cap - n, "song %s\n", lists[i].e[k].path);
    }
    int failed = capk_save(a, FILE_NAME, d, n);
    free(d);
    if (failed) return -1;
    dirty = 0;
    LOGI("music: %d playlists saved", nlists);
    return 0;
}

void playlists_load(capk_app *a)
{
    while (nlists) drop(&lists[--nlists]);
    dirty = 0;
    size_t size;
    char *d = capk_load(a, FILE_NAME, &size);
    if (!d) return;
    if (strncmp(d, FIRST_LINE "\n", strlen(FIRST_LINE) + 1)) {  /* not as this app writes it: keep it aside */
        LOGE("music: playlists.txt is not one; a copy is in playlists.bad");
        capk_save(a, "playlists.bad", d, size);
        free(d);
        return;
    }
    playlist *p = NULL;
    for (char *s = d + strlen(FIRST_LINE) + 1, *next; *s; s = next) {
        next = s + strcspn(s, "\n");
        if (*next) *next++ = 0;
        int id, at = 0;
        if (sscanf(s, "list %d %n", &id, &at) == 1 && at && s[at]) {
            p = add_list(id > 0 && id < 1000000000 && !playlist_of(id) ? id : free_id(), s + at);
            if (!p) break;
        } else if (p && !strncmp(s, "song /", 6)) {
            add(p, s + 5, NULL);
        }
    }
    free(d);
    playlists_resolve();
    LOGI("music: %d playlists", nlists);
}
