/* Host-side test of runtime/files.c under ASan/UBSan. The asset manager is faked: it serves
 * files from a directory, and returns at most 3 bytes per read, so the read loop is tested.
 * Usage: files_test DIR (an empty scratch directory). */
#include "capk.h"
#include <android/asset_manager.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails;

/* capk.c keeps the activity's data directory, for after the activity is gone */
static const char *data_dir;
const char *capk__data_dir(void) { return data_dir; }
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

/* ---- fakes for the Android libraries files.c uses */
struct AAssetManager { const char *dir; };
struct AAsset { FILE *f; };

int __android_log_print(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
    return 0;
}
AAsset *AAssetManager_open(AAssetManager *m, const char *name, int mode)
{
    (void)mode;
    char path[512];
    snprintf(path, sizeof path, "%s/%s", m->dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    AAsset *a = malloc(sizeof *a);
    a->f = f;
    return a;
}
off_t AAsset_getLength(AAsset *a)
{
    long here = ftell(a->f);
    fseek(a->f, 0, SEEK_END);
    long n = ftell(a->f);
    fseek(a->f, here, SEEK_SET);
    return n;
}
int AAsset_read(AAsset *a, void *buf, size_t n) { return (int)fread(buf, 1, n < 3 ? n : 3, a->f); }
void AAsset_close(AAsset *a) { fclose(a->f); free(a); }

static void put(const char *dir, const char *name, const char *data, size_t n)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(data, 1, n, f) != n || fclose(f)) {
        printf("cannot write %s\n", path);
        exit(1);
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) { printf("usage: files_test DIR\n"); return 2; }
    const char *dir = argv[1];
    AAssetManager am = { dir };
    ANativeActivity act;
    memset(&act, 0, sizeof act);
    act.assetManager = &am;
    act.internalDataPath = dir;
    data_dir = dir;
    capk_app app;
    memset(&app, 0, sizeof app);
    app.activity = &act;

    /* assets: read in 3-byte pieces, 0-terminated, size reported; missing -> NULL */
    put(dir, "colors.txt", "ff0000 red\n00ff00\n", 18);
    size_t n = 0;
    char *s = capk_asset(&app, "colors.txt", &n);
    CHECK(s && n == 18 && !strcmp(s, "ff0000 red\n00ff00\n"), "asset contents");
    free(s);
    put(dir, "empty", "", 0);
    s = capk_asset(&app, "empty", &n);
    CHECK(s && n == 0 && s[0] == 0, "empty asset");
    free(s);
    CHECK(!capk_asset(&app, "missing", &n), "missing asset");

    /* save then load, binary data with zero bytes; overwrite; missing -> NULL */
    static const char bin[] = {1, 0, 2, 0, (char)0xff, 3};
    CHECK(capk_save(&app, "state.bin", bin, sizeof bin) == 0, "save");
    s = capk_load(&app, "state.bin", &n);
    CHECK(s && n == sizeof bin && !memcmp(s, bin, n) && s[n] == 0, "load after save");
    free(s);
    CHECK(capk_save(&app, "state.bin", "xy", 2) == 0, "save over");
    s = capk_load(&app, "state.bin", NULL);
    CHECK(s && !strcmp(s, "xy"), "load after overwrite");
    free(s);
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s/state.bin.tmp", dir);
    CHECK(access(tmp, F_OK) != 0, "temporary file left behind");
    CHECK(!capk_load(&app, "missing", &n), "missing file");
    snprintf(tmp, sizeof tmp, "%s/state.bin", dir);              /* a full path */
    s = capk_load(&app, tmp, &n);
    CHECK(s && n == 2 && !strcmp(s, "xy"), "load by full path");
    free(s);

    /* a struct: back in only if the file is its size */
    struct { int a; double b; } st = { 7, 2.5 }, back = { 0, 0 };
    CHECK(capk_save(&app, "st.dat", &st, sizeof st) == 0, "save a struct");
    CHECK(capk_load_into(&app, "st.dat", &back, sizeof back) == 1 && back.a == 7 && back.b == 2.5,
          "load a struct");
    char big[sizeof st + 1] = { 1 };
    CHECK(capk_load_into(&app, "st.dat", big, sizeof big) == 0 && big[0] == 1,
          "a struct of another size is left alone");
    CHECK(capk_load_into(&app, "missing", &back, sizeof back) == 0 && back.a == 7,
          "no file: the struct is left alone");

    /* a directory that does not exist: save fails cleanly */
    act.internalDataPath = "/nonexistent/capk";
    data_dir = act.internalDataPath;
    CHECK(capk_save(&app, "x", "1", 1) == -1, "save into missing directory");

    if (fails) { printf("files: %d failures\n", fails); return 1; }
    printf("ok   files: assets read in pieces, save/load round trip, atomic overwrite, structs\n");
    return 0;
}
