/* apps/music on the host, but for its screens: the tags of files made here, whole and damaged;
 * the library, in a folder of its own; the spectrum; and the player, with a faked decoder whose
 * samples say which song and frame they are, and a thread that plays as the phone's would. */
#define TEST "music"
#include "check.h"
#include "library.h"
#include "player.h"
#include "spectrum.h"
#include "tags.h"
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char *dir;

/* ------------------------------------------------------------------ capk, faked */

static char logged[200];
int __android_log_print(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(logged, sizeof logged, fmt, ap);
    va_end(ap);
    return 0;
}
int64_t capk_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct { capk_call *fn; void *data; } posts[1000];
static int nposts;
int capk_post(capk_call *fn, void *data)
{
    pthread_mutex_lock(&lock);
    posts[nposts].fn = fn;
    posts[nposts++].data = data;
    pthread_mutex_unlock(&lock);
    return 0;
}
typedef struct { capk_call *work, *done; void *data; } job;
static void *run(void *p) { job j = *(job *)p; free(p); j.work(j.data); capk_post(j.done, j.data); return NULL; }
int capk_thread(capk_call *work, capk_call *done, void *data)
{
    job *j = malloc(sizeof *j);
    *j = (job){ work, done, data };
    pthread_t t;
    if (pthread_create(&t, NULL, run, j)) return -1;
    pthread_detach(t);
    return 0;
}
static capk_timer *timer;
static int64_t due;
int capk_timer_start(capk_timer *t, int ms, capk_call *fn, void *data)
{
    t->fn = fn; t->data = data; t->on = 1;
    timer = t;
    due = capk_now_ns() + ms * 1000000LL;
    return 0;
}
void capk_timer_stop(capk_timer *t) { t->on = 0; }
static void pump(void)                              /* the main thread's looper, once round */
{
    for (;;) {
        pthread_mutex_lock(&lock);
        capk_call *fn = nposts ? posts[0].fn : NULL;
        void *data = posts[0].data;
        if (nposts) memmove(posts, posts + 1, (size_t)--nposts * sizeof *posts);
        pthread_mutex_unlock(&lock);
        if (!fn) break;
        fn(data);
    }
    if (timer && timer->on && capk_now_ns() > due) { timer->on = 0; timer->fn(timer->data); }
    usleep(500);
}

int capk_save(capk_app *a, const char *name, const void *d, size_t n)
{
    char p[600];
    (void)a;
    snprintf(p, sizeof p, "%s/%s", dir, name);
    write_file(p, d, n);
    return 0;
}
void *capk_load(capk_app *a, const char *name, size_t *size)
{
    char p[600];
    (void)a;
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    char *d = calloc(1, 100000);
    size_t n = fread(d, 1, 99999, f);
    fclose(f);
    if (size) *size = n;
    return d;
}

/* ------------------------------------------------------------------ files with tags */

typedef struct { uint8_t d[200000]; size_t n; } bytes;
static void add(bytes *b, const void *p, size_t n) { memcpy(b->d + b->n, p, n); b->n += n; }
static void str(bytes *b, const char *s) { add(b, s, strlen(s)); }
static void be(bytes *b, uint32_t v, int n) { while (n--) b->d[b->n++] = (uint8_t)(v >> (8 * n)); }
static void le(bytes *b, uint32_t v, int n) { for (int i = 0; i < n; i++) b->d[b->n++] = (uint8_t)(v >> (8 * i)); }
static void zeros(bytes *b, size_t n) { memset(b->d + b->n, 0, n); b->n += n; }
static void safe(uint8_t *p, size_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (7 * (3 - i)) & 127); }

static const uint8_t picture[] = "\x89PNG\r\n\x1a\n a cover \xff\x00\xff\xe0 its end";      /* with what unsync changes */
#define PICTURE (sizeof picture - 1)

static void frame3(bytes *b, const char *name, const void *p, size_t n) { str(b, name); be(b, (uint32_t)n, 4); be(b, 0, 2); add(b, p, n); }
static void mp3_frames(bytes *b, int n)             /* 128 kbps at 44.1 kHz: 417 bytes, 26.1 ms each */
{
    for (int i = 0; i < n; i++) { add(b, "\xff\xfb\x90\x00", 4); zeros(b, 413); }
}

static void id3_23(bytes *b)                        /* UTF-16, a picture, a varying rate */
{
    add(b, "ID3\3\0\0\0\0\0\0", 10);
    frame3(b, "TIT2", "\1\xff\xfe\xc9\0t\0\xe9\0\x3c\xd8\xb5\xdf", 13);     /* Ete with accents, and U+1F3B5 */
    frame3(b, "TPE1", "\0Se\xf1or", 6);
    frame3(b, "TALB", "\1\xfe\xff\0A\0\0", 7);
    frame3(b, "TRCK", "\0007/12", 5);
    frame3(b, "TPOS", "\0002", 2);
    bytes p = { .n = 0 };
    add(&p, "\1image/png\0\3\xff\xfe" "c\0\0\0", 11 + 1 + 6);
    add(&p, picture, PICTURE);
    frame3(b, "APIC", p.d, p.n);
    zeros(b, 100);                                  /* padding */
    safe(b->d + 6, b->n - 10);
    size_t first = b->n;
    mp3_frames(b, 20);
    memcpy(b->d + first + 36, "Xing\0\0\0\1\0\0\3\xe8", 12);        /* 1000 frames */
}

static void id3_24(bytes *b)                        /* a frame unsynchronized, with its length; UTF-8 */
{
    add(b, "ID3\4\0\0\0\0\0\0", 10);
    str(b, "TIT2"); add(b, "\0\0\0\12\0\0\3\xc3\x89t\xc3\xa9\0two", 6 + 10);
    str(b, "APIC");
    size_t size = b->n;
    add(b, "\0\0\0\0\0\3", 6);
    size_t from = b->n;
    be(b, 0, 4);
    add(b, "\0image/png\0\3\0", 13);
    for (size_t i = 0; i < PICTURE; i++) { b->d[b->n++] = picture[i]; if (picture[i] == 0xff) b->d[b->n++] = 0; }
    safe(b->d + size, b->n - from);
    str(b, "TPE1"); add(b, "\0\0\0\2\0\0\3X", 8);
    safe(b->d + 6, b->n - 10);
    mp3_frames(b, 100);
}

static void id3_22(bytes *b)                        /* all of it unsynchronized */
{
    add(b, "ID3\2\0\x80\0\0\0\0", 10);
    add(b, "TT2\0\0\4\0Old", 10);
    str(b, "PIC"); be(b, (uint32_t)(6 + PICTURE), 3); add(b, "\0PNG\3\0", 6);
    for (size_t i = 0; i < PICTURE; i++) { b->d[b->n++] = picture[i]; if (picture[i] == 0xff) b->d[b->n++] = 0; }
    safe(b->d + 6, b->n - 10);
    mp3_frames(b, 100);
}

static void id3_1(bytes *b)
{
    mp3_frames(b, 100);
    char v[128] = "TAG";
    memcpy(v + 3, "A title that fills its place..", 30);
    strcpy(v + 33, "Artist   ");
    v[126] = 9;
    add(b, v, 128);
}

static void comments(bytes *b)
{
    static const char *const lines[] = { "title=\xc3\x89t\xc3\xa9", "ARTIST=One", "Artist=Two", "ALBUM=A", "TRACKNUMBER=07", "DISCNUMBER=2", "NOTHING" };
    le(b, 300, 4); zeros(b, 300);                   /* who made it: long, so that an Ogg page is full */
    le(b, 7, 4);
    for (int i = 0; i < 7; i++) { le(b, (uint32_t)strlen(lines[i]), 4); str(b, lines[i]); }
}
static void flac_pic(bytes *b)
{
    be(b, 3, 4); be(b, 9, 4); str(b, "image/png"); be(b, 2, 4); str(b, "hi"); zeros(b, 16);
    be(b, (uint32_t)PICTURE, 4); add(b, picture, PICTURE);
}
static void flac(bytes *b)
{
    bytes c = { .n = 0 }, p = { .n = 0 };
    comments(&c);
    flac_pic(&p);
    str(b, "fLaC");
    be(b, 34, 4); zeros(b, 10); be(b, 44100 << 4 | 1 << 1, 3); be(b, 0xf0, 1); be(b, 441000, 4); zeros(b, 16);
    be(b, 4 << 24 | (uint32_t)c.n, 4); add(b, c.d, c.n);
    be(b, 0x86u << 24 | (uint32_t)p.n, 4); add(b, p.d, p.n);
    zeros(b, 500);
}

static void page(bytes *b, uint32_t serial, uint32_t granule, const uint8_t *d, size_t n, int goes_on)
{
    str(b, "OggS"); zeros(b, 2); le(b, granule, 4); zeros(b, 4); le(b, serial, 4); zeros(b, 8);
    size_t lace = n / 255 + !goes_on;
    b->d[b->n++] = (uint8_t)lace;
    for (size_t i = 0; i < lace; i++) b->d[b->n++] = (uint8_t)(i < n / 255 ? 255 : n % 255);
    add(b, d, n);
}
static void ogg(bytes *b, int opus)                 /* the comments, with a picture, over two pages, and another stream's between */
{
    static const char code[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    bytes h = { .n = 0 }, c = { .n = 0 }, p = { .n = 0 }, e = { .n = 0 };
    if (opus) { str(&h, "OpusHead"); be(&h, 0x0102, 2); le(&h, 312, 2); le(&h, 44100, 4); zeros(&h, 3); }
    else { str(&h, "\1vorbis"); zeros(&h, 4); be(&h, 2, 1); le(&h, 44100, 4); zeros(&h, 14); }
    page(b, 5, 0, h.d, h.n, 0);
    str(&c, opus ? "OpusTags" : "\3vorbis");
    size_t count = c.n + 304;
    comments(&c);
    c.d[count]++;
    flac_pic(&p);
    for (size_t i = 0; i < p.n; i += 3) {
        uint32_t v = (uint32_t)p.d[i] << 16 | (uint32_t)p.d[i + 1] << 8 | p.d[i + 2];
        for (int k = 0; k < 4; k++) e.d[e.n++] = (uint8_t)(i + (size_t)k > p.n ? '=' : code[v >> (18 - 6 * k) & 63]);
    }
    le(&c, (uint32_t)(23 + e.n), 4); str(&c, "METADATA_BLOCK_PICTURE="); add(&c, e.d, e.n);
    const size_t half = 255;
    page(b, 5, 0, c.d, half, 1);
    page(b, 6, 99, (const uint8_t *)"other", 5, 0);
    page(b, 5, 0, c.d + half, c.n - half, 0);
    page(b, 5, opus ? 480312 : 441000, h.d, 20, 0);
}

static size_t open_atom(bytes *b, const char *name) { size_t at = b->n; be(b, 0, 4); add(b, name, 4); return at; }
static void close_atom(bytes *b, size_t at) { size_t n = b->n - at; for (int i = 0; i < 4; i++) b->d[at + (size_t)i] = (uint8_t)(n >> (8 * (3 - i))); }
static void item(bytes *b, const char *name, const void *d, size_t n)
{
    size_t i = open_atom(b, name), j = open_atom(b, "data");
    be(b, 1, 4); be(b, 0, 4); add(b, d, n);
    close_atom(b, j); close_atom(b, i);
}
static void m4a(bytes *b)
{
    size_t x = open_atom(b, "ftyp"); str(b, "M4A "); close_atom(b, x);
    be(b, 1, 4); str(b, "mdat"); be(b, 0, 4); be(b, 116, 4); zeros(b, 100);          /* a 64-bit size */
    size_t moov = open_atom(b, "moov"), mvhd = open_atom(b, "mvhd");
    zeros(b, 12); be(b, 1000, 4); be(b, 10000, 4); zeros(b, 80);
    close_atom(b, mvhd);
    size_t udta = open_atom(b, "udta"), meta = open_atom(b, "meta");
    zeros(b, 4);
    size_t ilst = open_atom(b, "ilst");
    item(b, "\251nam", "\xc3\x89t\xc3\xa9", 5); item(b, "\251ART", "One", 3); item(b, "\251alb", "A", 1);
    item(b, "trkn", "\0\0\0\7\0\14\0\0", 8); item(b, "disk", "\0\0\0\2\0\2", 6); item(b, "covr", picture, PICTURE);
    close_atom(b, ilst); close_atom(b, meta); close_atom(b, udta); close_atom(b, moov);
}
static void wav(bytes *b)
{
    str(b, "RIFF"); le(b, 80044, 4); str(b, "WAVEfmt "); le(b, 16, 4);
    le(b, 1, 2); le(b, 1, 2); le(b, 8000, 4); le(b, 8000, 4); le(b, 1, 2); le(b, 8, 2);
    str(b, "data"); le(b, 80000, 4); zeros(b, 80000);
}

static int read_bytes(const bytes *b, size_t n, int cover, tags *t)
{
    char p[600];
    snprintf(p, sizeof p, "%s/tagged", dir);
    int fd = open(p, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || write(fd, b->d, n) != (ssize_t)n) { perror(p); exit(1); }
    int r = tags_read(fd, cover, t);
    close(fd);
    return r;
}

static int same(const char *a, const char *b) { return (!a && !b) || (a && b && !strcmp(a, b)); }
static void expect(const char *what, const bytes *b, const char *title, const char *artist, const char *album, int disc, int track, int64_t ms, int cover)
{
    tags t;
    CHECK(!read_bytes(b, b->n, 1, &t), "%s: not read", what);
    CHECK(same(t.title, title) && same(t.artist, artist) && same(t.album, album), "%s: says %s, %s, %s", what, t.title ? t.title : "nothing",
          t.artist ? t.artist : "nothing", t.album ? t.album : "nothing");
    CHECK(t.disc == disc && t.track == track, "%s: disc %d, track %d", what, t.disc, t.track);
    CHECK(llabs(t.ms - ms) <= 1, "%s: %lld ms long, not %lld", what, (long long)t.ms, (long long)ms);
    CHECK(cover ? t.cover_size == PICTURE && !memcmp(t.cover, picture, PICTURE) : !t.cover, "%s: a cover of %zu bytes", what, t.cover_size);
    tags_free(&t);
    CHECK(!read_bytes(b, b->n, 0, &t) && !t.cover && same(t.title, title), "%s: without its cover", what);
    tags_free(&t);
    /* cut short, or with bytes changed: anything but a crash */
    static bytes bad;
    unsigned seed = 1;
    for (int i = 0; i < 400; i++) {
        memcpy(&bad, b, sizeof bad);
        size_t head = b->n < 1200 ? b->n : 1200;
        if (i >= 150) for (int k = 0; k < 1 + i % 4; k++) bad.d[(size_t)rand_r(&seed) % head] = (uint8_t)(i % 3 ? rand_r(&seed) : 255);
        read_bytes(&bad, i < 150 ? head * (size_t)i / 150 : b->n, 1, &t);
        tags_free(&t);
    }
}

static void test_tags(void)
{
    static bytes b;
    b.n = 0; id3_23(&b); expect("ID3v2.3", &b, "\xc3\x89t\xc3\xa9\xf0\x9f\x8e\xb5", "Se\xc3\xb1or", "A", 2, 7, 26122, 1);
    b.n = 0; id3_24(&b); expect("ID3v2.4", &b, "\xc3\x89t\xc3\xa9", "X", NULL, 0, 0, 2606, 1);
    b.n = 0; id3_22(&b); expect("ID3v2.2", &b, "Old", NULL, NULL, 0, 0, 2606, 1);
    b.n = 0; id3_1(&b); expect("ID3v1", &b, "A title that fills its place..", "Artist", NULL, 0, 9, 2614, 0);
    b.n = 0; flac(&b); expect("FLAC", &b, "\xc3\x89t\xc3\xa9", "One", "A", 2, 7, 10000, 1);
    b.n = 0; ogg(&b, 0); expect("Ogg Vorbis", &b, "\xc3\x89t\xc3\xa9", "One", "A", 2, 7, 10000, 1);
    b.n = 0; ogg(&b, 1); expect("Opus", &b, "\xc3\x89t\xc3\xa9", "One", "A", 2, 7, 10000, 1);
    b.n = 0; m4a(&b); expect("M4A", &b, "\xc3\x89t\xc3\xa9", "One", "A", 2, 7, 10000, 1);
    b.n = 0; wav(&b); expect("WAV", &b, NULL, NULL, NULL, 0, 0, 10000, 0);
    tags t;
    b.n = 0; str(&b, "not a song at all, only words, quite a few of them");
    CHECK(read_bytes(&b, b.n, 1, &t) == -1 && !t.title, "words are taken for a song");
}

/* ------------------------------------------------------------------ the library */

static void put_song(const char *path, const char *title, const char *artist, const char *album, int track)
{
    static bytes b;
    char p[600], d[200];
    b.n = 0;
    add(&b, "ID3\3\0\0\0\0\0\0", 10);
    const char *const v[3] = { title, artist, album }, *const names[3] = { "TIT2", "TPE1", "TALB" };
    for (int i = 0; i < 3; i++) if (v[i]) { snprintf(d, sizeof d, "%c%s", 3, v[i]); frame3(&b, names[i], d, strlen(d)); }
    if (track) { snprintf(d, sizeof d, "%c%d", 3, track); frame3(&b, "TRCK", d, strlen(d)); }
    safe(b.d + 6, b.n - 10);
    mp3_frames(&b, 5);
    snprintf(p, sizeof p, "%s/%s", STORAGE, path);
    write_file(p, b.d, b.n);
}

static int changes;
static int news;
static void on_changed(capk_app *a, int any) { (void)a; news = any; changes++; }
static void scan(void)
{
    int was = changes;
    library_scan(NULL, on_changed);
    for (int i = 0; i < 4000 && changes == was; i++) pump();
    CHECK(changes == was + 1 && !library_scanning(NULL, NULL), "the search does not end");
}
static song **list;
static const char *titles(int by)
{
    static char s[400];
    int n = library_list(&list, by);
    *s = 0;
    for (int i = 0; i < n; i++) snprintf(s + strlen(s), sizeof s - strlen(s), "%s%s", i ? "," : "", list[i]->title);
    return s;
}

static void test_library(void)
{
    char p[600];
    static const char *const dirs[] = { "", "/Music", "/Music/Deep", "/Ringtones", "/.hidden", "/Music/Ringtones" };
    for (int i = 0; i < 6; i++) { snprintf(p, sizeof p, "%s%s", STORAGE, dirs[i]); mkdir(p, 0700); }
    put_song("Music/1.mp3", "delta", "Bob", "Second", 2);
    put_song("Music/2.MP3", "Alpha", "bob", "Second", 1);
    put_song("Music/Deep/3.mp3", "charlie", "Ann", "First", 1);
    put_song("Music/no_tags here.mp3", NULL, NULL, NULL, 0);
    put_song("Music/Ringtones/5.mp3", "Bravo", "Ann", NULL, 0);
    put_song("Ringtones/6.mp3", "ring", NULL, NULL, 0);
    put_song(".hidden/7.mp3", "hidden", NULL, NULL, 0);
    put_song("Music/8.txt", "text", NULL, NULL, 0);
    scan();
    CHECK(!strcmp(titles(BY_TITLE), "Alpha,Bravo,charlie,delta,no tags here"), "by title: %s", titles(BY_TITLE));
    CHECK(!strcmp(titles(BY_ARTIST), "charlie,Bravo,Alpha,delta,no tags here"), "by artist: %s", titles(BY_ARTIST));
    CHECK(!strcmp(titles(BY_ALBUM), "charlie,Alpha,delta,Bravo,no tags here"), "by album: %s", titles(BY_ALBUM));
    CHECK(strstr(logged, "read 5,") && news, "the first time: %s", logged);
    song *kept = list[1];
    scan();
    CHECK(strstr(logged, "read 0,") && !news, "the second time: %s", logged);
    put_song("Music/2.MP3", "Alpha, longer now", "bob", "Second", 1);
    snprintf(p, sizeof p, "%s/Music/1.mp3", STORAGE);
    unlink(p);
    scan();
    CHECK(news && strstr(logged, "read 1,"), "a song is gone: %s", logged);
    put_song("Music/9.mp3", "new", NULL, NULL, 0);
    scan();
    CHECK(strstr(logged, "read 1,") && news && !strcmp(titles(BY_TITLE), "Alpha, longer now,Bravo,charlie,new,no tags here"), "after changes: %s", titles(BY_TITLE));
    CHECK(list[0] == kept && kept->track == 1 && kept->ms == 130, "a song is another one after a search (%lld ms)", (long long)kept->ms);
    /* as at the next start: all of it from the file */
    static song **before;
    before = songs;
    songs = NULL;
    int n = nsongs;
    nsongs = 0;
    library_load(NULL);
    CHECK(!strcmp(titles(BY_TITLE), "Alpha, longer now,Bravo,charlie,new,no tags here") && list[0]->ms == 130 && n == 6 && before, "remembered: %s", titles(BY_TITLE));
    scan();
    CHECK(strstr(logged, "read 0,"), "what was remembered is read again: %s", logged);
    snprintf(p, sizeof p, "%s/Music/9.mp3", STORAGE);
    CHECK(library_path(p) && !strcmp(library_path(p)->title, "new") && !library_path("/nowhere"), "not found by its path");
    int fd = open(p, O_RDONLY);
    song *g = library_given(fd, "some_name.mp3");
    CHECK(g && !strcmp(g->title, "new") && !g->path && library_list(&list, BY_TITLE) == 5, "a file given is not its own song");
    close(fd);
    CHECK(is_song("a.b.Flac") && !is_song("flac") && !is_song("a.flac.txt"), "is_song");
}

/* ------------------------------------------------------------------ the spectrum */

static void test_spectrum(void)
{
    static float x[SPECTRUM_IN];
    float db[40];
    const double hz[] = { 60, 440, 1000, 12000 };
    for (int k = 0; k < 4; k++) {
        for (int i = 0; i < SPECTRUM_IN; i++) x[i] = 0.5f * (float)sin(2 * M_PI * hz[k] * i / 48000);
        spectrum(x, 48000, db, 40);
        int top = 0, want = (int)(40 * log(hz[k] / 40) / log(16000.0 / 40));
        for (int i = 0; i < 40; i++) if (db[i] > db[top]) top = i;
        CHECK(abs(top - want) <= (k ? 0 : 1), "%g Hz is in band %d, not %d", hz[k], top, want);
        CHECK(db[top] > -7.6f && db[top] < -5.9f, "%g Hz at half scale is %.1f dB", hz[k], (double)db[top]);
        for (int i = 0; i < 40; i++) CHECK(abs(i - top) < 6 || db[i] < -60, "%g Hz shows in band %d: %.1f dB", hz[k], i, (double)db[i]);
    }
    memset(x, 0, sizeof x);
    spectrum(x, 48000, db, 40);
    CHECK(db[0] == -120 && db[39] == -120, "silence is %.1f dB", (double)db[0]);
    spectrum(x, 8000, db, 40);                      /* half the rate is below the last band */
}

/* ------------------------------------------------------------------ the player */

/* A song is a file that says "ID FRAMES"; its samples are id / 8 + frame / 2^23, which a float
   holds exactly, so what was heard can be read off. Its id is 0 if it does not open. */
#define SCALE 8388608.0f
struct capk_decoder { int id, rate; long at, frames, breaks; capk_decode_info info; };
static int decoders, opened;
static int slow;                                    /* ms that opening takes */
capk_decoder *capk_decode_open(int fd, int rate, int channels)
{
    char s[100] = "";
    if (fd < 0) return NULL;
    if (pread(fd, s, sizeof s - 1, 0) < 0) s[0] = 0;
    close(fd);
    usleep((unsigned)__atomic_load_n(&slow, __ATOMIC_RELAXED) * 1000);
    capk_decoder d = { .rate = rate };
    sscanf(s, "%d %ld %ld", &d.id, &d.frames, &d.breaks);
    if (!d.id || channels != 2) return NULL;
    d.info = (capk_decode_info){ "fake", rate, 2, 128, d.frames * 1000 / rate };
    __atomic_add_fetch(&decoders, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&opened, 1, __ATOMIC_RELAXED);
    capk_decoder *p = malloc(sizeof *p);
    *p = d;
    return p;
}
int capk_decode_read(capk_decoder *d, float *out, int n)
{
    if (d->breaks && d->at >= d->breaks) return -1;
    if (n > d->frames - d->at) n = (int)(d->frames - d->at);
    for (int i = 0; i < n; i++) out[2 * i] = out[2 * i + 1] = (float)d->id / 8 + (float)(d->at + i) / SCALE;
    d->at += n;
    return n;
}
int capk_decode_seek(capk_decoder *d, int64_t ms) { d->at = (long)(ms * d->rate / 1000); if (d->at > d->frames) d->at = d->frames; return 0; }
const capk_decode_info *capk_decode_about(const capk_decoder *d) { return &d->info; }
void capk_decode_close(capk_decoder *d) { if (d) __atomic_sub_fetch(&decoders, 1, __ATOMIC_RELAXED); free(d); }

/* the phone's audio thread: hurried, some 4 times as fast as it would play */
#define TAPE (48000 * 60)
static float tape[TAPE];                            /* what it played, the left side; written while it runs */
static long ntape;
static capk_audio_fill *fill;
static int phone_rate = 48000, audio_on;
static pthread_t audio_thread;
static void *play(void *arg)
{
    (void)arg;
    while (__atomic_load_n(&audio_on, __ATOMIC_ACQUIRE)) {
        float out[96 * 2];
        fill(NULL, out, 96, 2, __atomic_load_n(&phone_rate, __ATOMIC_RELAXED));
        long n = ntape;
        for (int i = 0; i < 96 && n < TAPE; i++) tape[n++] = out[2 * i];
        __atomic_store_n(&ntape, n, __ATOMIC_RELEASE);
        usleep(430);
    }
    return NULL;
}
static int latency;
int capk_audio_latency(void) { return latency; }
void capk_audio_relaxed(int on) { CHECK(on, "a stream with low latency, which costs more"); }
void capk_audio_stop(capk_app *a)
{
    (void)a;
    if (!audio_on) return;
    __atomic_store_n(&audio_on, 0, __ATOMIC_RELEASE);
    pthread_join(audio_thread, NULL);
}
int capk_audio_start(capk_app *a, int channels, capk_audio_fill *f, void *user)
{
    (void)user;
    capk_audio_stop(a);
    CHECK(channels == 2, "%d channels", channels);
    fill = f;
    audio_on = 1;
    pthread_create(&audio_thread, NULL, play, NULL);
    return phone_rate;
}

static int song_file(int id, long frames, long breaks)
{
    char p[600], s[100];
    snprintf(p, sizeof p, "%s/song%d", dir, id);
    write_file(p, s, (size_t)snprintf(s, sizeof s, "%d %ld %ld", id, frames, breaks));
    return open(p, O_RDONLY);
}
static player_state st;
static int until(int (*true_now)(void))
{
    for (int i = 0; i < 6000; i++) { pump(); player_now(&st); if (true_now()) return 1; }
    return 0;
}
static int is_done(void) { return st.done; }
static int wants(void) { return st.wants_next; }
static int has_failed(void) { return st.failed; }
static int is_lost(void) { return st.lost; }
static int in_2(void) { return st.id == 2; }
static int in_next(void) { return st.next; }
static int at_100(void) { return st.about.rate && st.ms >= 100; }
static int stream_off(void) { return !audio_on; }

/* where song id's frame is first on the tape, exactly; -1: nowhere */
static long find(int id, long frame, long from)
{
    float v = (float)id / 8 + (float)frame / SCALE;
    for (long i = from; i < __atomic_load_n(&ntape, __ATOMIC_ACQUIRE); i++) if (tape[i] == v) return i;
    return -1;
}

static void test_player(void)
{
    player_now(&st);
    CHECK(!st.id && !st.done, "something plays before anything was asked for");
    float x[64];
    CHECK(player_heard(x, 64) == 0, "something was heard");

    /* one song right after another: no sample between them, or missing */
    CHECK(!player_run(NULL, 1), "no stream");
    player_play(NULL, song_file(1, 60000, 0), 1, 0, 1);
    player_now(&st);
    CHECK(st.id == 1 && st.ms == 0 && !st.about.rate, "it is not said what opens now");
    NEED(until(wants), "song 1 is never decoded to its end");
    CHECK(st.id == 1 && st.about.ms == 1250 && !st.done, "song %d, %lld ms long", st.id, (long long)st.about.ms);
    player_next(song_file(2, 20000, 0), 2);
    NEED(until(in_2), "song 2 does not follow");
    NEED(until(is_done), "it does not end");
    CHECK(st.id == 2 && st.ms == st.about.ms, "at the end it is at %lld ms of song %d", (long long)st.ms, st.id);
    long a = find(1, 59999, 0), b = find(2, 0, 0), from = find(1, 2000, 0);
    CHECK(a > 0 && b == a + 1, "from one song to the next: %ld, then %ld", a, b);
    CHECK(from > 0 && a - from == 59999 - 2000, "song 1 took %ld frames for %d", a - from, 59999 - 2000);
    CHECK(find(2, 19999, 0) == b + 19999, "song 2 is not whole");
    /* it begins softly, and no step is larger than 10 ms up or down give */
    float most = 0;
    for (long i = 1; i < __atomic_load_n(&ntape, __ATOMIC_ACQUIRE); i++) if (i != b && fabsf(tape[i] - tape[i - 1]) > most) most = fabsf(tape[i] - tape[i - 1]);
    CHECK(most < 0.01f, "a click: a step of %g", (double)most);

    /* moved about while it plays: it goes on at just that frame, with no click */
    player_play(NULL, song_file(1, 400000, 0), 1, 0, 1);
    CHECK(until(at_100), "it does not play again after the end");
    int files = __atomic_load_n(&opened, __ATOMIC_RELAXED);
    long mark = __atomic_load_n(&ntape, __ATOMIC_ACQUIRE);
    player_play(NULL, song_file(1, 400000, 0), 1, 5000, 1);
    player_now(&st);
    CHECK(st.id == 1 && st.ms == 5000, "the new place is not said at once: %lld", (long long)st.ms);
    for (int i = 0; i < 2000 && (st.ms < 5200 || !st.about.rate); i++) { pump(); player_now(&st); }
    CHECK(find(1, 240000 + 3000, mark) > 0 && find(1, 240000 - 10, mark) < 0, "it does not go on at 5 s");
    CHECK(__atomic_load_n(&opened, __ATOMIC_RELAXED) == files, "the file was opened again for it");
    long to = __atomic_load_n(&ntape, __ATOMIC_ACQUIRE);
    most = 0;
    for (long i = mark + 1; i < to; i++) if (fabsf(tape[i] - tape[i - 1]) > most) most = fabsf(tape[i] - tape[i - 1]);
    CHECK(most < 0.02f, "a click: a step of %g when moved", (double)most);

    /* held: silence, the place kept, the stream closed after a while; then on from there */
    player_run(NULL, 0);
    NEED(until(stream_off), "the stream stays open");
    player_now(&st);
    int64_t ms = st.ms;
    CHECK(fabsf(tape[ntape - 1]) < 1e-6f, "held is not silent");
    for (int i = 0; i < 20; i++) pump();
    player_now(&st);
    CHECK(st.ms == ms && st.id == 1, "it moves while held");
    mark = ntape;
    player_run(NULL, 1);
    for (int i = 0; i < 2000 && st.ms < ms + 200; i++) { pump(); player_now(&st); }
    CHECK(find(1, (long)ms * 48 + 4000, mark) > 0, "it does not go on from where it was held");

    /* another song while held: none of the old one is heard with it */
    player_run(NULL, 0);
    for (int i = 0; i < 40; i++) pump();
    mark = __atomic_load_n(&ntape, __ATOMIC_ACQUIRE);
    __atomic_store_n(&slow, 30, __ATOMIC_RELAXED);
    player_play(NULL, song_file(2, 100000, 0), 2, 0, 1);
    NEED(until(at_100) && st.id == 2, "the other song does not play");
    long n = __atomic_load_n(&ntape, __ATOMIC_ACQUIRE), start = find(2, 3000, mark);
    float early = 0;
    for (long i = mark + 500; i < start - 3000 && i < n; i++) if (fabsf(tape[i]) > early) early = fabsf(tape[i]);
    CHECK(start > 0 && early < 0.002f, "the old song is heard first: %g", (double)early);

    /* many asked for in a row: the last one counts */
    for (int i = 0; i < 30; i++) player_play(NULL, song_file(3 + i % 4, 50000, 0), 3 + i % 4, i * 10, 1);
    player_play(NULL, song_file(2, 100000, 0), 2, 0, 1);
    CHECK(until(at_100) && st.id == 2, "song %d plays, not the last one asked for", st.id);
    __atomic_store_n(&slow, 0, __ATOMIC_RELAXED);

    /* what does not play, at first and as the next one */
    player_play(NULL, song_file(0, 0, 0), 7, 0, 1);
    CHECK(until(has_failed) && st.failed == 7 && !st.id, "a bad file: failed %d, song %d", st.failed, st.id);
    player_now(&st);
    CHECK(!st.failed, "it is said twice");
    player_play(NULL, -1, 7, 0, 1);
    CHECK(until(has_failed) && st.failed == 7, "no file");
    player_play(NULL, song_file(1, 9000, 0), 1, 0, 1);
    CHECK(until(wants), "a song after a bad one does not play");
    player_next(song_file(0, 0, 0), 7);
    CHECK(until(has_failed) && st.failed == 7 && st.id == 1 && st.wants_next, "a bad one that should follow: failed %d, song %d", st.failed, st.id);
    player_next(song_file(2, 9000, 0), 2);
    CHECK(until(in_2), "the one after that does not follow");
    /* one that breaks off: what there is of it is heard */
    mark = __atomic_load_n(&ntape, __ATOMIC_ACQUIRE);
    player_play(NULL, song_file(1, 90000, 10000), 1, 0, 1);
    CHECK(until(has_failed) && st.failed == 1, "a broken one is not said to be");
    CHECK(st.done || until(is_done), "a broken one does not end");
    CHECK(find(1, 9999 / 1024 * 1024, mark) > 0, "what there is of it is not heard");

    /* the same song again and again, as REPEAT does */
    player_play(NULL, song_file(3, 30000, 0), 3, 0, 1);
    NEED(until(wants), "no end");
    mark = __atomic_load_n(&ntape, __ATOMIC_ACQUIRE);
    player_next(song_file(3, 30000, 0), 3);
    NEED(until(wants), "no second end");
    CHECK(until(is_done), "it does not end after the repeat");
    for (int i = 0; i < 2; i++) {
        player_next(song_file(3, 30000, 0), 3);
        CHECK(until(in_next) && st.id == 3 && st.ms < 600, "it is not said that the song starts again: at %lld ms", (long long)st.ms);
        player_now(&st);
        CHECK(!st.next, "it is said twice");
        NEED(until(wants), "no end after the repeat");
    }
    CHECK(until(is_done), "it does not end after the last repeat");
    a = find(3, 29999, mark);
    CHECK(a > 0 && find(3, 0, a) == a + 1 && find(3, 29999, a + 1) == a + 30000, "the repeat has a gap");

    /* quieter while something is said over it, with no click, and back */
    player_play(NULL, song_file(4, 400000, 0), 4, 0, 1);
    CHECK(until(at_100), "no sound");
    mark = __atomic_load_n(&ntape, __ATOMIC_ACQUIRE);
    player_quiet(1);
    while (__atomic_load_n(&ntape, __ATOMIC_ACQUIRE) < mark + 6000) pump();
    n = __atomic_load_n(&ntape, __ATOMIC_ACQUIRE) - 1;
    CHECK(tape[n] > 0.12f && tape[n] < 0.16f, "quieter is %g of 0.5", (double)tape[n]);
    player_quiet(0);
    while (__atomic_load_n(&ntape, __ATOMIC_ACQUIRE) < n + 6000) pump();
    to = __atomic_load_n(&ntape, __ATOMIC_ACQUIRE);
    CHECK(tape[to - 1] > 0.5f, "it stays quiet: %g", (double)tape[to - 1]);
    most = 0;
    for (long i = mark + 1; i < to; i++) if (fabsf(tape[i] - tape[i - 1]) > most) most = fabsf(tape[i] - tape[i - 1]);
    CHECK(most < 0.02f, "a click: a step of %g when it gets quieter", (double)most);

    /* other headphones, another rate */
    player_play(NULL, song_file(4, 400000, 0), 4, 0, 1);
    CHECK(until(at_100), "no sound");
    __atomic_store_n(&phone_rate, 44100, __ATOMIC_RELAXED);
    NEED(until(is_lost), "the new rate goes unnoticed");
    player_play(NULL, song_file(4, 400000, 0), 4, 0, 1);
    CHECK(until(at_100) && !st.lost, "started again, it does not play at the new rate");
    capk_audio_stop(NULL);
    static float all[4096];
    player_heard(all, 4096);
    latency = 50;                                   /* at 44100 Hz 2205 samples */
    player_heard(x, 64);
    latency = 0;
    CHECK(!memcmp(x, all + 4096 - 2205 - 64, sizeof x), "the spectrum is not of what is heard");
    player_stop();
    for (int i = 0; i < 100; i++) pump();
    player_now(&st);
    CHECK(!st.id && __atomic_load_n(&decoders, __ATOMIC_RELAXED) == 0, "after a stop, song %d and %d decoders", st.id, decoders);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    dir = argv[1];
    test_tags();
    test_library();
    stopped = 0;
    test_spectrum();
    test_player();
    if (!fails) printf("ok   music: tags, library, spectrum, and no gap or click between songs (%d checks)\n", checks);
    return fails != 0;
}
