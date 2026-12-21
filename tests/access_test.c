/* Host-side test of runtime/access.c under ASan/UBSan: what a screen reader finds of the frames that are
 * drawn: which nodes, named how, in what order and list, and whether each keeps its id. The part of
 * runtime/jni.c that talks to Android is faked. */
#define TEST "access"
#include "check.h"
#include "../runtime/access.c"

enum { W = 400, H = 800 };
static uint32_t px[(H + 10) * (W + 16)];
static capk_canvas cv = { px, W, H, W + 16 };           /* rows longer than the screen, as a window's may be */
static capk_app app = { .dpi = 160, .width = W, .height = H };

static int reader_at, last_changed, typed;
static char typed_from[100];
void capk__access_ring(int *id, uint32_t *color, int *thick) { *id = reader_at; *color = RGB(0, 255, 0); *thick = 4; }
void capk__access_changed(capk_app *a, int changed) { (void)a; last_changed = changed; }
void capk__access_typed(const capk__node *n, const char *old) { (void)n; typed++; snprintf(typed_from, sizeof typed_from, "%s", old ? old : "-"); }
jobject capk__access_provider(JNIEnv *env, jobject view) { (void)env; (void)view; return NULL; }
jobject capk__access_info(JNIEnv *env, int id) { (void)env; (void)id; return NULL; }
jobject capk__access_focus(JNIEnv *env, int which_) { (void)env; (void)which_; return NULL; }
int capk__access_do(JNIEnv *env, int id, int action, jobject args) { (void)env; (void)id; (void)action; (void)args; return 0; }

static void begin(void) { capk__access->begin(&cv); }
static const node *end(int want, const char *what)
{
    int n;
    capk__access->end(&app, &cv);
    const node *all = capk__access_nodes(&n);
    NEED(n == want, "%s: %d nodes, not %d", what, n, want);
    return all;
}
static const node *named(const char *label)
{
    for (int i = 0; i < nshown; i++) if (!strcmp(shown[i].label, label)) return &shown[i];
    static const node no;
    return &no;
}
static void button(int x, int y, int w, int h, const char *label) { capk_button(&cv, (capk_box){ x, y, w, h }, 1, 1, 2, label); }

static void test_names(void)
{
    begin();
    capk_clear(&cv, 0);
    button(10, 100, 100, 40, "PLAY");
    capk_text(&cv, 10, 20, 2, 1, "Title");
    button(120, 100, 100, 40, "+");
    capk_access_is(CAPK_ON, "More");
    capk_button(&cv, (capk_box){ 0, 200, 300, 60 }, 1, 1, 1, "A long title");      /* a row: drawn again, cut, and more */
    capk_text(&cv, 5, 205, 1, 2, "A long");
    capk_text(&cv, 5, 240, 1, 2, "by someone");
    capk_text(&cv, 250, 205, 1, 2, "3:21");
    capk_text(&cv, 5, 310, 1, 2, "SPEED");
    capk_text(&cv, 5, 330, 1, 2, "3 km/h");
    capk_access(&cv, (capk_box){ 0, 300, 100, 60 }, CAPK_TEXT, NULL);
    capk_access(&cv, (capk_box){ 0, 400, 100, 60 }, CAPK_TEXT, NULL);              /* nothing in it */
    capk_text_wrap(&cv, (capk_box){ 0, 500, 60, 90 }, 1, 1, "words that are wrapped", NULL, NULL);
    capk_access_slider(&cv, (capk_box){ 0, 600, 100, 40 }, "Loud", 0.25f, "low");
    const node *n = end(7, "names");
    if (stopped) return;
    static const struct { int kind; const char *label; } want[] = { { CAPK_TEXT, "Title" }, { CAPK_BUTTON, "PLAY" },
        { CAPK_BUTTON, "More" }, { CAPK_BUTTON, "A long title, 3:21, by someone" }, { CAPK_TEXT, "SPEED, 3 km/h" },
        { CAPK_TEXT, "words that are wrapped" }, { CAPK_SLIDER, "Loud" } };
    for (int i = 0; i < 7; i++)
        CHECK((n[i].kind & 15) == want[i].kind && !strcmp(n[i].label, want[i].label), "node %d is %d '%s'", i, n[i].kind & 15, n[i].label);
    CHECK(n[2].kind & CAPK_ON && !(n[1].kind & CAPK_ON), "the switch");
    CHECK(n[6].at == 250 && n[6].most == 1000 && !strcmp(n[6].value, "low"), "the slider is at %d", n[6].at);
    CHECK(capk__access_at(15, 105) == n[1].id && !capk__access_at(390, 790), "what is at a place");
}

static void test_hidden(void)
{
    static uint32_t other[100 * 100];
    capk_canvas elsewhere = { other, 100, 100, 100 }, part = { px + 100 * cv.stride + 50, 60, 60, cv.stride };
    begin();
    button(10, 100, 100, 40, "UNDER");
    button(10, 760, 100, 100, "PART");
    capk_text(&cv, 10, 810, 1, 1, "below the screen");
    capk_text(&cv, 10, -20, 1, 1, "above it");
    capk_text(&elsewhere, 10, 10, 1, 1, "a widget");
    capk_rect(&cv, 0, 50, W, 200, 3);                   /* a menu */
    capk_text(&part, 5, 10, 1, 1, "IN A PART");
    capk_text(&part, 5, 70, 1, 1, "under it");
    end(2, "hidden");
    CHECK(named("PART")->box.h == 40, "a button half out of sight is not cut: %d", named("PART")->box.h);
    CHECK(named("IN A PART")->box.x == 55 && named("IN A PART")->box.y == 110, "a part's text is at %d, %d",
          named("IN A PART")->box.x, named("IN A PART")->box.y);
}

static void rows(int down, int extra)
{
    char s[20];
    begin();
    capk_text(&cv, 10, 10, 2, 1, "Top");
    capk_access_list(&cv, (capk_box){ 0, 100, W, 400 }, (float)down, 600);
    for (int i = down / 50; i * 50 - down < 400; i++) {
        snprintf(s, sizeof s, "Row %d", i);
        button(0, 100 + i * 50 - down, W, 50, s);
    }
    button(0, 600, 100, 50, extra ? "STOP" : "RECORD");
}
static void test_ids(void)
{
    rows(0, 0);
    end(11, "a list");
    int id[20], list = shown[1].id, rec = named("RECORD")->id;
    char s[20];
    for (int i = 0; i < 8; i++) { snprintf(s, sizeof s, "Row %d", i); id[i] = named(s)->id; }
    CHECK(list && shown[1].kind == CAPK_LIST && shown[2].parent == list && shown[9].parent == list, "the rows are not in the list");
    CHECK(!shown[0].parent && !shown[10].parent, "what is around the list is in it");
    rows(0, 0);
    end(11, "again");
    CHECK(!last_changed && named("Row 3")->id == id[3], "the same frame is said to be another");
    rows(100, 1);
    end(11, "scrolled");
    CHECK(last_changed, "a moved list is not said to change");
    for (int i = 2; i < 8; i++) { snprintf(s, sizeof s, "Row %d", i); CHECK(named(s)->id == id[i], "%s has a new id", s); }
    CHECK(named("Row 8")->id > 0 && named("Row 9")->id != named("Row 8")->id, "the new rows' ids");
    CHECK(named("STOP")->id == rec && named("STOP")->was & CAPK__SAYS, "RECORD that became STOP is another");
    CHECK(shown[1].id == list && shown[1].was & CAPK__MOVED && shown[1].at == 100, "the list does not say that it moved");
    for (int i = 0; i < nshown; i++)
        for (int k = 0; k < i; k++) CHECK(shown[i].id != shown[k].id, "two nodes have id %d", shown[i].id);
}

static capk_box field(capk_app *a) { (void)a; return (capk_box){ 0, 0, 100, 50 }; }
static void test_field(void)
{
    char text[40] = "[ ] caf\303\251";
    capk_edit e = { .text = text, .size = sizeof text, .box = field };
    begin();
    capk_text(&cv, 5, 5, 1, 1, "caf\303\251");
    capk__access->field(&cv, field(&app), &e);
    const node *n = end(1, "a field");
    if (stopped) return;
    CHECK(n->kind == CAPK_FIELD && !strcmp(n->label, text) && n->edit == &e, "it is '%s'", n->label);
    strcat(text, "s");
    e.cur = e.sel = 10;
    begin();
    capk__access->field(&cv, field(&app), &e);
    end(1, "typed");
    CHECK(typed == 1 && !strcmp(typed_from, "[ ] caf\303\251"), "typing: %d, from '%s'", typed, typed_from);
    e.cur = 4;
    begin();
    capk__access->field(&cv, field(&app), &e);
    end(1, "the cursor");
    CHECK(typed == 2 && !strcmp(typed_from, "-") && !last_changed, "a moved cursor: %d, '%s'", typed, typed_from);
}

/* more than it has room for, and any bytes: nothing is written past an end, and a label is not cut in a character */
/* two columns: the left one first, not row by row */
static void test_order(void)
{
    static const char *const want[] = { "TOP", "Page 1", "left 1", "left 2", "right 1", "right 2", "BOTTOM" };
    for (int bar = 0; bar < 2; bar++) {
        begin();
        button(0, 700, 400, 60, "BOTTOM");
        capk_access(&cv, (capk_box){ 180, 380, 40, 40 }, CAPK_BUTTON, "Page 1");
        capk_access(&cv, (capk_box){ 0, 100, 190, 200 }, CAPK_TEXT, "left 1");
        capk_access_is(CAPK_AFTER, NULL);
        capk_access(&cv, (capk_box){ 0, 400, 190, 200 }, CAPK_TEXT, "left 2");
        capk_access_is(CAPK_AFTER, NULL);
        capk_access(&cv, (capk_box){ 210, 100, 190, 250 }, CAPK_TEXT, "right 1");
        capk_access_is(CAPK_AFTER, NULL);
        capk_access(&cv, (capk_box){ 210, 420, 190, 200 }, CAPK_TEXT, "right 2");
        capk_access_is(CAPK_AFTER, NULL);
        if (bar) capk_rect(&cv, 170, 370, 60, 60, 0);          /* what they follow is hidden: they stay together */
        button(0, 0, 400, 60, "TOP");
        const node *n = end(bar ? 6 : 7, "two columns");
        for (int i = 0, k = 0; i < 7; i++) {
            if (bar && i == 1) continue;
            CHECK(!strcmp(n[k].label, want[i]), "%d: number %d is %s, not %s", bar, k, n[k].label, want[i]);
            k++;
        }
    }
    begin();
    capk_access(&cv, (capk_box){ 0, 100, 190, 200 }, CAPK_TEXT, "the first of all");
    capk_access_is(CAPK_AFTER, NULL);
    end(1, "after nothing");
}

static void test_much(void)
{
    static char big[LABEL * 2 + 1];
    for (int i = 0; i + 2 <= LABEL * 2; i += 2) memcpy(big + i, "\303\251", 2);
    memmove(big + 1, big, LABEL * 2 - 1);
    big[0] = 'x';
    begin();
    for (int i = 0; i < 40; i++) capk_access(&cv, (capk_box){ 0, i * 10, 10, 10 }, CAPK_BUTTON, big);
    capk__access->end(&app, &cv);
    CHECK(nshown > 5 && nshown < 40, "%d big labels", nshown);
    size_t len = strlen(shown[0].label);
    CHECK(len > LABEL - 3 && len <= LABEL && len % 2 == 1, "a label of %zu bytes", len);
    srand(1);
    for (int k = 0; k < 60; k++) {
        begin();
        for (int i = 0; i < 600; i++) {
            capk_box b = { rand() % W - 40, rand() % H - 40, rand() % 90, rand() % 90 };
            char s[6] = { (char)(rand() % 256), (char)(rand() % 256), (char)(rand() % 256) };
            int what = rand() % 8;
            if (what == 0) capk_access_list(&cv, b, (float)(rand() % 9), 9);
            else if (what == 1) capk_rect(&cv, b.x, b.y, b.w, b.h, 0);
            else if (what == 2) capk_access_slider(&cv, b, s, (float)(rand() % 9) / 3 - 1, k % 2 ? s : NULL);
            else if (what < 5) capk_text(&cv, b.x, b.y, 1, 0, s);
            else capk_access(&cv, b, 1 + rand() % 3, rand() % 3 ? s : NULL);
            if (rand() % 4 == 0) capk_access_is(CAPK_AFTER, NULL);
        }
        reader_at = nshown ? shown[rand() % nshown].id : 0;
        capk__access->end(&app, &cv);
        for (int i = 0; i < nshown; i++) {
            const node *n = &shown[i];
            CHECK(n->id > 0 && n->box.x >= 0 && n->box.y >= 0 && n->box.x + n->box.w <= W && n->box.y + n->box.h <= H, "node %d is off the screen", i);
            CHECK(!n->parent || (find(shown, nshown, n->parent)->kind & 15) == CAPK_LIST, "node %d is in what is no list", i);
        }
    }
    for (int y = 0; y < H; y++) for (int x = W; x < cv.stride; x++) if (px[y * cv.stride + x]) { CHECK(0, "drawn beside the screen"); return; }
}

int main(void)
{
    capk_text(&cv, 0, 0, 1, 1, "before anything asks");
    capk_access_is(CAPK_ON, "nothing");
    capk__access_begin();
    void (*const tests[])(void) = { test_names, test_hidden, test_ids, test_field, test_order, test_much };
    for (size_t i = 0; i < sizeof tests / sizeof *tests; i++) { stopped = 0; tests[i](); }
    printf("access: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
