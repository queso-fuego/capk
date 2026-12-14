/* capk files: read assets from the APK, load and save files in the app's data directory. */
#include "capk.h"
#include <android/asset_manager.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void *capk_asset(capk_app *a, const char *name, size_t *size)
{
    if (!a->activity) return NULL;                   /* closed: no asset manager */
    AAsset *as = AAssetManager_open(a->activity->assetManager, name, AASSET_MODE_BUFFER);
    if (!as) return NULL;
    off_t n = AAsset_getLength(as);
    char *buf = n >= 0 ? malloc((size_t)n + 1) : NULL;
    size_t got = 0;
    while (buf && got < (size_t)n) {
        int r = AAsset_read(as, buf + got, (size_t)n - got);
        if (r <= 0) { free(buf); buf = NULL; }
        else got += (size_t)r;
    }
    AAsset_close(as);
    if (!buf) { LOGE("asset %s: read failed", name); return NULL; }
    buf[got] = 0;
    if (size) *size = got;
    return buf;
}

/* internalDataPath/name + suffix, or name + suffix for a full path; 0 if it does not fit */
static int data_path(capk_app *a, const char *name, const char *suffix, char *out, size_t n)
{
    (void)a;
    int k = name[0] == '/' ? snprintf(out, n, "%s%s", name, suffix)
                           : snprintf(out, n, "%s/%s%s", capk__data_dir(), name, suffix);
    return k > 0 && (size_t)k < n;
}

void *capk_load(capk_app *a, const char *name, size_t *size)
{
    char path[512];
    if (!data_path(a, name, "", path, sizeof path)) return NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno != ENOENT) LOGE("open %s: %s", path, strerror(errno));
        return NULL;
    }
    off_t n = lseek(fd, 0, SEEK_END);
    char *buf = n >= 0 && lseek(fd, 0, SEEK_SET) == 0 ? malloc((size_t)n + 1) : NULL;
    size_t got = 0;
    while (buf && got < (size_t)n) {
        ssize_t r = read(fd, buf + got, (size_t)n - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { free(buf); buf = NULL; }
        else got += (size_t)r;
    }
    close(fd);
    if (!buf) { LOGE("read %s failed", path); return NULL; }
    buf[got] = 0;
    if (size) *size = got;
    return buf;
}

int capk_load_into(capk_app *a, const char *name, void *state, size_t size)
{
    size_t n;
    void *buf = capk_load(a, name, &n);
    int ok = buf && n == size;
    if (ok) memcpy(state, buf, size);
    else if (buf) LOGI("%s: %zu bytes, not %zu: from another build, not loaded", name, n, size);
    free(buf);
    return ok;
}

int capk_save(capk_app *a, const char *name, const void *data, size_t size)
{
    char path[512], tmp[512];
    if (!data_path(a, name, "", path, sizeof path) || !data_path(a, name, ".tmp", tmp, sizeof tmp))
        return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) { LOGE("create %s: %s", tmp, strerror(errno)); return -1; }
    const char *p = data;
    size_t left = size;
    int err = 0;
    while (left) {
        ssize_t r = write(fd, p, left);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { err = r < 0 ? errno : ENOSPC; break; }
        p += r;
        left -= (size_t)r;
    }
    if (!err && fsync(fd) != 0) err = errno;
    if (close(fd) != 0 && !err) err = errno;
    if (!err && rename(tmp, path) != 0) err = errno;
    if (err) {
        LOGE("save %s: %s", path, strerror(err));
        unlink(tmp);
        return -1;
    }
    return 0;
}
