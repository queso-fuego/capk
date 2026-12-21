/* The screens of apps/music on the host, under ASan/UBSan: what FIND finds and shows, and which songs play
 * after one picked there. The library, the player and the phone are faked; music_test.c tests the first two.
 *   music_app_test DIR SANS BOLD      its screens go to DIR/NAME.png */
#define TEST "music-app"
#include "check.h"
#include "../apps/music/main.c"
#define LEAST_H 1
#include "phone.h"

/* ---- the library */
#define S(n, t, who, of) { .id = n, .path = "/dev/null", .title = t, .artist = who, .album = of, .ms = 200000 + n * 1000, .here = 1 }
static song all[] = {                               /* made up, in the order of their titles */
    S(1, "Autumn", "Björn Ek", "Seasons"), S(2, "Blue Harbor", "The Lanterns", "Tides"),
    S(3, "Déjà vu", "Noémie", "Première"), S(4, "Harbor Lights", "The Lanterns", "Tides"),
    S(5, "Low Water", "The Lanterns", "Tides"), S(6, "Tides", "Mara Quill", "Salt"),
    S(7, "Winter", "Björn Ek", "Seasons"), S(8, "夜の海", "波", ""),
};
enum { SONGS = sizeof all / sizeof *all };
static song *known[SONGS];
song **songs = known;
int nsongs = SONGS;
static int gone_song = -1;                          /* one that is not there any more */
void library_load(capk_app *a) { (void)a; for (int i = 0; i < SONGS; i++) known[i] = &all[i]; }
void library_scan(capk_app *a, void (*fn)(capk_app *a, int news)) { fn(a, 1); }
int library_scanning(int *done, int *of) { *done = *of = 0; return 0; }
song *library_path(const char *path) { (void)path; return NULL; }
song *library_given(int fd, const char *name) { (void)fd; (void)name; return NULL; }
int library_list(song ***l, int by)
{
    int n = 0;
    *l = realloc(*l, sizeof known);
    for (int i = 0; i < SONGS; i++) {               /* by album is only another order here */
        int k = by == BY_ALBUM ? SONGS - 1 - i : i;
        if (k != gone_song) (*l)[n++] = &all[k];
    }
    return n;
}

/* ---- the player */
static int plays, follows, moved_in;                /* the song it plays, the one to come */
static player_state heard;
void player_play(capk_app *a, int fd, int id, int64_t ms, int on)
{
    (void)a; (void)on;
    if (fd >= 0) close(fd);
    moved_in += id == plays;
    plays = id;
    follows = 0;
    heard = (player_state){ .id = id, .ms = ms };
}
void player_next(int fd, int id) { close(fd); follows = id; heard.wants_next = 0; }
void player_stop(void) { plays = follows = 0; heard = (player_state){ 0 }; }
int player_run(capk_app *a, int on) { (void)a; (void)on; return 0; }
void player_quiet(int on) { (void)on; }
void player_now(player_state *st) { *st = heard; heard.next = 0; }
int player_heard(float *out, int n) { (void)out; (void)n; return 0; }
int tags_read(int fd, int with, tags *t) { (void)fd; (void)with; memset(t, 0, sizeof *t); return -1; }
void tags_free(tags *t) { (void)t; }

/* ---- the runtime */
static capk_edit *typing;
static int64_t clock_ns = 5000000000000;
void capk_keyboard(capk_app *a, int on, capk_edit *e) { a->keyboard_up = on; a->keyboard_height = on ? 900 : 0; typing = e; }
int capk_keep(capk_app *a, void *s, size_t n) { (void)a; (void)s; (void)n; return 0; }
static void (*life)(int);
void capk_on_lifecycle(void (*fn)(int)) { life = fn; }
int capk_permission(capk_app *a, const char *name, int ask) { (void)a; (void)name; (void)ask; return 1; }
int capk_opened_file(capk_app *a, char *name, size_t n) { (void)a; (void)name; (void)n; return -1; }
int capk_load_into(capk_app *a, const char *name, void *s, size_t n) { (void)a; (void)name; (void)s; (void)n; return 0; }
int capk_save(capk_app *a, const char *name, const void *d, size_t n) { (void)a; (void)name; (void)d; (void)n; return 0; }
int capk_media(capk_app *a, int on, int64_t ms, capk_media_fn *fn) { (void)a; (void)on; (void)ms; (void)fn; return 0; }
void capk_media_song(capk_app *a, const capk_song *s) { (void)a; (void)s; }
int capk_thread(capk_call *work, capk_call *done, void *data) { (void)work; (void)done; (void)data; return -1; }
int capk_clipboard_set(capk_app *a, const char *s) { (void)a; (void)s; return 0; }
char *capk_clipboard_get(capk_app *a) { (void)a; return NULL; }
int capk_key_char(capk_app *a, const AInputEvent *e) { (void)a; (void)e; return 0; }
void capk_toast(capk_app *a, const char *text) { (void)a; (void)text; }
void capk_redraw(capk_app *a) { (void)a; }
void capk_animate(capk_app *a, int on) { (void)a; (void)on; }
int capk_timer_start(capk_timer *t, int ms, capk_call *fn, void *data) { (void)t; (void)ms; (void)fn; (void)data; return 0; }
void capk_timer_stop(capk_timer *t) { (void)t; }
int64_t capk_now_ns(void) { return clock_ns; }
int32_t AKeyEvent_getMetaState(const AInputEvent *e) { (void)e; return 0; }
float AMotionEvent_getAxisValue(const AInputEvent *e, int32_t axis, size_t i) { (void)e; (void)axis; (void)i; return 0; }
int64_t AMotionEvent_getEventTime(const AInputEvent *e) { (void)e; return clock_ns; }

static int look(const char *want, int press)        /* 1: a button of that name is shown, and pressed */
{
    capk_box b;
    const char *label;
    draw();
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) {
        if (strcmp(label, want)) continue;
        AInputEvent e = { (float)(b.x + b.w / 2), (float)(b.y + b.h / 2), AMOTION_EVENT_ACTION_DOWN, 0 };
        if (press) { app_input(&fake, &e); e.action = AMOTION_EVENT_ACTION_UP; app_input(&fake, &e); }
        return 1;
    }
    return 0;
}
static int press(const char *want) { return look(want, 1); }
static int is_shown(const char *want) { return look(want, 0); }
static int go_back(void)
{
    AInputEvent e = { 0, 0, AKEY_EVENT_ACTION_UP, AKEYCODE_BACK };
    return app_input(&fake, &e);
}
static void type_query(const char *s)               /* in place of what was there */
{
    CHECK(kept.finding && typing == &query, "the keyboard is not the search's");
    capk_edit_select(&fake, &query, 0, (int)strlen(kept.query));
    if (*s) capk_edit_insert(&fake, &query, s);
    else capk_edit_do(&fake, &query, CAPK_CUT);
    draw();
}
static int on_screen(const char *ids)               /* the songs shown, by their numbers */
{
    int n = 0;
    while (ids[n] && n < nshown && shown[n]->id == ids[n] - '0') n++;
    return !ids[n] && n == nshown;
}
static int queued(const char *ids)
{
    int n = 0;
    while (ids[n] && n < nqueue && queue[n]->id == ids[n] - '0') n++;
    return !ids[n] && n == nqueue;
}
static void hear_end(void)                          /* the song is heard to its end, and the next follows */
{
    heard.wants_next = 1;
    on_tick(NULL);
    if (follows) { plays = follows; follows = 0; heard = (player_state){ .id = plays, .next = 1 }; }
    else heard.done = 1;
    on_tick(NULL);
}

int main(int argc, char **argv)
{
    if (argc != 4 || chdir(argv[1])) { fprintf(stderr, "usage: music_app_test DIR SANS BOLD\n"); return 2; }
    font_path[0] = argv[2]; font_path[1] = argv[3];
    upright();
    fake.resumed = 1;
    app_init(&fake);
    life(1);
    CHECK(nlist == SONGS && on_screen("12345678"), "%d songs, %d shown", nlist, nshown);
    shot("list");
    CHECK(!go_back(), "back in the list does not leave the app");

    CHECK(press("FIND") && fake.keyboard_up && is_shown("CLOSE") && !is_shown("FIND"), "FIND does not open the search");
    CHECK(on_screen("12345678"), "with nothing typed, %d are shown", nshown);
    static const struct { const char *query, *ids; } looks[] = {
        { "harbor", "24" }, { "LANTERNS", "245" }, { "tides", "2456" }, { "tides lanterns", "245" }, { " lights   lan ", "4" },
        { "bjorn", "17" }, { "BJÖRN winter", "7" }, { "deja", "3" }, { "noemie premiere", "3" }, { "海", "8" }, { "zebra", "" },
        { "tides zebra", "" }, { "  ", "12345678" }, { "", "12345678" },
    };
    for (size_t i = 0; i < sizeof looks / sizeof *looks; i++) {
        type_query(looks[i].query);
        CHECK(on_screen(looks[i].ids), "\"%s\" finds %d songs", looks[i].query, nshown);
    }
    type_query("zebra");
    shot("nothing");

    /* one found plays, then the others found, and no more */
    type_query("tides lan");
    shot("found-typing");
    CHECK(press("Blue Harbor") && plays == 2 && kept.screen == PLAYER && !fake.keyboard_up, "a song found does not play");
    CHECK(queued("245"), "%d songs are to play", nqueue);
    CHECK(go_back() && kept.screen == LIST && kept.finding && on_screen("245"), "back does not lead to what was found");
    fake.dark = 1;
    shot("found");
    fake.dark = 0;
    shot("found-light");
    hear_end();
    CHECK(plays == 4 && now->id == 4, "song %d follows, not 4", plays);
    CHECK(press("CLOSE") && !kept.finding && on_screen("12345678") && queued("245"), "with the search closed they do not play on");
    set_shuffle(1);
    CHECK(nqueue == 3 && queue[0]->id == 4, "SHUFFLE takes in other songs: %d", nqueue);
    set_shuffle(0);
    CHECK(queued("245") && queue[at]->id == 4, "or they are not in order after it");
    gone_song = 4;                                  /* Low Water, by its index: deleted meanwhile */
    on_library(&fake, 1);
    CHECK(queued("24") && on_screen("1234678"), "a file deleted is still to play");
    gone_song = -1;
    on_library(&fake, 1);
    hear_end();
    CHECK(plays == 5, "song %d follows, not 5", plays);
    hear_end();
    CHECK(!playing && !plays, "it goes on after the last one found");

    /* the song that plays, picked from another list: it plays on, with other songs after it */
    CHECK(press("Low Water") && plays == 5 && queued("12345678"), "from the whole list, all are to play");
    go_back();
    heard.wants_next = 1;
    on_tick(NULL);
    CHECK(follows == 6, "song %d is to follow, not 6", follows);
    heard.ms = 100000;
    on_tick(NULL);
    press("FIND");
    type_query("lanterns");
    moved_in = 0;
    CHECK(press("Low Water") && moved_in == 1 && heard.ms == 100000 && queued("245") && !follows, "picked again among those found");
    hear_end();
    CHECK(!plays, "song %d follows the last of those found", plays);

    /* other orders, and back */
    go_back();
    CHECK(press("ALBUM") && on_screen("542"), "in another order, what was found is not kept");
    CHECK(press("TITLE") && on_screen("245"), "or in the first one again");
    capk_keyboard(&fake, 1, &query);
    CHECK(go_back() && !fake.keyboard_up && kept.finding, "back does not hide the keyboard first");
    CHECK(go_back() && !kept.finding && is_shown("FIND") && !go_back(), "back does not end the search");

    static const int sizes[][6] = { { 720, 1280, 50, 0, 0, 0 }, { 2400, 1080, 60, 60, 120, 0 }, { 2076, 2152, 100, 60, 0, 0 } };
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        size(sizes[i][0], sizes[i][1], sizes[i][2], sizes[i][3], sizes[i][4], sizes[i][5]);
        CHECK(press("FIND"), "no FIND at %d", fake.width);
        type_query("winter");
        if (i == 1) shot("wide-typing");
        capk_keyboard(&fake, 0, NULL);
        CHECK(press("Winter") && plays == 7 && press("LIST") && press("CLOSE"), "at %d", fake.width);
    }
    if (fails) { printf("music-app: %d of %d checks failed\n", fails, checks); return 1; }
    printf("ok   music-app: %d checks: finding, what plays after a song found, sizes\n", checks);
    return 0;
}
