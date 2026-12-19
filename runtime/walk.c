/* capk walk: all the files of a kind in a folder and those in it, as an app that lists the phone's
 * music, videos or books looks for them. */
#include "capk.h"
#include <dirent.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_PATH 1024
#define MAX_DEPTH 24                    /* folders in folders */

typedef struct {
    const char *const *skip;
    int (*wanted)(const char *name);
    capk_found *found;
    void *user;
    int folders, stop;
} walk;

/* path has room for MAX_PATH bytes, and len of them now */
static void look_in(walk *w, char *path, size_t len, int depth)
{
    DIR *d = opendir(path);
    if (!d) return;
    w->folders++;
    for (struct dirent *de; !w->stop && (de = readdir(d)); ) {
        size_t n = strlen(de->d_name);
        int skip = de->d_name[0] == '.' || len + n + 2 > MAX_PATH;
        for (const char *const *s = w->skip; !depth && *s; s++) skip |= !strcmp(de->d_name, *s);
        if (skip) continue;
        path[len] = '/';
        memcpy(path + len + 1, de->d_name, n + 1);
        int wanted = w->wanted(de->d_name);
        struct statx st;
        if (de->d_type == DT_DIR || (de->d_type == DT_UNKNOWN && !wanted)) {
            if (depth < MAX_DEPTH) look_in(w, path, len + 1 + n, depth + 1);
        } else if (wanted && !statx(AT_FDCWD, path, 0, STATX_TYPE | STATX_SIZE | STATX_MTIME, &st) && S_ISREG(st.stx_mode)) {
            w->stop = w->found(w->user, path, (int64_t)st.stx_size, st.stx_mtime.tv_sec);
        }
    }
    path[len] = 0;
    closedir(d);
}

int capk_walk(const char *dir, const char *const *skip, int (*wanted)(const char *name), capk_found *found, void *user)
{
    char path[MAX_PATH];
    walk w = { .skip = skip, .wanted = wanted, .found = found, .user = user };
    size_t n = strlen(dir);
    if (n >= sizeof path) return 0;
    memcpy(path, dir, n + 1);
    look_in(&w, path, n, 0);
    return w.folders;
}

char *capk_file_title(const char *path)
{
    const char *s = strrchr(path, '/');
    s = s ? s + 1 : path;
    const char *dot = strrchr(s, '.');
    return strndup(s, dot && dot > s ? (size_t)(dot - s) : strlen(s));
}
