/* Host-side test of apps/notes under ASan/UBSan: what FIND finds and shows, with the whole of main.c run and
 * the files, the keyboard and the clipboard faked. The device test types and saves for real.
 *   notes_test DIR SANS BOLD      its screens go to DIR/NAME.png */
#define TEST "notes"
#include "check.h"
#include "../apps/notes/main.c"
#include "phone.h"

/* ---- the runtime */
static const char *file;                            /* what notes.txt has at the start */
static capk_edit *typing;                           /* what the keyboard types into */
void *capk_load(capk_app *a, const char *name, size_t *size)
{
    (void)a;
    CHECK(!strcmp(name, "notes.txt"), "%s is read", name);
    *size = strlen(file);
    return strdup(file);
}
int capk_save(capk_app *a, const char *name, const void *d, size_t n)
{
    (void)a; (void)d; (void)n;
    CHECK(!strcmp(name, "notes.txt"), "%s is written", name);
    return 0;
}
void capk_keyboard(capk_app *a, int show, capk_edit *e) { a->keyboard_up = show; typing = e; }
int capk_keep(capk_app *a, void *state, size_t size) { (void)a; (void)state; (void)size; return 0; }
void capk_on_lifecycle(void (*fn)(int)) { (void)fn; }
void capk_widget(capk_app *a, void (*d)(capk_app *, capk_canvas *), void (*t)(capk_app *, int)) { (void)a; (void)d; (void)t; }
void capk_widget_tap(capk_box b, int what, const char *label) { (void)b; (void)what; (void)label; }
void capk_widget_update(capk_app *a) { (void)a; }
int capk_widget_count(capk_app *a) { (void)a; return 1; }
int capk_widget_pin(capk_app *a) { (void)a; return 0; }
char *capk_opened_text(capk_app *a, char *title, size_t size) { (void)a; (void)title; (void)size; return NULL; }
int capk_share_text(capk_app *a, const char *s) { (void)a; (void)s; return 0; }
int capk_clipboard_set(capk_app *a, const char *s) { (void)a; (void)s; return 0; }
char *capk_clipboard_get(capk_app *a) { (void)a; return NULL; }
int capk_key_char(capk_app *a, const AInputEvent *e) { (void)a; (void)e; return 0; }
void capk_toast(capk_app *a, const char *text) { (void)a; (void)text; }
void capk_redraw(capk_app *a) { (void)a; }
int capk_timer_start(capk_timer *t, int ms, capk_call *fn, void *data) { (void)t; (void)ms; (void)fn; (void)data; return 0; }
void capk_timer_stop(capk_timer *t) { (void)t; }
int32_t AKeyEvent_getMetaState(const AInputEvent *e) { (void)e; return 0; }
float AMotionEvent_getAxisValue(const AInputEvent *e, int32_t axis, size_t i) { (void)e; (void)axis; (void)i; return 0; }

static void touch(int x, int y)
{
    AInputEvent e = { (float)x, (float)y, AMOTION_EVENT_ACTION_DOWN, 0 };
    app_input(&fake, &e);
    e.action = AMOTION_EVENT_ACTION_UP;
    app_input(&fake, &e);
}
static int look(const char *want, int press)        /* 1: a button of that name is shown, and pressed */
{
    capk_box b;
    const char *label;
    draw();
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) {
        if (strcmp(label, want)) continue;
        if (press) touch(b.x + b.w / 2, b.y + b.h / 2);
        return 1;
    }
    return 0;
}
static int press(const char *want) { return look(want, 1); }
static int shown(const char *want) { return look(want, 0); }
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
static int found(int n, const char *first)          /* so many, and the text of the first starts so */
{
    return nhits == n && (!n || !strncmp(notes[hits[0].note].text, first, strlen(first)));
}

static const char *const texts[] = {                /* the last edited first */
    "Groceries\n[ ] Oat milk\n[x] Coffee beans\n[ ] Eggs, a dozen\n",
    "Trip to Köln\nThe train leaves at 9:40 from platform 7, and the café by the cathedral opens at eight, so there is time for coffee.\nHotel: near the river\n",
    "\nan untitled note, about xylophones\n",
    "Books\nSolaris\nΟδύσσεια\nВойна и мир\n吾輩は猫である\n",
    "Coffee\n18 g, 300 g of water, three minutes. Less coffee is weaker coffee.\n",
};
enum { TEXTS = sizeof texts / sizeof *texts };

static void check_around(void)
{
    char out[192], small[24];
    const note *n = &notes[1];
    int len = 0, at = capk_find(n->text, 0, "for coffee", &len), k = around(n, at, &len, out, sizeof out);
    CHECK(!strncmp(out, "…", 3) && !strncmp(out + k, "for coffee.", 11) && len == 10, "around a match: %s, %d", out, k);
    CHECK(k > 3 && out[3] != ' ' && n->text[at - k + 2] == ' ', "it does not start with a word: %s", out);
    at = capk_find(n->text, 0, "The train", &len);
    k = around(n, at, &len, out, sizeof out);
    CHECK(!k && !strncmp(out, "The train leaves", 16), "at a line's start: %s", out);
    at = capk_find(n->text, 0, "coffee. hotel", &len);
    k = around(n, at, &len, out, sizeof out);
    CHECK(len == 13 && !strncmp(out + k, "coffee. Hotel: near", 19), "over a line's end: %s", out);
    n = &notes[0];
    at = capk_find(n->text, 0, "oat", &len);
    k = around(n, at, &len, out, sizeof out);
    CHECK(!k && !strcmp(out, "Oat milk"), "in a todo: %s", out);
    for (size_t size = 8; size <= sizeof small; size++)         /* too long for where it goes */
        for (int i = 0; i < nnotes; i++)
            for (int p = 0; p < notes[i].len; p = next_char(notes[i].text, p)) {
                len = next_char(notes[i].text, p) - p;
                k = around(&notes[i], p, &len, small, size);
                CHECK(strlen(small) < size && len >= 0 && (!len || k + len <= (int)strlen(small)), "%d of %d in %zu bytes", len, k, size);
            }
}

int main(int argc, char **argv)
{
    if (argc != 4 || chdir(argv[1])) { fprintf(stderr, "usage: notes_test DIR SANS BOLD\n"); return 2; }
    font_path[0] = argv[2]; font_path[1] = argv[3];
    static char all[4096];
    for (int i = 0; i < TEXTS; i++)
        sprintf(all + strlen(all), "titled %d %zu\n%s\n", 1765000000 - i * 90000, strlen(texts[i]), texts[i]);
    file = all;
    upright();
    app_init(&fake);
    CHECK(nnotes == TEXTS && nhits == TEXTS, "%d notes, %d shown", nnotes, nhits);
    check_around();

    CHECK(!go_back(), "back in the list does not leave the app");
    CHECK(press("FIND") && fake.keyboard_up && !shown("FIND") && shown("CLOSE"), "FIND does not open the search");
    CHECK(nhits == TEXTS, "with nothing typed yet, %d notes are shown", nhits);
    static const struct { const char *query, *first; int n; } looks[] = {
        { "coffee", "Groceries", 3 }, { "COFFEE ", "Groceries", 3 }, { "  coffee  beans", "", 0 }, { "coffee beans", "Groceries", 1 },
        { "x", "\nan untitled", 1 }, { "[x]", "", 0 }, { "]", "", 0 }, { "KÖLN", "Trip", 1 }, { "CAFÉ", "Trip", 1 },
        { "ΟΔΎ", "Books", 1 }, { "οδυσσεια", "Books", 1 }, { "cafe", "Trip", 1 }, { "cafe\xcc\x81 by", "Trip", 1 },
        { "koln", "Trip", 1 }, { "война", "Books", 1 }, { "猫", "Books", 1 }, { "zebra", "", 0 }, { "   ", "Groceries", TEXTS },
        { "", "Groceries", TEXTS },
    };
    for (size_t i = 0; i < sizeof looks / sizeof *looks; i++) {
        type_query(looks[i].query);
        CHECK(found(looks[i].n, looks[i].first), "\"%s\" finds %d notes", looks[i].query, nhits);
    }
    type_query("zebra");
    shot("nothing");
    type_query("coffee");
    fake.dark = 1;
    shot("found");
    fake.dark = 0;
    shot("found-light");

    /* a note opened is at the place, and the search is still there after it */
    CHECK(press("Trip to Köln") && kept.open == 1 && !fake.keyboard_up, "a note found does not open");
    CHECK(!strncmp(notes[1].text + edit.cur, "coffee.", 7) && edit.cur == edit.sel, "it is not at the place found");
    shot("open");
    CHECK(go_back() && kept.open < 0 && kept.finding && nhits == 3, "back does not lead to what was found");
    CHECK(press("Coffee") && !edit.cur && press("LIST"), "a title found");
    CHECK(press("Coffee") && press("DELETE") && nhits == 2, "a note deleted is still found");
    CHECK(press("UNDO") && nhits == 3, "UNDO does not bring it back");

    /* in a long note, the place is on the screen */
    CHECK(press("Groceries"), "no Groceries");
    int first = kept.open;
    for (int i = 0; i < 200; i++) { move_to(&fake, notes[first].len); capk_edit_insert(&fake, &edit, "More of it\n"); }
    capk_edit_insert(&fake, &edit, "a needle");
    press("LIST");
    CHECK(nhits == 3, "after an edit %d are found", nhits);
    look("CLOSE", 0);
    touch(500, 150);                                /* in the search's line: the keyboard again */
    typing = &query;
    type_query("needle");
    CHECK(nhits == 1 && press("Groceries"), "the needle is not found");
    draw();
    capk_box at = capk_edit_place(&edit, edit.cur), v = view(&fake);
    CHECK(at.y > v.y && at.y + at.h < v.y + v.h, "the needle is at %d, out of sight", at.y);
    press("LIST");

    /* back: the keyboard, the search, the app */
    touch(500, 150);
    fake.keyboard_up = 1;
    CHECK(go_back() && !fake.keyboard_up && kept.finding, "back does not hide the keyboard first");
    CHECK(go_back() && !kept.finding && nhits == TEXTS && shown("FIND") && !go_back(), "back does not end the search");
    CHECK(press("FIND") && !*kept.query, "the last search is still there");
    type_query("coffee");
    CHECK(press("CLOSE") && !kept.finding && !fake.keyboard_up && nhits == TEXTS, "CLOSE does not end the search");
    press("FIND");
    type_query("coffee");
    CHECK(press("+ NOTE") && kept.open == 0 && !kept.finding, "+ NOTE while finding");
    go_back(); go_back();
    CHECK(kept.open < 0 && nhits == TEXTS, "an empty note is kept: %d", nhits);
    shot("list");

    static const int sizes[][6] = { { 720, 1280, 50, 0, 0, 0 }, { 2400, 1080, 60, 60, 120, 0 }, { 2076, 2152, 100, 60, 0, 0 } };
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        size(sizes[i][0], sizes[i][1], sizes[i][2], sizes[i][3], sizes[i][4], sizes[i][5]);
        draw();
        CHECK(press("FIND"), "no FIND at %d", fake.width);
        type_query("coffee");
        if (i == 1) shot("wide");
        CHECK(press("Coffee") && press("LIST") && press("CLOSE"), "at %d", fake.width);
    }
    if (!fails) printf("ok   notes: %d checks: finding, what is shown of it, notes opened from it, sizes\n", checks);
    return fails != 0;
}
