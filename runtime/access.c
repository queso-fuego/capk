/* capk access: what a screen reader (TalkBack), a switch or a voice command finds on the screen. The
 * apps are drawn on a canvas, of which Android knows nothing. So once one of these asks, capk notes what
 * each frame draws: buttons with their labels, texts, and what the app itself names with capk_access.
 * From that come the nodes, in the order they are read, each with an id that it keeps from frame to frame.
 * Two classes of the app's own (tools/mkdex.c) tell Android of them; their methods are the functions at the
 * end, and the calls into Java are in runtime/jni.c. Main thread only. */
#include "capk.h"
#include <jni.h>
#include <stdlib.h>
#include <string.h>

enum { MOST = 400, TEXTS = 48 << 10, LABEL = 4000 };

typedef capk__node node;
static node noted[MOST], shown[MOST];            /* what this frame draws; the nodes of the last one */
static int nnoted, nshown, noting, last_id;
static char texts[2][TEXTS];                     /* their labels */
static size_t used;
static int which;                                /* the half that this frame's labels are in */
static const uint32_t *screen;                   /* this frame's canvas */
static int screen_w, screen_h;

/* c's own 0, 0 on the screen: c may be a part of the frame's canvas, but a picture drawn elsewhere
   is not on the screen: 0. That may be on another thread, so these are read with care, and before anything
   else is */
static int origin(const capk_canvas *c, int *x, int *y)
{
    if (!c || !GET(&noting)) return 0;
    const uint32_t *from = GET(&screen);
    int w = GET(&screen_w), h = GET(&screen_h);
    if (c->px < from || c->px >= from + (size_t)w * (size_t)h) return 0;
    ptrdiff_t at = c->px - from;
    *x = (int)(at % w);
    *y = (int)(at / w);
    return 1;
}

static const char *keep(const char *s, size_t n)
{
    if (n > LABEL) for (n = LABEL; n && ((unsigned char)s[n] & 0xc0) == 0x80; n--) {}
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\n')) n--;
    if (used + n + 1 > TEXTS) return NULL;
    char *d = texts[which] + used;
    memcpy(d, s, n);
    d[n] = 0;
    used += n + 1;
    return d;
}

static void note(capk_canvas *c, capk_box b, int kind, const char *label, size_t n, capk_edit *e)
{
    int x, y;
    if (!origin(c, &x, &y) || nnoted == MOST) return;
    capk_box part = { x, y, c->w, c->h };
    b.x += x;
    b.y += y;
    b = capk_cross(b, part);
    if (!b.w || !b.h) return;                       /* out of sight */
    while (n && (*label == ' ' || *label == '\n')) { label++; n--; }
    if (!n && kind == CAPK_TEXT) return;
    if (!(label = keep(label ? label : "", n))) return;
    noted[nnoted++] = (node){ .kind = kind, .box = b, .label = label, .edit = e };
}

static void on_node(capk_canvas *c, capk_box b, int kind, const char *label)
{
    if (!label) kind |= CAPK__MORE;
    if (kind == CAPK_TEXT || kind == (CAPK_TEXT | CAPK__MORE)) kind |= CAPK__GROUP;
    note(c, b, kind, label, label ? strlen(label) : 0, NULL);
}
static void on_slider(capk_canvas *c, capk_box b, const char *label, float at, const char *value)
{
    int n = nnoted;
    note(c, b, CAPK_SLIDER, label, strlen(label), NULL);
    if (nnoted == n) return;
    noted[n].at = (int)((at < 0 ? 0 : at > 1 ? 1 : at) * 1000 + 0.5f);
    noted[n].most = 1000;
    if (value) noted[n].value = keep(value, strlen(value));
}
static void on_is(int what, const char *say)
{
    node *n = nnoted ? &noted[nnoted - 1] : NULL;
    if (!n) return;
    n->kind |= what;
    if (say && (say = keep(say, strlen(say)))) { n->label = say; n->kind &= ~CAPK__MORE; }
}
static void on_text(capk_canvas *c, capk_box b, const char *s, size_t n) { note(c, b, CAPK_TEXT, s, n, NULL); }
static void on_field(capk_canvas *c, capk_box b, capk_edit *e)
{
    note(c, b, CAPK_FIELD, e->text, strlen(e->text), e);
}
static void on_list(capk_canvas *c, capk_box b, float at, float most)
{
    int n = nnoted;
    note(c, b, CAPK_LIST, "", 0, NULL);
    if (nnoted > n) { noted[n].at = (int)at; noted[n].most = (int)most; }
}

/* a rectangle hides what it is drawn over, such as a menu the page behind it */
static void on_rect(capk_canvas *c, int x, int y, int w, int h)
{
    int ox, oy, n = 0;
    if (w < 24 || h < 24 || !origin(c, &ox, &oy) || !nnoted) return;
    x += ox;
    y += oy;
    for (int i = 0, lost = 0; i < nnoted; i++) {
        capk_box b = noted[i].box;
        int next = noted[i].kind & CAPK_AFTER;
        if (b.x >= x && b.y >= y && b.x + b.w <= x + w && b.y + b.h <= y + h) { lost |= !next; continue; }
        if (next && lost) noted[i].kind &= ~CAPK_AFTER;      /* what it followed is gone: the others follow it */
        lost = 0;
        noted[n++] = noted[i];
    }
    nnoted = n;
}

/* ------------------------------------------------------------------ from what was drawn to nodes */

static int holds(capk_box b, const node *n)
{
    return capk_inside(b, (float)n->box.x + (float)n->box.w / 2, (float)n->box.y + (float)n->box.h / 2);
}

static int by_top(const void *a, const void *b)
{
    const node *p = a, *q = b;
    if (p->box.y != q->box.y) return p->box.y < q->box.y ? -1 : 1;
    return p->box.x < q->box.x ? -1 : p->box.x > q->box.x;
}
static int by_left(const void *a, const void *b)
{
    const node *p = a, *q = b;
    return p->box.x < q->box.x ? -1 : p->box.x > q->box.x ? 1 : by_top(a, b);
}
static int beside(const node *a, const node *b)
{
    int p = a->box.y + a->box.h / 2, q = b->box.y + b->box.h / 2;
    return p >= b->box.y && p < b->box.y + b->box.h && q >= a->box.y && q < a->box.y + a->box.h;
}
/* as they are read: row by row, and each from the left; but one with CAPK_AFTER after that before it */
static void in_order(node *n, int all)
{
    static node next[MOST], out[MOST];
    int count = 0, follow = 0, k = 0;
    for (int i = 0; i < all; i++) {
        int chained = n[i].kind & CAPK_AFTER && count;
        n[i].chain = chained ? n[count - 1].chain : i + 1;
        if (chained) next[follow++] = n[i];
        else n[count++] = n[i];
    }
    qsort(n, (size_t)count, sizeof *n, by_top);
    for (int i = 0; i < count; ) {
        int e = i + 1;
        while (e < count && beside(&n[i], &n[e])) e++;
        qsort(n + i, (size_t)(e - i), sizeof *n, by_left);
        i = e;
    }
    if (!follow) return;
    for (int i = 0; i < count; i++) {
        out[k++] = n[i];
        for (int j = 0; j < follow; j++) if (next[j].chain == n[i].chain) out[k++] = next[j];
    }
    memcpy(n, out, (size_t)k * sizeof *n);
}

/* a text in a button, or in what else the app gave a box, is not a node of its own; it follows the
   label (CAPK__MORE), but not if that begins with it: a row's title is drawn again, or cut short */
static void take_texts(void)
{
    static char all[LABEL + 1];
    int n = 0;
    in_order(noted, nnoted);
    for (int i = 0; i < nnoted; i++) {
        node *b = &noted[i];
        int kind = b->kind & 15;
        if ((kind == CAPK_TEXT && !(b->kind & CAPK__GROUP)) || kind == CAPK_LIST) continue;
        size_t len = strlen(b->label);
        memcpy(all, b->label, len + 1);
        for (int k = 0; k < nnoted; k++) {
            node *t = &noted[k];
            if ((t->kind & (15 | CAPK__GROUP)) != CAPK_TEXT || !t->label || !holds(b->box, t)) continue;
            size_t more = strlen(t->label);
            if (b->kind & CAPK__MORE && len + more + 2 <= LABEL && strncmp(all, t->label, more)) {
                if (len) { memcpy(all + len, ", ", 2); len += 2; }
                memcpy(all + len, t->label, more + 1);
                len += more;
            }
            t->label = NULL;
        }
        if (len > strlen(b->label) && !(b->label = keep(all, len))) b->label = "";
    }
    for (int i = 0; i < nnoted; i++)
        if (noted[i].label && (*noted[i].label || (noted[i].kind & 15) != CAPK_TEXT)) noted[n++] = noted[i];
    nnoted = n;
}

/* what is in a list goes right after it, as its children */
static void take_lists(void)
{
    static node out[MOST];
    int n = 0;
    for (int i = 0; i < nnoted; i++) {
        node *t = &noted[i];
        for (int k = 0; k < nnoted && !t->parent; k++)
            if (k != i && (noted[k].kind & 15) == CAPK_LIST && (t->kind & 15) != CAPK_LIST && holds(noted[k].box, t)) t->parent = k + 1;
    }
    for (int i = 0; i < nnoted; i++) {
        if (noted[i].parent) continue;
        int at = n;
        out[n++] = noted[i];
        for (int k = 0; k < nnoted; k++)
            if (noted[k].parent == i + 1) { out[n] = noted[k]; out[n++].parent = at + 1; }
    }
    memcpy(noted, out, (size_t)n * sizeof *out);
    nnoted = n;
}

static int far(capk_box a, capk_box b) { return abs(a.x - b.x) + abs(a.y - b.y); }
static int same_box(capk_box a, capk_box b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }

/* A node keeps the id of the one it was in the last frame: that at the same place with the same label, or
   (a list moved) the nearest with its label, or (the label changed) that at its place. */
static void give_ids(void)
{
    static char taken[MOST];
    memset(taken, 0, sizeof taken);
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < nnoted; i++) {
            node *n = &noted[i];
            int best = -1;
            for (int k = 0; k < nshown && !n->id; k++) {
                const node *o = &shown[k];
                if (taken[k] || (o->kind & 15) != (n->kind & 15)) continue;
                if (pass != 1 && !same_box(o->box, n->box)) continue;
                if (pass != 2 && strcmp(o->label, n->label)) continue;
                if (best < 0 || far(o->box, n->box) < far(shown[best].box, n->box)) best = k;
            }
            if (best >= 0) { n->id = shown[best].id; taken[best] = 1; }
        }
    for (int i = 0; i < nnoted; i++) if (!noted[i].id) noted[i].id = ++last_id;
    for (int i = 0; i < nnoted; i++) if (noted[i].parent) noted[i].parent = noted[noted[i].parent - 1].id;
}

static const node *find(const node *list, int n, int id)
{
    for (int i = 0; i < n; i++) if (list[i].id == id) return &list[i];
    return NULL;
}

/* how the nodes differ from the last frame's */
static int compare(void)
{
    int changed = nnoted != nshown;
    for (int i = 0; i < nnoted; i++) {
        node *n = &noted[i];
        const node *o = find(shown, nshown, n->id);
        if (n->edit) { n->at = n->edit->cur; n->most = n->edit->sel; }
        if (!o) { changed = 1; continue; }
        n->was = o->was;
        if (n->edit) {
            if (strcmp(o->label, n->label)) { capk__access_typed(n, o->label); changed = 1; }
            else if (o->at != n->at || o->most != n->most) capk__access_typed(n, NULL);
            if (!same_box(o->box, n->box)) changed = 1;
            continue;
        }
        if (o->kind != n->kind || strcmp(o->label, n->label) || strcmp(o->value ? o->value : "", n->value ? n->value : "")) { n->was |= CAPK__SAYS; changed = 1; }
        if (o->at != n->at || o->most != n->most) n->was |= CAPK__MOVED;
        if (!same_box(o->box, n->box) || i >= nshown || shown[i].id != n->id) changed = 1;
    }
    return changed;
}

/* ------------------------------------------------------------------ a frame */

static void begin_frame(const capk_canvas *c)
{
    PUT(&screen, c->px);
    PUT(&screen_w, c->stride);
    PUT(&screen_h, c->h);
    PUT(&noting, 1);
    nnoted = 0;
    used = 0;
}

/* a frame around the node that the screen reader is at. Android draws it over views only. */
static void ring(const capk_app *a, capk_canvas *c)
{
    uint32_t color;
    int id, thick;
    capk__access_ring(&id, &color, &thick);
    const node *n = find(shown, nshown, id);
    if (!n) return;
    capk_box b = capk_cross(capk_inset(n->box, -thick), (capk_box){ 0, 0, c->w, c->h });
    int line = capk_dp(a, 1);
    for (int i = 0; i < 2; i++) {                   /* its dark edge, and then the color */
        int t = thick + (i ? 0 : line);
        uint32_t k = i ? color : RGB(0, 0, 0);
        capk_rect(c, b.x, b.y, b.w, t, k);
        capk_rect(c, b.x, b.y + b.h - t, b.w, t, k);
        capk_rect(c, b.x, b.y, t, b.h, k);
        capk_rect(c, b.x + b.w - t, b.y, t, b.h, k);
    }
}

static void end_frame(capk_app *a, capk_canvas *c)
{
    PUT(&noting, 0);
    take_texts();
    take_lists();
    give_ids();
    int changed = compare();
    memcpy(shown, noted, (size_t)nnoted * sizeof *noted);
    nshown = nnoted;
    which = !which;
    ring(a, c);
    capk__access_changed(a, changed);
}

static const capk__access_hooks hooks = { begin_frame, end_frame, on_rect, on_text, on_node, on_field, on_list, on_slider, on_is };
void capk__access_begin(void) { capk__access = &hooks; }

capk__node *capk__access_nodes(int *n) { *n = nshown; return shown; }

/* the smallest one at x, y that is not a list: its id, or 0 */
int capk__access_at(float x, float y)
{
    const node *best = NULL;
    for (int i = 0; i < nshown; i++) {
        const node *n = &shown[i];
        if ((n->kind & 15) == CAPK_LIST || !capk_inside(n->box, x, y)) continue;
        if (!best || (int64_t)n->box.w * n->box.h < (int64_t)best->box.w * best->box.h) best = n;
    }
    return best ? best->id : 0;
}

/* ------------------------------------------------------------------ what Android calls */

#define METHOD(type, name) __attribute__((visibility("default"))) type Java_capk_##name

METHOD(jobject, Access_getAccessibilityNodeProvider)(JNIEnv *env, jobject self, jobject view)
{
    (void)self;
    return capk__access_provider(env, view);
}
/* what a view tells of itself: nothing. access.c and jni.c tell of the app's own nodes. */
METHOD(void, Access_sendAccessibilityEventUnchecked)(JNIEnv *env, jobject self, jobject view, jobject event)
{
    (void)env; (void)self; (void)view; (void)event;
}
METHOD(jobject, Nodes_createAccessibilityNodeInfo)(JNIEnv *env, jobject self, jint id)
{
    (void)self;
    return capk__access_info(env, id);
}
METHOD(jobject, Nodes_findFocus)(JNIEnv *env, jobject self, jint focus)
{
    (void)self;
    return capk__access_focus(env, focus);
}
METHOD(jboolean, Nodes_performAction)(JNIEnv *env, jobject self, jint id, jint action, jobject args)
{
    (void)self;
    return (jboolean)capk__access_do(env, id, action, args);
}
