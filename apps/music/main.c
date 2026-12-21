/* music: plays the MP3, FLAC, Ogg and other sound files on the phone. A list of them, by title,
 * artist or album, or those that have what is typed in FIND; the playlists; and the song that plays, with its cover, a spectrum and a bar to move in it.
 * Android's codecs decode (capk_decode_open); player.c keeps the sound going, library.c the songs, playlists.c
 * the playlists. */
#include "capk.h"
#include "controls.h"
#include "library.h"
#include "player.h"
#include "playlists.h"
#include "spectrum.h"
#include "tags.h"
#include <android/keycodes.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <unistd.h>

enum { LIST, PLAYER };                  /* screens */
/* what the first screen lists: all songs; the playlists; the songs of one, to play, to change, or to add to
   among all songs; the playlists, to put the song that plays in */
enum { SONGS, LISTS, OPEN, EDIT, ADD, CHOOSE };
enum { OFF, ALL, ONE };                 /* repeat */

static struct {                         /* survives a restart: see capk_keep */
    int screen;
    float y;                            /* the list, scrolled, in pixels */
    int finding;                        /* the list shows the songs that have query */
    char query[64];
    int view, open;                     /* SONGS and so on, and the playlist's id */
} kept;

#define STATE 1                         /* its layout */
static struct {                         /* from one time to the next, in a file */
    int version, sort, shuffle, repeat;
    int64_t ms;
    char path[PATH];                    /* the song, and where in it */
    int from;                           /* the playlist that the queue is of, or 0. Files from before playlists end here */
} state = { .version = STATE, .sort = BY_TITLE };

static capk_app *app;
static capk_font *font, *bold;          /* NULL: the 5x7 font */
static int allowed;                     /* may read the phone's music */
#define MAY_READ "android.permission.READ_MEDIA_AUDIO"

static song **list;                     /* all of them, in the order chosen */
static int nlist;
static song **shown;                    /* of these, the ones on the screen */
static int nshown;
static char only[sizeof kept.query];    /* the queue has the songs that this finds; "": all */
static song **queue;                    /* in the order they play */
static int nqueue, at = -1;             /* now's place in it, or -1 */
static int coming = -1;                 /* the place of the one to follow without a gap */

static song *now;                       /* playing, or held; NULL: none yet */
static int playing;
static int loaded;                      /* the player has it; if not, it starts at now_ms */
static int64_t now_ms, length;
static capk_decode_info about;
static int given = -1;                  /* the file of a song that another app had opened here */
static int failures;                    /* songs in a row that did not play */

static capk_timer tick;                 /* while it plays */
static int bars_up;                     /* the spectrum has not come to rest */
static float moving = -1;               /* 0..1: where a finger holds the seek bar */
static capk_scroll scroll;              /* the list */

static void on_tick(void *data);
static void tell_song(void);

/* ------------------------------------------------------------------ the cover */

typedef struct { int id, fd, max, ok; capk_canvas img; } cover_job;
static capk_canvas cover;               /* now's; px NULL: it has none */
static int cover_id, cover_max;         /* the song it was looked for, and the size */

static void cover_work(void *data)
{
    cover_job *j = data;
    tags t;
    if (!tags_read(j->fd, 1, &t) && t.cover) j->ok = !capk_image_decode(t.cover, t.cover_size, j->max, j->max, &j->img);
    int big = j->ok ? j->img.w > j->img.h ? j->img.w : j->img.h : 0;
    if (big && big < j->max) {                  /* a small one is made bigger here, once, not at each draw */
        capk_canvas img = { NULL, j->img.w * j->max / big, j->img.h * j->max / big, 0 };
        img.stride = img.w;
        img.px = img.w > 0 && img.h > 0 ? calloc((size_t)img.w * (size_t)img.h, sizeof *img.px) : NULL;
        if (img.px) {
            capk_image_draw(&img, &j->img, 0, 0, img.w, img.h);
            capk_image_free(&j->img);
            j->img = img;
        }
    }
    tags_free(&t);
    close(j->fd);
}

static void cover_done(void *data)
{
    cover_job *j = data;
    if (now && j->id == now->id && j->max == cover_max) {
        capk_image_free(&cover);
        if (j->ok) { cover = j->img; LOGI("music: cover %dx%d", cover.w, cover.h); }
        tell_song();
        capk_redraw(app);
    } else if (j->ok) {
        capk_image_free(&j->img);
    }
    free(j);
}

static int open_song(const song *s)
{
    return s->path ? open(s->path, O_RDONLY | O_CLOEXEC) : given >= 0 ? fcntl(given, F_DUPFD_CLOEXEC, 0) : -1;
}

static void want_cover(int max)         /* to fit in max pixels */
{
    if (!now || max < 16 || (cover_id == now->id && cover_max == max)) return;
    if (cover_id != now->id) capk_image_free(&cover);
    cover_id = now->id;
    cover_max = max;
    cover_job *j = calloc(1, sizeof *j);
    if (!j) return;
    *j = (cover_job){ .id = now->id, .fd = open_song(now), .max = max };
    if (j->fd < 0 || capk_thread(cover_work, cover_done, j)) { if (j->fd >= 0) close(j->fd); free(j); }
}

/* ------------------------------------------------------------------ finding */

/* the next word of q into word; returns what is after it, or NULL if there is none */
static const char *next_word(const char *q, char word[sizeof kept.query])
{
    q += strspn(q, " ");
    int n = (int)strcspn(q, " ");
    snprintf(word, sizeof kept.query, "%.*s", n, q);
    return n ? q + n : NULL;
}

/* each word of q is in the title, the artist or the album */
static int has(const song *s, const char *q)
{
    char w[sizeof kept.query];
    int len;
    while ((q = next_word(q, w)))
        if (capk_find(s->title, 0, w, &len) < 0 && capk_find(s->artist, 0, w, &len) < 0 && capk_find(s->album, 0, w, &len) < 0) return 0;
    return 1;
}

static const char *asked(void) { return kept.view == ADD || (kept.view == SONGS && kept.finding) ? kept.query : ""; }

static void relist(void)                /* after a change to the list or to what is looked for */
{
    playlist *p = kept.view == OPEN || kept.view == EDIT ? playlist_of(kept.open) : NULL;
    song **more = realloc(shown, (size_t)((p ? p->n : nlist) + 1) * sizeof *more);
    nshown = 0;
    if (!more) return;
    shown = more;
    for (int i = 0; p && i < p->n; i++) if (p->e[i].s && p->e[i].s->here) shown[nshown++] = p->e[i].s;
    if (kept.view != SONGS && kept.view != ADD) return;
    for (int i = 0; i < nlist; i++) if (has(list[i], asked())) shown[nshown++] = list[i];
}

/* ------------------------------------------------------------------ the queue */

static void shuffle(song **q, int n)
{
    for (int i = n - 1; i > 0; i--) {
        uint32_t r;
        if (getrandom(&r, sizeof r, 0) != (ssize_t)sizeof r) r = (uint32_t)capk_now_ns();
        int k = (int)(r % (uint32_t)(i + 1));
        song *t = q[i]; q[i] = q[k]; q[k] = t;
    }
}

static int place_of(const song *s)
{
    for (int i = 0; i < nqueue; i++) if (queue[i] == s) return i;
    return -1;
}

/* the playlist or the list as it is now, or what only finds in that; shuffled, with now first */
static void make_queue(void)
{
    const playlist *p = playlist_of(state.from);
    int n = p ? p->n : nlist;
    song **more = realloc(queue, (size_t)(n + 1) * sizeof *more);
    if (!more) return;
    queue = more;
    nqueue = 0;
    for (int i = 0; i < n; i++) {
        song *s = p ? p->e[i].s : list[i];
        if (s && s->here && has(s, only)) queue[nqueue++] = s;
    }
    if (state.shuffle) shuffle(queue, nqueue);
    at = place_of(now);
    if (state.shuffle && at > 0) { queue[at] = queue[0]; queue[0] = now; at = 0; }
    coming = -1;
}

/* the place to go on to from at, by 1 or -1, past those that do not play; -1: none */
static int step(int by)
{
    for (int k = 0, i = at; k < nqueue; k++) {
        i += by;
        if (i < 0 || i >= nqueue) {
            if (state.repeat != ALL) return -1;
            i = by > 0 ? 0 : nqueue - 1;
        }
        if (!queue[i]->bad && queue[i]->here) return i;
    }
    return -1;
}

/* ------------------------------------------------------------------ playing */

static void save_state(void)
{
    state.ms = now_ms;
    snprintf(state.path, sizeof state.path, "%s", now && now->path ? now->path : "");
    capk_save(app, "music.state", &state, sizeof state);
}

/* the status bar icon: two notes, white on clear */
static const capk_canvas *status_icon(void)
{
    static uint32_t px[48 * 48];
    static capk_canvas c = { px, 48, 48, 48 };
    if (!px[40 * 48 + 12]) {
        uint32_t on = RGB(255, 255, 255);
        capk_circle(&c, 12, 38, 7, on);
        capk_circle(&c, 36, 34, 7, on);
        capk_rect(&c, 15, 9, 4, 30, on);
        capk_rect(&c, 39, 5, 4, 30, on);
        for (int i = 0; i < 8; i++) capk_line(&c, 15, 9 + i, 42, 5 + i, 1, on);
    }
    return &c;
}

/* the song and its cover, for the notification and the lock screen */
static int told;                                /* 0: they have not heard of any */
static void tell_song(void)
{
    static int64_t ms;
    static const uint32_t *px;
    const capk_canvas *c = now && cover_id == now->id && cover.px ? &cover : NULL;
    if (!now || (told == now->id && llabs(ms - length) < 1000 && px == (c ? c->px : NULL))) return;
    told = now->id;
    ms = length;
    px = c ? c->px : NULL;
    capk_media_song(app, &(capk_song){ now->title, now->artist, now->album, length, c, status_icon() });
}

static void on_media(capk_app *a, int what, int64_t arg);

static void run(int on)                         /* what the sound needs besides */
{
    if (on && player_run(app, 1)) {
        capk_toast(app, "The phone gives no sound output now");
        on = 0;
    }
    if (on && capk_media(app, 1, now_ms, on_media)) {
        capk_toast(app, "The phone lets no music play now");
        on = 0;
    }
    if (!on) {
        player_run(app, 0);
        capk_media(app, 0, now_ms, on_media);
    }
    if (on != playing) LOGI("music: %s at %lld ms", on ? "playing" : "held", (long long)now_ms);
    playing = on;
    capk_timer_start(&tick, 0, on_tick, NULL);
    capk_redraw(app);
}

static void set_now(song *s, int64_t ms)
{
    now = s;
    now_ms = ms;
    length = s->ms;
    memset(&about, 0, sizeof about);
    coming = -1;
}

/* play s from ms on, or hold it there */
static void start(song *s, int64_t ms, int play)
{
    set_now(s, ms);
    loaded = 0;
    if (!play) { run(0); return; }
    int fd = open_song(s);
    if (fd < 0) LOGE("music: %s does not open: %s", s->path ? s->path : s->title, strerror(errno));
    loaded = 1;
    LOGI("music: song %s from %lld ms", s->title, (long long)ms);
    player_play(app, fd, s->id, ms, 1);         /* -1: it fails, as a broken file does */
    run(1);
}

static void seek(int64_t ms)
{
    if (!now) return;
    if (length && ms > length - 500) ms = length - 500;
    if (ms < 0) ms = 0;
    LOGI("music: to %lld ms", (long long)ms);
    int fd = loaded ? open_song(now) : -1;
    coming = -1;
    now_ms = ms;
    if (fd >= 0) player_play(app, fd, now->id, ms, playing);
    capk_media(app, playing, ms, on_media);
    capk_redraw(app);
}

static void stop_playing(void)                  /* at the end: back to the start, held */
{
    LOGI("music: the end");
    player_stop();
    loaded = 0;
    now_ms = 0;
    run(0);
    save_state();
}

static void toggle(void)
{
    if (!now) {                                 /* nothing yet: the first one */
        make_queue();
        if (!nqueue) { state.from = 0; make_queue(); }
        if (!nqueue) return;
        at = 0;
        start(queue[0], 0, 1);
    } else if (playing) {
        run(0);
        save_state();
    } else if (loaded) {
        run(1);
    } else {
        now->bad = 0;
        start(now, now_ms, 1);
    }
}

static void skip(int by)
{
    if (!now) return;
    if (by < 0 && now_ms > 3000) { seek(0); return; }
    failures = 0;
    int i = step(by);
    if (i < 0) { if (by < 0) seek(0); return; }
    at = i;
    start(queue[i], 0, playing);
    save_state();
}

/* pressed in the notification, on the lock screen or on a headset; or another player starts */
static void on_media(capk_app *a, int what, int64_t arg)
{
    LOGI("music: told %d", what);
    if (what == CAPK_PLAY) { if (!playing) toggle(); }
    else if (what == CAPK_PAUSE) { if (playing) toggle(); }
    else if (what == CAPK_NEXT) skip(1);
    else if (what == CAPK_PREVIOUS) skip(-1);
    else if (what == CAPK_SEEK) seek(arg);
    else if (what == CAPK_QUIET) player_quiet((int)arg);
    capk_redraw(a);
}

/* play s, and after it the others that of finds, in the playlist from or in all songs (0) */
static void pick(song *s, const char *of, int from)
{
    int other = strcmp(only, of) || state.from != from, decoded = coming >= 0;
    state.from = from;
    snprintf(only, sizeof only, "%s", of);
    if (s == now && loaded) {
        if (other) make_queue();
        if (other && decoded) seek(now_ms);     /* the next song is another one now, perhaps */
        if (!playing) run(1);
        return;
    }
    failures = 0;
    s->bad = 0;
    now = s;
    make_queue();
    start(s, 0, 1);
    save_state();
}

/* playlist id is not as it was: if it plays, what follows may be another song */
static void requeue(int id)
{
    int was = at, decoded = coming >= 0;
    if (!now || state.from != id) return;
    was -= was >= 0 && was < nqueue && queue[was] == now;
    make_queue();
    if (at < 0) at = was < nqueue ? was : nqueue - 1;       /* now was taken out: go on with the one after it */
    if (decoded) seek(now_ms);
}

static void failed(song *s)
{
    char say[200];
    s->bad = 1;
    failures++;
    LOGE("music: %s does not play", s->path ? s->path : s->title);
    snprintf(say, sizeof say, "%.150s does not play", s->title);
    capk_toast(app, say);
}

/* see how far the player is, and keep it going */
static void follow(void)
{
    player_state st;
    if (!loaded) return;
    player_now(&st);
    if (st.failed) {
        song *s = songs[st.failed - 1];
        failed(s);
        if (!st.id) {                           /* it is not going on from another */
            int i = failures < 20 ? step(1) : -1;
            if (i < 0 || s != now || !playing) { player_stop(); loaded = 0; now_ms = 0; run(0); return; }
            at = i;
            start(queue[i], 0, 1);
            return;
        }
        coming = -1;
    }
    if (!st.id) return;
    if (st.next) {                              /* the one that was to follow is heard now: with REPEAT, perhaps the same */
        set_now(songs[st.id - 1], 0);
        at = place_of(now);
        LOGI("music: song %s follows", now->title);
        capk_media(app, playing, 0, on_media);
        save_state();
    }
    now_ms = st.ms;
    if (st.about.rate) {
        if (!about.rate) LOGI("music: %s, %d Hz, %d channels, %lld ms", st.about.codec, st.about.rate, st.about.channels, (long long)st.about.ms);
        about = st.about;
        failures = 0;
    }
    if (about.ms) length = about.ms;
    if (st.lost) { LOGI("music: the sound's rate changed"); start(now, now_ms, 1); return; }
    if (st.wants_next && coming < 0) {
        int again = state.repeat == ONE && !now->bad, i = again ? at : step(1);
        song *s = again ? now : i >= 0 ? queue[i] : NULL;
        int fd = s ? open_song(s) : -1;
        if (fd >= 0) { coming = i; player_next(fd, s->id); return; }
        if (s && s != now) { failed(s); return; }       /* the next tick tries the one after it */
    }
    if (st.done) stop_playing();
}

/* The spectrum is drawn 30 times a second: the whole screen at each of the display's frames
   would keep a processor busy for as long as the music plays. */
static void on_tick(void *data)
{
    static int64_t shown;
    int bars = kept.screen == PLAYER && (playing || bars_up) && app->resumed;
    (void)data;
    follow();
    if (!app->resumed) want_cover(cover_max ? cover_max : 512);         /* else it is asked for when it is drawn */
    tell_song();
    if (bars || now_ms / 1000 != shown) { shown = now_ms / 1000; capk_redraw(app); }
    if (playing || bars) capk_timer_start(&tick, bars ? 33 : app->resumed ? 100 : 250, on_tick, NULL);
}

static void set_shuffle(int on)
{
    state.shuffle = on;
    LOGI("music: shuffle %s", on ? "on" : "off");
    make_queue();
    save_state();
    if (loaded) seek(now_ms);                   /* if the next song is decoded already, it is the wrong one */
}

static void set_repeat(int how)
{
    static const char *const names[] = { "off", "all", "one" };
    state.repeat = how;
    LOGI("music: repeat %s", names[how]);
    save_state();
    if (loaded && coming >= 0) seek(now_ms);
}

static void on_library(capk_app *a, int news)   /* they were looked for; news: songs came or went */
{
    capk_redraw(a);
    if (!news) return;
    song **was = list;
    int n = nlist;
    list = NULL;
    nlist = library_list(&list, state.sort);
    playlists_resolve();
    if (nlist != n || (n && memcmp(was, list, (size_t)n * sizeof *list))) make_queue();     /* else it stays shuffled as it is */
    free(was);
    relist();
    if (!now && *state.path) {
        song *s = library_path(state.path);
        if (s && s->here) { set_now(s, state.ms); make_queue(); }
    }
}

static void sort(int by)
{
    state.sort = by;
    kept.y = 0;
    nlist = library_list(&list, by);
    relist();
    LOGI("music: by %s", by == BY_TITLE ? "title" : by == BY_ARTIST ? "artist" : "album");
    save_state();
}

/* ------------------------------------------------------------------ boxes */

typedef struct { uint32_t bg, bar, key, ink, dim, accent, on_accent, line, found; } palette;
static const palette light = {
    RGB(250, 247, 249), RGB(240, 232, 238), RGB(226, 214, 224), RGB(40, 24, 40), RGB(128, 110, 126),
    RGB(184, 44, 92), RGB(255, 255, 255), RGB(230, 221, 228), RGB(255, 222, 140),
};
static const palette dark = {
    RGB(20, 15, 22), RGB(34, 26, 38), RGB(54, 42, 60), RGB(240, 230, 238), RGB(150, 134, 150),
    RGB(240, 104, 142), RGB(30, 10, 20), RGB(42, 33, 46), RGB(98, 58, 28),
};

static int scale(capk_app *a) { return capk_dp(a, 2); }
static int px_big(capk_app *a) { return capk_dp(a, 16); }
static int px_small(capk_app *a) { return capk_dp(a, 13); }
static int row_h(capk_app *a) { return capk_dp(a, 60); }

typedef struct {
    capk_box bar, theme, allow;                             /* both screens */
    capk_box tabs, rows, mini, mini_play;                   /* the list; mini.h 0: no room for it */
    capk_box find, query, close;                            /* over the list; the last two while something is typed there */
    capk_box add;                                           /* over the player: the song into a playlist */
    capk_box back, art, name, bars, seek, track, keys;      /* the player; track: the line in seek */
} layout;

static layout lay_for(capk_app *a, int has_cover)
{
    layout L;
    capk_box S = capk_safe(a);
    int m = capk_dp(a, 16), bh = capk_dp(a, 56);
    memset(&L, 0, sizeof L);
    L.bar = (capk_box){ 0, 0, a->width, S.y + bh };
    L.theme = capk_theme_box(a, scale(a), bh, capk_dp(a, 8), capk_dp(a, 8));
    L.tabs = (capk_box){ S.x + m, S.y + bh, S.w - 2 * m, capk_dp(a, 40) };
    L.close = (capk_box){ S.x + S.w - capk_dp(a, 80), S.y + capk_dp(a, 8), capk_dp(a, 72), bh - capk_dp(a, 16) };
    L.query = (capk_box){ S.x + m, S.y, L.close.x - 2 * m - S.x, bh };
    L.find = L.theme;
    L.find.w = capk_dp(a, 64);
    L.find.x -= L.find.w + capk_dp(a, 8);
    L.add = (capk_box){ L.theme.x - capk_dp(a, 92), L.theme.y, capk_dp(a, 84), L.theme.h };
    int floor = capk_bottom(a), mh = capk_dp(a, 68);        /* over the keyboard */
    if (a->keyboard_up && floor - mh - L.tabs.y - L.tabs.h < 2 * row_h(a)) mh = 0;
    L.mini = (capk_box){ 0, floor - mh, a->width, mh ? a->height - floor + mh : 0 };
    L.mini_play = (capk_box){ S.x + S.w - capk_dp(a, 64), L.mini.y + capk_dp(a, 8), capk_dp(a, 52), capk_dp(a, 52) };
    int top = L.tabs.y + L.tabs.h + capk_dp(a, 8);
    L.rows = (capk_box){ 0, top, a->width, (now ? L.mini.y : a->keyboard_up ? floor : a->height) - top };
    if (L.rows.h < 0) L.rows.h = 0;
    L.allow = (capk_box){ S.x + S.w / 4, S.y + S.h / 2, S.w / 2, capk_dp(a, 56) };

    L.back = (capk_box){ S.x + capk_dp(a, 8), S.y + capk_dp(a, 8), capk_dp(a, 72), bh - capk_dp(a, 16) };
    /* from the bottom up: the buttons, the seek bar, the spectrum, the names; the cover in the rest */
    capk_box P = { S.x + m, S.y + bh, S.w - 2 * m, S.h - bh - m / 2 };
    int wide = S.w > S.h;
    if (wide) {
        L.art = (capk_box){ P.x, P.y, P.w * 2 / 5, P.h };
        P.x += L.art.w + 2 * m;
        P.w -= L.art.w + 2 * m;
    }
    int y = P.y + P.h;
    int kh = capk_dp(a, wide ? 56 : 72), sh = capk_dp(a, wide ? 44 : 56), nh = capk_dp(a, 76);
    L.keys = (capk_box){ P.x, y -= kh, P.w, kh };
    L.seek = (capk_box){ P.x, y -= sh, P.w, sh };
    L.track = (capk_box){ P.x + capk_dp(a, 8), y + capk_dp(a, 14), P.w - capk_dp(a, 16), capk_dp(a, 4) };
    int rest = y - P.y;
    int bars = wide || !has_cover ? rest - nh - m : rest * 22 / 100;
    if (bars > capk_dp(a, 220)) bars = capk_dp(a, 220);
    if (bars < 0) bars = 0;
    L.bars = (capk_box){ P.x, y - bars, P.w, bars };
    y -= bars + (bars ? m / 2 : 0);
    L.name = (capk_box){ P.x, y -= nh, P.w, nh };
    if (!wide) L.art = (capk_box){ P.x, P.y, P.w, y - m / 2 - P.y };
    if (L.art.h < 0) L.art.h = 0;
    return L;
}

static layout lay(capk_app *a) { return lay_for(a, cover.px != NULL); }

static int ntabs(void) { return kept.view == OPEN ? 3 : kept.view == EDIT || kept.view == CHOOSE ? 1 : 4; }
static capk_box tab(const layout *L, capk_app *a, int i) { return capk_cell(L->tabs, i, ntabs(), capk_dp(a, 6)); }

static capk_box query_box(capk_app *a) { return lay(a).query; }
static void rest(capk_app *a) { scroll = (capk_scroll){ 0 }; capk_animate(a, 0); }       /* the list, if it still moves */
static void on_query(capk_app *a)
{
    kept.y = 0;
    rest(a);
    relist();
    LOGI("music: found %d of %d", nshown, nlist);
}
static void on_enter(capk_app *a) { capk_keyboard(a, 0, NULL); }
static capk_edit query = { .text = kept.query, .size = sizeof kept.query, .box = query_box,
                           .changed = on_query, .enter = on_enter };

static void find(capk_app *a, int on)
{
    kept.finding = on;
    kept.query[0] = 0;
    query.cur = query.sel = query.menu = 0;
    kept.y = 0;
    rest(a);
    relist();
    if (on || a->keyboard_up) capk_keyboard(a, on, on ? &query : NULL);
    capk_redraw(a);
}

/* ------------------------------------------------------------------ playlists */

static int sure;                        /* DELETE was pressed once */
static song *dragged;                   /* in EDIT, by its handle; NULL: none */
static float drag_y;                    /* where the finger is */
static char name[sizeof lists->name];   /* the open playlist's, as it is typed */

static int listing(void) { return kept.view == LISTS || kept.view == CHOOSE; }  /* playlists, not songs */
static int nrows(void) { return listing() ? nlists : nshown; }

static void keep_lists(capk_app *a) { if (playlists_save(a)) capk_toast(a, "The playlists could not be saved"); }

static void go(capk_app *a, int view)
{
    kept.view = view;
    sure = 0;
    if (dragged) capk_animate(a, 0);
    dragged = NULL;
    find(a, 0);                                 /* nothing typed, and from the top */
    keep_lists(a);
}

static void on_name(capk_app *a)
{
    playlist *p = playlist_of(kept.open);
    (void)a;
    if (p) playlist_rename(p, name);
}
static void name_enter(capk_app *a)             /* a new one needs songs next */
{
    const playlist *p = playlist_of(kept.open);
    capk_keyboard(a, 0, NULL);
    keep_lists(a);
    if (p && !p->n) go(a, ADD);
}
static capk_edit naming = { .text = name, .size = sizeof name, .box = query_box, .changed = on_name, .enter = name_enter };

static void edit_list(capk_app *a)
{
    const playlist *p = playlist_of(kept.open);
    if (!p) return;
    strcpy(name, p->name);
    naming.sel = naming.menu = 0;
    naming.cur = (int)strlen(name);
    naming.follow = 1;
    go(a, EDIT);
    naming.sel = naming.cur;
}

static void new_list(capk_app *a, song *with)   /* its name is typed first */
{
    int id = playlist_new();
    if (!id) return;
    if (with) playlist_add(playlist_of(id), with);
    LOGI("music: a new playlist");
    kept.open = id;
    edit_list(a);
    capk_edit_select(a, &naming, 0, (int)strlen(name));
    capk_keyboard(a, 1, &naming);
}

static void delete_list(capk_app *a)
{
    if (!sure) { sure = 1; return; }
    playlist_delete(kept.open);
    if (state.from == kept.open) state.from = 0;        /* what is in the queue still plays */
    LOGI("music: a playlist deleted");
    save_state();
    go(a, LISTS);
}

static void put_in(capk_app *a, int id, song *s)        /* or take it out */
{
    playlist *p = playlist_of(id);
    if (!p) return;
    int i = playlist_find(p, s);
    if (i >= 0) playlist_remove(p, i);
    else if (playlist_add(p, s)) { capk_toast(a, "That song cannot be in a playlist"); return; }
    LOGI("music: %s a playlist, which has %d now", i >= 0 ? "out of" : "into", p->n);
    keep_lists(a);
    requeue(id);
}

static void add_shown(capk_app *a)
{
    playlist *p = playlist_of(kept.open);
    char say[64];
    if (!p) return;
    int was = p->n;
    for (int i = 0; i < nshown; i++) playlist_add(p, shown[i]);
    snprintf(say, sizeof say, "%d song%s added", p->n - was, p->n - was == 1 ? "" : "s");
    capk_toast(a, say);
    LOGI("music: %s", say);
    keep_lists(a);
    requeue(kept.open);
}

static void drag_to(const layout *L, int rh)    /* the dragged song goes where the finger is */
{
    playlist *p = playlist_of(kept.open);
    int to = (int)floorf((drag_y - (float)L->rows.y + kept.y) / (float)rh), from = 0;
    if (!p || !nshown) return;
    to = to < 0 ? 0 : to >= nshown ? nshown - 1 : to;
    while (from < nshown && shown[from] != dragged) from++;
    if (from == nshown || from == to) return;
    playlist_move(p, playlist_find(p, dragged), playlist_find(p, shown[to]));
    relist();
}

static void drop_song(capk_app *a)
{
    if (!dragged) return;
    dragged = NULL;
    capk_animate(a, 0);
    LOGI("music: a song moved");
    keep_lists(a);
    requeue(kept.open);
}

static capk_edit *typed(void)                   /* what is typed into on this screen, or NULL */
{
    if (kept.screen != LIST) return NULL;
    return kept.view == EDIT ? &naming : kept.view == ADD || (kept.view == SONGS && kept.finding) ? &query : NULL;
}
static int has_theme(void) { return kept.screen == PLAYER || (!typed() && kept.view != CHOOSE); }

/* ------------------------------------------------------------------ drawing */

enum { SHUFFLE, PREV, PLAY, NEXT, REPEAT, KEYS };

/* a button with a picture; its label is for the tests, as capk_theme_button's */
static void key_button(capk_canvas *c, capk_app *a, capk_box b, int what, const palette *p)
{
    static const char *const labels[KEYS] = { "SHUFFLE", "PREV", "PLAY", "NEXT", "REPEAT" };
    int on = (what == SHUFFLE && state.shuffle) || (what == REPEAT && state.repeat), main = what == PLAY;
    uint32_t ink = main ? p->on_accent : on ? p->accent : what == SHUFFLE || what == REPEAT ? p->dim : p->ink;
    int u = (b.h < b.w ? b.h : b.w) / 2, cx = b.x + b.w / 2, cy = b.y + b.h / 2, t = capk_dp(a, 2);
    int most = capk_dp(a, main ? 34 : 26);
    if (u > most) u = most;
    capk_box face = main ? (capk_box){ cx - u, cy - u, 2 * u, 2 * u } : b;
    uint32_t behind = main && kept.screen == LIST ? p->bar : p->bg;
    capk_button(c, face, 1, behind, behind, what == PLAY && playing ? "PAUSE" : labels[what]);
    static const char *const again[] = { "Repeat: off", "Repeat: all", "Repeat: this song" };
    capk_access_is(what != SHUFFLE ? 0 : on ? CAPK_ON : CAPK_OFF,
                   what == SHUFFLE ? "Shuffle" : what == PREV ? "Previous song" : what == NEXT ? "Next song"
                   : what == REPEAT ? again[state.repeat] : playing ? "Pause" : "Play");
    if (main) capk_circle(c, cx, cy, u, p->accent);
    int h = u * 7 / 10, w = h * 9 / 10, e = u / 3;
    if (what == PLAY) {
        play_sign(c, cx, cy, u, playing, ink);
    } else if (what == PREV || what == NEXT) {
        int left = what == PREV, bar = w / 5 + 1;
        triangle(c, cx - w / 2 + (left ? bar : -bar) / 2, cy - h / 2, w, h, left, ink);
        capk_rect(c, left ? cx - w / 2 - bar / 2 - 1 : cx + w / 2 - bar / 2 + 1, cy - h / 2, bar, h, ink);
    } else if (what == SHUFFLE) {
        int x0 = cx - u / 2, x1 = cx + u / 2, d = u / 3, q = u / 4;
        for (int s = -1; s <= 1; s += 2) {
            capk_line(c, x0, cy - s * d, cx - q, cy - s * d, t, ink);
            capk_line(c, cx - q, cy - s * d, cx + q, cy + s * d, t, ink);
            capk_line(c, cx + q, cy + s * d, x1, cy + s * d, t, ink);
            triangle(c, x1, cy + s * d - e / 2, e * 2 / 3, e, 0, ink);
        }
    } else {
        int x0 = cx - u / 2, x1 = cx + u / 2, d = u / 3;
        capk_line(c, x0, cy - d, x1, cy - d, t, ink);           /* round, with an arrow on each way */
        capk_line(c, x0, cy + d, x1, cy + d, t, ink);
        capk_line(c, x0, cy - d, x0, cy + d / 4, t, ink);
        capk_line(c, x1, cy + d, x1, cy - d / 4, t, ink);
        triangle(c, x1 - e / 3, cy - d - e / 2, e * 2 / 3, e, 0, ink);
        triangle(c, x0 - e / 3, cy + d - e / 2, e * 2 / 3, e, 1, ink);
        if (state.repeat == ONE) {
            capk_circle(c, x1, cy - d, e * 4 / 5, p->accent);
            capk_text_center(c, (capk_box){ x1 - e, cy - d - e, 2 * e, 2 * e }, capk_text_fit(t, 1, e, "1"), p->on_accent, "1");
        }
    }
}

/* what kind of file now is. Android decodes FLAC while it reads the file, so that its codec is
   "raw", as a WAV file's: the file's ending tells them apart. */
static const char *kind_text(void)
{
    static const char *const names[][2] = { { "mpeg", "MP3" }, { "mp4a-latm", "AAC" }, { "vorbis", "Ogg Vorbis" }, { "opus", "Opus" }, { "flac", "FLAC" } };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) if (!strcmp(about.codec, names[i][0])) return names[i][1];
    const char *dot = now->path ? strrchr(now->path, '.') : NULL;
    if (strcmp(about.codec, "raw")) return about.codec;
    return dot && !strcasecmp(dot, ".flac") ? "FLAC" : dot && !strcasecmp(dot, ".wav") ? "WAV" : "PCM";
}

static void below_text(char *d, size_t n, const song *s, int album_first)      /* the line under a title */
{
    const char *x = album_first ? s->album : s->artist, *y = album_first ? s->artist : s->album;
    snprintf(d, n, "%s%s%s", x, *x && *y ? "  \302\267  " : "", y);             /* a middle dot */
}

static void text_middle(capk_canvas *c, capk_font *f, int px, int x, int y, int w, uint32_t color, const char *s)
{
    int tw = capk_font_width(f, px, s);
    capk_font_cut(c, f, tw < w ? x + (w - tw) / 2 : x, y, w, px, color, s);
}

/* the ground of each word looked for, in s as it is drawn at x, y and cut at w */
static void draw_found(capk_canvas *c, const palette *p, int px, int x, int y, int w, const char *s)
{
    char word[sizeof kept.query], part[600];
    for (const char *q = asked(); (q = next_word(q, word)); )
        for (int len, i = 0; (i = capk_find(s, i, word, &len)) >= 0 && i + len < (int)sizeof part; i += len) {
            snprintf(part, sizeof part, "%.*s", i, s);
            int l = capk_font_width(font, px, part);
            snprintf(part, sizeof part, "%.*s", len, s + i);
            int r = l + capk_font_width(font, px, part);
            if (r > w) r = w;
            if (r <= l) break;
            capk_rect(c, x + l, y, r - l, capk_font_line(font, px), p->found);
        }
}

static void draw_tick(capk_canvas *c, capk_app *a, int x, int y, int on, const palette *p)     /* 20dp wide, middle at y */
{
    int d = capk_dp(a, 20), t = capk_dp(a, 2);
    y -= d / 2;
    capk_rect(c, x, y, d, d, on ? p->accent : p->dim);
    if (!on) { capk_rect(c, x + t, y + t, d - 2 * t, d - 2 * t, p->bg); return; }
    capk_line(c, x + d / 4, y + d / 2, x + d * 2 / 5, y + d * 7 / 10, t, p->on_accent);
    capk_line(c, x + d * 2 / 5, y + d * 7 / 10, x + d * 3 / 4, y + d * 3 / 10, t, p->on_accent);
}

static int side(capk_app *a) { return capk_dp(a, 48); }         /* of a row's cross and handle in EDIT */

static void draw_playlists(capk_canvas *c, capk_app *a, const layout *L, const palette *p)
{
    capk_box S = capk_safe(a);
    int rh = row_h(a), m = capk_dp(a, 16), big = px_big(a), small = px_small(a);
    int bl = capk_font_line(font, big), sl = capk_font_line(font, small), x = S.x + m, w = S.w - 2 * m;
    for (int i = (int)kept.y / rh; i < nlists; i++) {
        int y = L->rows.y + i * rh - (int)kept.y, ty = y + (rh - bl - sl) / 2, right = 0;
        if (y >= L->rows.y + L->rows.h) break;
        char text[64], len[16];
        int64_t ms;
        int n = playlist_count(&lists[i], &ms), in = kept.view == CHOOSE && now && playlist_find(&lists[i], now) >= 0;
        capk_box seen = capk_cross(capk_cross((capk_box){ x, y, w, rh }, L->rows), S);
        if (seen.h) capk_button(c, seen, 1, p->bg, p->bg, lists[i].name);
        if (kept.view == CHOOSE) {
            if (seen.h) capk_access_is(in ? CAPK_ON : CAPK_OFF, NULL);
            draw_tick(c, a, x + w - capk_dp(a, 24), y + rh / 2, in, p);
            right = capk_dp(a, 40);
        }
        snprintf(text, sizeof text, "%d song%s%s%s", n, n == 1 ? "" : "s", ms ? "  \302\267  " : "", ms ? clock_text(len, sizeof len, ms) : "");
        capk_font_cut(c, font, x, ty, w - right, big, state.from == lists[i].id && now ? p->accent : p->ink, lists[i].name);
        capk_font_cut(c, font, x, ty + bl, w - right, small, p->dim, text);
        capk_rect(c, x, y + rh - 1, w, 1, p->line);
    }
    capk_scroll_bar(c, a, kept.y, nlists * rh, L->rows, p->key);
}

static void draw_rows(capk_canvas *c, capk_app *a, const layout *L, const palette *p)
{
    capk_box S = capk_safe(a);
    int rh = row_h(a), m = capk_dp(a, 16), big = px_big(a), small = px_small(a);
    int bl = capk_font_line(font, big), sl = capk_font_line(font, small), x = S.x + m, w = S.w - 2 * m;
    int cross = kept.view == EDIT ? side(a) - m : 0;
    const playlist *into = kept.view == ADD ? playlist_of(kept.open) : NULL;
    char text[600], len[16];
    for (int i = (int)kept.y / rh; i < nshown; i++) {
        const song *s = shown[i];
        int y = L->rows.y + i * rh - (int)kept.y, ty = y + (rh - bl - sl) / 2;
        if (y >= L->rows.y + L->rows.h) break;
        capk_box seen = capk_cross(capk_cross((capk_box){ x, y, w, rh }, L->rows), S);  /* a button, to the tests */
        if (cross) {
            seen.x += cross;                    /* what is left of it takes the song out, a finger at its right moves it */
            seen.w -= cross;
        }
        if (seen.h) capk_button(c, seen, 1, p->bg, p->bg, s->title);
        if (s == dragged) capk_rect(c, 0, y, a->width, rh, p->bar);
        int lw = 0;
        if (cross) {
            int cx = S.x + side(a) / 2, cy = y + rh / 2, r = capk_dp(a, 5), t = capk_dp(a, 2), hx = x + w - capk_dp(a, 22);
            capk_box b = capk_cross((capk_box){ S.x, y, side(a), rh }, L->rows);
            snprintf(text, sizeof text, "REMOVE %d", i + 1);
            if (b.h) {
                uint32_t under = s == dragged ? p->bar : p->bg;
                capk_button(c, b, 1, under, under, text);
                snprintf(text, sizeof text, "Take out %.500s", s->title);
                capk_access_is(0, text);
            }
            capk_line(c, cx - r, cy - r, cx + r, cy + r, t, p->accent);
            capk_line(c, cx - r, cy + r, cx + r, cy - r, t, p->accent);
            for (int k = -1; k <= 1; k++) capk_rect(c, hx, cy + k * capk_dp(a, 6) - t / 2, capk_dp(a, 20), t, p->dim);
            lw = side(a) + cross;
        } else if (into) {
            int in = playlist_find(into, s) >= 0;
            if (seen.h) capk_access_is(in ? CAPK_ON : CAPK_OFF, NULL);
            draw_tick(c, a, x + w - capk_dp(a, 24), y + rh / 2, in, p);
            lw = capk_dp(a, 40);
        } else if (s->ms) {
            clock_text(len, sizeof len, s->ms);
            lw = capk_font_width(font, small, len);
            capk_font_text(c, font, x + w - lw, y + (rh - sl) / 2, small, p->dim, len);
            lw += m;
        }
        below_text(text, sizeof text, s, state.sort == BY_ALBUM);
        draw_found(c, p, big, x + cross, ty, w - lw, s->title);
        draw_found(c, p, small, x + cross, ty + bl, w - lw, text);
        capk_font_cut(c, font, x + cross, ty, w - lw, big, s == now ? p->accent : s->bad ? p->dim : p->ink, s->title);
        capk_font_cut(c, font, x + cross, ty + bl, w - lw, small, *asked() ? p->ink : p->dim, text);
        capk_rect(c, x, y + rh - 1, w, 1, p->line);
    }
    capk_scroll_bar(c, a, kept.y, nshown * rh, L->rows, p->key);
}

static capk_timer count;
static void on_count(void *data) { (void)data; capk_redraw(app); }

static void draw_list(capk_canvas *c, capk_app *a, const layout *L, const palette *p)
{
    const char *const tabs[][4] = {
        [SONGS] = { "TITLE", "ARTIST", "ALBUM", "LISTS" }, [LISTS] = { "TITLE", "ARTIST", "ALBUM", "LISTS" },
        [OPEN] = { "PLAY ALL", "ADD", "EDIT" }, [EDIT] = { sure ? "TAP AGAIN TO DELETE" : "DELETE PLAYLIST" },
        [ADD] = { "TITLE", "ARTIST", "ALBUM", "ADD ALL" }, [CHOOSE] = { "+ NEW PLAYLIST" },
    };
    const playlist *open = playlist_of(kept.open);
    capk_box S = capk_safe(a);
    int m = capk_dp(a, 16), px = capk_dp(a, 18), done, of, scanning = library_scanning(&done, &of);
    char text[600];
    if (listing()) draw_playlists(c, a, L, p);
    else if (allowed || nlist) draw_rows(c, a, L, p);
    capk_rect(c, 0, 0, a->width, L->rows.y, p->bg);
    capk_rect(c, L->bar.x, L->bar.y, L->bar.w, L->bar.h, p->bar);
    if (kept.view == LISTS) snprintf(text, sizeof text, "%d playlist%s", nlists, nlists == 1 ? "" : "s");
    else if (kept.view == CHOOSE) snprintf(text, sizeof text, "Add to");
    else if (kept.view == OPEN) snprintf(text, sizeof text, "%s", open ? open->name : "");
    else if (!allowed) snprintf(text, sizeof text, "Music");
    else if (scanning && !nlist && of) snprintf(text, sizeof text, "Reading %d of %d", done, of);
    else if (scanning && !nlist) snprintf(text, sizeof text, "Looking for music");
    else snprintf(text, sizeof text, "%d song%s", nlist, nlist == 1 ? "" : "s");
    if (scanning && !nlist) capk_timer_start(&count, 200, on_count, NULL);      /* how many were read by then */
    if (typed()) {
        capk_edit *e = typed();
        capk_box q = L->query;
        int big = px_big(a), y = q.y + (q.h - capk_font_line(font, big)) / 2;
        e->font = font;
        e->px = big;
        if (!*e->text) capk_font_cut(c, font, q.x + capk_dp(a, 4), y, q.w, big, p->dim, e == &naming ? "Its name" : "Title, artist or album");
        capk_edit_draw(a, c, e, p->ink, p->accent, kept.view == SONGS || a->keyboard_up);
        capk_rect(c, q.x, y + capk_font_line(font, big) + capk_dp(a, 2), q.w, capk_dp(a, 1), p->dim);
        capk_button_fit(c, a, L->close, scale(a), p->key, p->ink, kept.view == SONGS ? "CLOSE" : "DONE");
        if (nlist && !nshown && e == &query) capk_text_center(c, L->rows, scale(a), p->dim, "NOTHING FOUND");
    } else {
        const char *more = kept.view == LISTS ? "NEW" : kept.view == SONGS && nlist ? "FIND" : NULL;
        int x = kept.view == OPEN ? L->back.x + L->back.w + m : S.x + m;
        int right = kept.view == CHOOSE ? L->close.x : more ? L->find.x : L->theme.x;
        capk_font_cut(c, bold, x, S.y + (L->bar.h - S.y - capk_font_line(bold, px)) / 2, right - x - m, px, p->ink, text);
        if (has_theme()) capk_theme_button(c, a, L->theme, scale(a), p->key, p->ink);
        else capk_button_fit(c, a, L->close, scale(a), p->key, p->ink, "DONE");
        if (more) capk_button_fit(c, a, L->find, scale(a), p->key, p->ink, more);
        if (kept.view == OPEN) capk_button_fit(c, a, L->back, scale(a), p->key, p->ink, "BACK");
    }
    if (nlist || kept.view != SONGS || nlists) for (int i = 0; i < ntabs(); i++) {
        int on = kept.view == SONGS || kept.view == ADD ? state.sort == i : kept.view == LISTS ? i == 3 : sure;
        capk_button_fit(c, a, capk_inset(tab(L, a, i), capk_dp(a, 4)), scale(a), on ? p->accent : p->key, on ? p->on_accent : p->ink, tabs[kept.view][i]);
        capk_access_is(on ? CAPK_CHOSEN : 0, NULL);
    }
    const char *empty = listing() && !nlists ? "There are no playlists yet." : kept.view == OPEN && !nshown ? "There are no songs in it yet: ADD shows those to choose from." : NULL;
    if (empty) {
        capk_box b = { S.x + 2 * m, L->rows.y + capk_dp(a, 40), S.w - 4 * m, capk_dp(a, 90) };
        capk_font_wrap(c, font, b, px_big(a), p->dim, empty, NULL, NULL);
    } else if (kept.view == SONGS && !allowed) {
        capk_box b = { S.x + 2 * m, L->allow.y - capk_dp(a, 96), S.w - 4 * m, capk_dp(a, 90) };
        capk_font_wrap(c, font, b, px_big(a), p->dim, "To list the music on this phone, the app needs the permission to read it.", NULL, NULL);
        capk_button_fit(c, a, L->allow, scale(a), p->accent, p->on_accent, "ALLOW");
    } else if (kept.view == SONGS && !nlist && !scanning) {
        capk_box b = { S.x + 2 * m, S.y + S.h / 3, S.w - 4 * m, S.h / 2 };
        capk_font_wrap(c, font, b, px_big(a), p->dim, "There is no music on this phone yet. MP3, FLAC, Ogg, Opus, M4A and WAV files "
                       "in its shared storage show up here.", NULL, NULL);
    }
    if (!now || !L->mini.h) return;
    int bl = capk_font_line(font, px_big(a)), sl = capk_font_line(font, px_small(a)), w = L->mini_play.x - S.x - 2 * m;
    int y = L->mini_play.y + (L->mini_play.h - bl - sl) / 2;
    capk_rect(c, L->mini.x, L->mini.y, L->mini.w, L->mini.h, p->bar);
    capk_rect(c, 0, L->mini.y, a->width, capk_dp(a, 2), p->key);
    if (length) capk_rect(c, 0, L->mini.y, (int)((int64_t)a->width * now_ms / length), capk_dp(a, 2), p->accent);
    below_text(text, sizeof text, now, 0);
    capk_font_cut(c, bold, S.x + m, y, w, px_big(a), p->ink, now->title);
    capk_font_cut(c, font, S.x + m, y + bl, w, px_small(a), p->dim, text);
    capk_access(c, (capk_box){ L->mini.x, L->mini.y, L->mini_play.x - L->mini.x, L->mini.h }, CAPK_BUTTON, NULL);
    key_button(c, a, L->mini_play, PLAY, p);
}

#define MAX_BARS 64
static float level[MAX_BARS], peak[MAX_BARS];

/* the spectrum's bars, 0..1, which fall slower than they rise */
static void move_bars(int n)
{
    static float x[SPECTRUM_IN], db[MAX_BARS];
    static int64_t last;
    int rate = playing && loaded ? player_heard(x, SPECTRUM_IN) : 0;
    int64_t t = capk_now_ns();
    float dt = t - last < 100000000 ? (float)(t - last) / 1e9f : 0.1f;
    last = t;
    bars_up = 0;
    if (rate) spectrum(x, rate, db, n);
    for (int i = 0; i < n; i++) {
        /* music has less the higher it is, about 3 dB an octave: with that made up, the bars are even */
        float v = rate ? (db[i] + 72 + 24 * (float)i / (float)n) / 66 : 0;
        v = v < 0 ? 0 : v > 1 ? 1 : v;
        float fall = dt * 1.8f;
        level[i] = v > level[i] ? level[i] + (v - level[i]) * (1 - expf(-dt * 40)) : level[i] - fall > v ? level[i] - fall : v;
        peak[i] = level[i] > peak[i] ? level[i] : peak[i] - dt * 0.35f > level[i] ? peak[i] - dt * 0.35f : level[i];
        bars_up |= peak[i] > 0.001f;
    }
}

static void draw_player(capk_canvas *c, capk_app *a, const palette *p)
{
    layout L = lay(a);
    int art = L.art.w < L.art.h ? L.art.w : L.art.h;
    /* asked for at the size it has when there is one, so that it comes once */
    if (now && !cover.px && cover_id != now->id) {
        layout with = lay_for(a, 1);
        want_cover(with.art.w < with.art.h ? with.art.w : with.art.h);
    } else if (cover.px) {
        want_cover(art);
    }
    capk_rect(c, L.bar.x, L.bar.y, L.bar.w, L.bar.h, p->bar);
    capk_button_fit(c, a, L.back, scale(a), p->key, p->ink, "LIST");
    if (now && now->path) capk_button_fit(c, a, L.add, scale(a), p->key, p->ink, "+ LIST");
    capk_theme_button(c, a, L.theme, scale(a), p->key, p->ink);
    if (!now) return;

    if (cover.px && art > 0) {
        int big = cover.w > cover.h ? cover.w : cover.h, w = cover.w, h = cover.h;
        if (big != art) { w = cover.w * art / big; h = cover.h * art / big; }   /* a small one, or turned just now */
        capk_image_draw(c, &cover, L.art.x + (L.art.w - w) / 2, L.art.y + (L.art.h - h) / 2, w, h);
    } else if (L.art.h > capk_dp(a, 60)) {      /* none: a note */
        int u = art / 12, x = L.art.x + L.art.w / 2, y = L.art.y + L.art.h / 2;
        if (u > capk_dp(a, 16)) u = capk_dp(a, 16);
        capk_circle(c, x, y, 5 * u, p->bar);
        capk_circle(c, x - u, y + u + u / 2, u * 5 / 4, p->key);
        capk_rect(c, x, y - 5 * u / 2, u / 2, 4 * u, p->key);
        for (int i = 0; i < u; i++) capk_line(c, x, y - 5 * u / 2 + i, x + 2 * u, y - 3 * u / 2 + i, 2, p->key);
    }

    int big = capk_dp(a, 21), small = capk_dp(a, 15), y = L.name.y + capk_dp(a, 4);
    char text[600], t[16];
    text_middle(c, bold, big, L.name.x, y, L.name.w, p->ink, now->title);
    y += capk_font_line(bold, big);
    below_text(text, sizeof text, now, 0);
    if (*text) text_middle(c, font, small, L.name.x, y, L.name.w, p->dim, text);

    /* the spectrum */
    int cell = capk_dp(a, 8), n = L.bars.w / cell;
    if (n > MAX_BARS) n = MAX_BARS;
    if (n > 0 && L.bars.h > capk_dp(a, 12)) {
        move_bars(n);
        for (int i = 0; i < n; i++) {
            int x0 = L.bars.x + i * L.bars.w / n, x1 = L.bars.x + (i + 1) * L.bars.w / n - capk_dp(a, 2);
            int low = L.bars.y + L.bars.h, h = (int)(level[i] * (float)L.bars.h), k = (int)(peak[i] * (float)L.bars.h), thin = capk_dp(a, 2);
            capk_rect(c, x0, low - h - thin, x1 - x0, h + thin, p->accent);
            capk_rect(c, x0, low - k - thin, x1 - x0, thin, p->dim);
        }
    }

    /* the seek bar, the times under it */
    float f = moving >= 0 ? moving : length ? (float)now_ms / (float)length : 0;
    int ty = L.track.y + capk_dp(a, 14);
    seek_bar(c, a, L.track, f, moving >= 0, p->key, p->accent);
    char at[60], all[16];
    snprintf(at, sizeof at, "%s of %s", clock_text(t, sizeof t, now_ms), clock_text(all, sizeof all, length));
    if (length) capk_access_slider(c, (capk_box){ L.track.x, L.seek.y, L.track.w, L.seek.h }, "Place in the song", f, at);
    capk_font_text(c, font, L.track.x, ty, px_small(a), p->dim, clock_text(t, sizeof t, moving >= 0 ? (int64_t)(moving * (float)length) : now_ms));
    if (length) {
        clock_text(t, sizeof t, length);
        capk_font_text(c, font, L.track.x + L.track.w - capk_font_width(font, px_small(a), t), ty, px_small(a), p->dim, t);
    }
    if (about.rate && L.track.w > capk_dp(a, 220)) {
        snprintf(text, sizeof text, "%s  %g kHz  %d kbps", kind_text(), about.rate / 1000.0, about.kbps);
        text_middle(c, font, px_small(a), L.track.x, ty, L.track.w, p->dim, text);
    }
    for (int i = 0; i < KEYS; i++) key_button(c, a, capk_cell(L.keys, i, KEYS, 0), i, p);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    capk_clear(c, p->bg);
    follow();
    if (kept.screen == PLAYER) { draw_player(c, a, p); return; }
    layout L = lay(a);
    int foot = now || a->keyboard_up ? 0 : a->height - capk_bottom(a);        /* the last row can come out from under the system's bar */
    if (dragged) {                              /* at an edge the list goes on under it */
        float edge = (float)row_h(a) * 0.8f, low = (float)(L.rows.y + L.rows.h);
        if (drag_y < (float)L.rows.y + edge) kept.y -= a->dt * edge * 8;
        else if (drag_y > low - edge) kept.y += a->dt * edge * 8;
    }
    capk_scroll_move(a, &scroll, &kept.y, nrows() * row_h(a) + foot - L.rows.h);
    if (dragged) drag_to(&L, row_h(a));
    draw_list(c, a, &L, p);
    if (typed()) capk_edit_over(a, c, typed(), p->accent);
}

/* ------------------------------------------------------------------ input */

static void show(capk_app *a, int screen)
{
    kept.screen = screen;
    rest(a);
    moving = -1;
    if (a->keyboard_up) capk_keyboard(a, 0, NULL);
    capk_timer_start(&tick, 0, on_tick, NULL);
    capk_redraw(a);
}

static void press_player(capk_app *a, const layout *L, float x, float y)
{
    if (capk_inside(L->back, x, y)) { show(a, LIST); return; }
    if (now && now->path && capk_inside(L->add, x, y)) { show(a, LIST); go(a, CHOOSE); return; }
    for (int i = 0; i < KEYS; i++) {
        if (!capk_inside(capk_cell(L->keys, i, KEYS, 0), x, y)) continue;
        if (i == SHUFFLE) set_shuffle(!state.shuffle);
        else if (i == PREV) skip(-1);
        else if (i == PLAY) toggle();
        else if (i == NEXT) skip(1);
        else set_repeat((state.repeat + 1) % 3);
        capk_redraw(a);
    }
}

static void press_tab(capk_app *a, int i)
{
    int was = sure;
    sure = 0;
    if (kept.view == OPEN && i == 0 && nshown) {
        pick(shown[state.shuffle ? (int)((uint64_t)capk_now_ns() / 1000 % (uint64_t)nshown) : 0], "", kept.open);
        show(a, PLAYER);
    } else if (kept.view == OPEN && i) {
        if (i == 1) go(a, ADD);
        else edit_list(a);
    } else if (kept.view == EDIT) {
        sure = was;
        delete_list(a);
    } else if (kept.view == CHOOSE) {
        new_list(a, now);
    } else if (kept.view != OPEN && i == 3) {
        if (kept.view == ADD) add_shown(a);
        else go(a, LISTS);
    } else if (kept.view != OPEN) {
        if (kept.view == LISTS) go(a, SONGS);
        sort(i);
    }
}

static void tap_row(capk_app *a, int i, float x)
{
    if (kept.view == LISTS) { kept.open = lists[i].id; go(a, OPEN); }
    else if (kept.view == CHOOSE) { if (now) put_in(a, lists[i].id, now); }
    else if (kept.view == ADD) put_in(a, kept.open, shown[i]);
    else if (kept.view == EDIT) { if (x < (float)(capk_safe(a).x + side(a))) { put_in(a, kept.open, shown[i]); relist(); } }
    else { pick(shown[i], asked(), kept.view == OPEN ? kept.open : 0); show(a, PLAYER); }
}

/* DONE, BACK and the system's back: out of what the list shows. 0: there is nothing to leave */
static int leave(capk_app *a)
{
    if (kept.view == OPEN) go(a, LISTS);
    else if (kept.view == EDIT || kept.view == ADD) go(a, OPEN);
    else if (kept.view == CHOOSE) { go(a, SONGS); show(a, PLAYER); }
    else if (kept.view == SONGS && kept.finding) find(a, 0);
    else return 0;
    return 1;
}

static void press_list(capk_app *a, const layout *L, float x, float y)
{
    if (now && capk_inside(L->mini, x, y)) {
        if (capk_inside(L->mini_play, x, y)) toggle();
        else show(a, PLAYER);
    } else if (kept.view == SONGS && !allowed && capk_inside(L->allow, x, y)) {
        capk_permission(a, MAY_READ, 1);
    }
    if (capk_inside(kept.view == OPEN ? L->back : L->close, x, y) && (kept.view == OPEN || !has_theme())) leave(a);
    else if (kept.view == LISTS && capk_inside(L->find, x, y)) new_list(a, NULL);
    else if (kept.view == SONGS && !kept.finding && nlist && capk_inside(L->find, x, y)) find(a, 1);
    else if (nlist || kept.view != SONGS || nlists)
        for (int i = 0; i < ntabs(); i++) if (capk_inside(tab(L, a, i), x, y)) { press_tab(a, i); break; }
    capk_redraw(a);
}

static int touch(capk_app *a, const AInputEvent *e)
{
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    int what = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    layout L = lay(a);
    if (kept.screen == LIST && kept.view == EDIT && what == AMOTION_EVENT_ACTION_DOWN && capk_inside(L.rows, x, y)
        && x > (float)(capk_safe(a).x + capk_safe(a).w - side(a) - capk_dp(a, 8))) {
        int i = (int)((y - (float)L.rows.y + kept.y) / (float)row_h(a));
        if (i < nshown) { rest(a); dragged = shown[i]; drag_y = y; capk_animate(a, 1); return 1; }
    }
    if (dragged) {
        drag_y = y;
        if (what == AMOTION_EVENT_ACTION_UP || what == AMOTION_EVENT_ACTION_CANCEL) drop_song(a);
        capk_redraw(a);
        return 1;
    }
    if (kept.screen == LIST && capk_scroll_input(a, &scroll, &kept.y, e, allowed || nlist || listing() ? L.rows : (capk_box){ 0, 0, 0, 0 }, row_h(a))) {
        int i = (int)((y - (float)L.rows.y + kept.y) / (float)row_h(a));
        if (i >= 0 && i < nrows()) tap_row(a, i, x);
        sure = 0;
        capk_redraw(a);
        return 1;
    }
    if (what == AMOTION_EVENT_ACTION_DOWN) {
        moving = -1;
        if (has_theme() && capk_inside(L.theme, x, y)) capk_set_theme(a, a->theme + 1);
        else if (kept.screen == LIST) { if (!scroll.on) press_list(a, &L, x, y); }
        else if (now && length && capk_inside(L.seek, x, y)) moving = 0;        /* set below */
        else press_player(a, &L, x, y);
        capk_redraw(a);
    }
    if (moving < 0) return 1;
    if (what == AMOTION_EVENT_ACTION_UP) seek((int64_t)((double)moving * (double)length));
    moving = what == AMOTION_EVENT_ACTION_UP || what == AMOTION_EVENT_ACTION_CANCEL ? -1 : seek_at(L.track, x);
    capk_redraw(a);
    return 1;
}

static int key(capk_app *a, const AInputEvent *e)
{
    int code = AKeyEvent_getKeyCode(e), down = AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN, player = kept.screen == PLAYER;
    if (code == AKEYCODE_BACK) {
        if (!player && !a->keyboard_up && (kept.view == LISTS || (kept.view == SONGS && !kept.finding))) return 0;
        if (down) return 1;
        if (player) show(a, LIST);
        else if (a->keyboard_up) { capk_keyboard(a, 0, NULL); capk_redraw(a); }
        else leave(a);
        return 1;
    }
    /* a keyboard's keys, and those of a headset */
    if (code == AKEYCODE_SPACE || code == AKEYCODE_MEDIA_PLAY_PAUSE || code == AKEYCODE_HEADSETHOOK) { if (down) toggle(); }
    else if (code == AKEYCODE_MEDIA_PLAY) { if (down && !playing) toggle(); }
    else if (code == AKEYCODE_MEDIA_PAUSE || code == AKEYCODE_MEDIA_STOP) { if (down && playing) toggle(); }
    else if (code == AKEYCODE_MEDIA_NEXT || (player && code == AKEYCODE_N)) { if (down) skip(1); }
    else if (code == AKEYCODE_MEDIA_PREVIOUS || (player && code == AKEYCODE_P)) { if (down) skip(-1); }
    else if (player && code == AKEYCODE_DPAD_RIGHT) { if (down) seek(now_ms + 10000); }
    else if (player && code == AKEYCODE_DPAD_LEFT) { if (down) seek(now_ms - 10000); }
    else return 0;
    capk_redraw(a);
    return 1;
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (typed() && capk_edit_input(a, typed(), e)) return 1;
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) return key(a, e);
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    return touch(a, e);
}

/* ------------------------------------------------------------------ starting */

static void on_life(int resumed)
{
    if (!resumed) {                             /* it plays on, and the spectrum rests */
        follow();
        save_state();
        drop_song(app);
        keep_lists(app);
        return;
    }
    allowed = capk_permission(app, MAY_READ, 0);
    LOGI("music: %s", allowed ? "may read the music" : "no permission to read the music");
    if (allowed) library_scan(app, on_library);
    capk_redraw(app);
}

void app_init(capk_app *a)
{
    static int once;
    char file[256];
    app = a;
    if (!once) {                                /* once per process; activities come and go */
        once = 1;
        font = capk_font_system("sans-serif");
        bold = capk_font_system_style("sans-serif", 1, 0);
        if (!bold) bold = font;
        size_t size;
        void *was = capk_load(a, "music.state", &size);
        if (was && (size == sizeof state || size == offsetof(__typeof__(state), from))) memcpy(&state, was, size);
        free(was);
        if (state.version != STATE) memset(&state, 0, sizeof state);
        state.version = STATE;
        state.path[sizeof state.path - 1] = 0;
        if (state.sort < 0 || state.sort > BY_ALBUM) state.sort = BY_TITLE;
        if (state.repeat < 0 || state.repeat > ONE) state.repeat = OFF;
        library_load(a);
        playlists_load(a);
        on_library(a, 1);
    }
    int restored = capk_keep(a, &kept, sizeof kept);
    query.cur = query.sel = (int)strlen(kept.query);
    if ((kept.view == OPEN || kept.view == EDIT || kept.view == ADD) && !playlist_of(kept.open)) kept.view = LISTS;
    if (kept.view == CHOOSE && !now) kept.view = SONGS;
    if (kept.view == EDIT) strcpy(name, playlist_of(kept.open)->name);
    naming.cur = naming.sel = (int)strlen(name);
    relist();
    capk_on_lifecycle(on_life);
    int fd = restored ? -1 : capk_opened_file(a, file, sizeof file);
    if (fd == -2) capk_toast(a, "That file could not be opened");
    if (fd < 0) return;
    if (given >= 0) close(given);
    given = fd;
    song *s = library_given(fd, file);
    if (!s) return;
    LOGI("music: given %s", file);
    pick(s, "", 0);
    kept.screen = PLAYER;
}
