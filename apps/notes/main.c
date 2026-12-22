/* notes: notes and todo lists. A note has a title and a text, kept as one: the first line is
 * the title, which may be empty, and the text always follows it. In the text, a line that
 * starts with "[ ] " or "[x] " is a todo, shown with a box that a tap ticks, so one note can
 * hold both. The list shows the notes, the last edited first, and how much of each is done.
 *
 * The text is drawn in the phone's own font (capk_font_system), wrapped and laid out here so
 * that todos have their boxes; the cursor, the selection and the keyboards are capk_edit's.
 * All the notes are in one file, notes.txt, saved a second after a change and whenever a note
 * or the app is left.
 *
 * The home screen widget shows the note edited last, and a tap on a todo's box there ticks it
 * without the app being opened (capk_widget).
 *
 * FIND, over the list, shows only the notes that hold what is typed there, with the place where
 * they do. A note opened from there is at that place, and all such places are marked in it.
 *
 * SHARE sends a note to another app, and text that another app shares becomes a new note. */
#include "capk.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_TEXT (64 << 10)             /* bytes in one note */
#define MARK 4                          /* the length of "[ ] " */
#define NEW_NOTE "\n"                   /* no title, and an empty line */
#define NEW_LIST "\n[ ] "

typedef struct {
    char *text;                         /* UTF-8, 0-terminated; always has a newline, the title's */
    int len;
    int64_t edited;                     /* seconds since 1970 */
} note;
static note *notes;
static int nnotes;
static note gone;                       /* the last note deleted, for UNDO; text NULL: none */

static struct {                         /* survives a restart: see capk_keep */
    int open;                           /* the note being edited, or -1: the list */
    int cur;                            /* the cursor, a byte offset; never inside a mark */
    float list_y, edit_y;               /* pixels scrolled off the top */
    int64_t edited;                     /* the open note's: its number changes when another app adds one */
    int finding;                        /* the list shows what has query in it */
    char query[64];
} kept = { .open = -1 };

static capk_app *app;
static capk_font *font;                 /* NULL: no TrueType font, the 5x7 one instead */
static int dirty;
static int widgets = 1;                 /* on the home screen; 0: the list has a button to add one */
static capk_timer save_timer;
static capk_edit edit;                  /* the cursor and the selection in the open note */

/* ------------------------------------------------------------------ the notes */

/* the kind of line s starts: 0 plain, 1 a todo, 2 one that is done */
static int mark(const char *s)
{
    return !strncmp(s, "[ ] ", MARK) ? 1 : !strncmp(s, "[x] ", MARK) ? 2 : 0;
}

/* the mark of n's line that starts at at; the title has none */
static int mark_at(const note *n, int at) { return at ? mark(n->text + at) : 0; }

static int line_start(const note *n, int at)
{
    while (at > 0 && n->text[at - 1] != '\n') at--;
    return at;
}
static int line_end(const note *n, int at) { return at + (int)strcspn(n->text + at, "\n"); }
static int in_title(const note *n, int at) { return at <= line_end(n, 0); }

static void progress(const note *n, int *done, int *total)
{
    *done = *total = 0;
    for (int i = 0; ; i++) {
        int m = mark_at(n, i);
        *total += m != 0;
        *done += m == 2;
        i = line_end(n, i);
        if (i >= n->len) return;
    }
}

static int blank(const note *n)         /* nothing written in it but empty lines and boxes */
{
    for (const char *s = n->text; *s; s++) {
        if (mark(s)) s += MARK - 1;
        else if (*s != ' ' && *s != '\n') return 0;
    }
    return 1;
}

static int add_note(int at, note n)     /* 0, or -1 without memory (n is then the caller's) */
{
    note *more = realloc(notes, (size_t)(nnotes + 1) * sizeof *more);
    if (!more) return -1;
    notes = more;
    memmove(notes + at + 1, notes + at, (size_t)(nnotes - at) * sizeof *notes);
    notes[at] = n;
    nnotes++;
    return 0;
}
static note take_note(int at)
{
    note n = notes[at];
    memmove(notes + at, notes + at + 1, (size_t)(--nnotes - at) * sizeof *notes);
    return n;
}

/* What the list shows: the notes that have the query in them, or all of them, each by its number
   and the first place found, at < 0: none. To be done again when the notes or the query change. */
static struct { int note, at, len; } *hits;
static int nhits;
static char wanted[sizeof kept.query];  /* the query, without the spaces around it; "": all */

static int find_in(const note *n, int from, int *len)   /* as capk_find, but not in a todo's mark */
{
    for (int at = from; (at = capk_find(n->text, at, wanted, len)) >= 0; at++) {
        int start = line_start(n, at);
        if (!mark_at(n, start) || at >= start + MARK) return at;
    }
    return -1;
}

static void relist(void)
{
    const char *q = kept.finding ? kept.query + strspn(kept.query, " ") : "";
    snprintf(wanted, sizeof wanted, "%s", q);
    for (size_t k = strlen(wanted); k && wanted[k - 1] == ' '; ) wanted[--k] = 0;
    nhits = 0;
    void *more = realloc(hits, (size_t)(nnotes + 1) * sizeof *hits);
    if (!more) return;
    hits = more;
    for (int i = 0; i < nnotes; i++) {
        int len = 0, at = *wanted ? find_in(&notes[i], 0, &len) : -1;
        if (*wanted && at < 0) continue;
        hits[nhits].note = i;
        hits[nhits].at = at;
        hits[nhits++].len = len;
    }
}

static void sort_notes(void)            /* the last edited first */
{
    for (int i = 1; i < nnotes; i++) {
        note n = notes[i];
        int k = i;
        for (; k > 0 && notes[k - 1].edited < n.edited; k--) notes[k] = notes[k - 1];
        notes[k] = n;
    }
}

/* notes.txt: for each note a line "titled EDITED LENGTH", then its text and a newline */
static void save(capk_app *a)
{
    if (!dirty) return;
    size_t size = 0, k = 0;
    for (int i = 0; i < nnotes; i++) size += (size_t)notes[i].len + 64;
    char *d = malloc(size + 1);
    if (!d) { LOGE("notes: no memory to save"); return; }
    for (int i = 0; i < nnotes; i++) {
        k += (size_t)snprintf(d + k, 64, "titled %lld %d\n", (long long)notes[i].edited, notes[i].len);
        memcpy(d + k, notes[i].text, (size_t)notes[i].len);
        k += (size_t)notes[i].len;
        d[k++] = '\n';
    }
    if (capk_save(a, "notes.txt", d, k)) capk_toast(a, "The notes could not be saved");
    else { dirty = 0; LOGI("notes: saved %d", nnotes); capk_widget_update(a); }
    free(d);
}

/* a note from before titles, "note EDITED LENGTH": its first line becomes the title if it looks
   like one, a short line with more after it, else the title is left empty */
static int untitled(const char *text)
{
    size_t first = strcspn(text, "\n");
    return mark(text) || !text[first] || first > 60;
}

static void load(capk_app *a)
{
    size_t size;
    char *d = capk_load(a, "notes.txt", &size);
    if (!d) return;
    char *s = d, *end = d + size;
    while (s < end) {
        long long edited;
        int len;
        char *text = strchr(s, '\n');
        int old = !strncmp(s, "note ", 5);
        if (!text || sscanf(s, old ? "note %lld %d" : "titled %lld %d", &edited, &len) != 2) break;
        text++;
        if (len < 0 || len > MAX_TEXT || len >= end - text) break;
        note n = { malloc((size_t)len + 3), len, edited };
        if (!n.text) break;
        memcpy(n.text + 1, text, (size_t)len);
        n.text[0] = '\n';                       /* an empty title, or taken off again */
        n.text[len + 1] = 0;
        if (!old || !untitled(n.text + 1)) memmove(n.text, n.text + 1, (size_t)len + 1);
        if (!strchr(n.text, '\n')) strcat(n.text, "\n");
        n.len = (int)strlen(n.text);
        if (add_note(nnotes, n)) free(n.text);
        s = text + len + 1;
    }
    if (s < end) {                      /* not as this app writes it: keep it aside */
        LOGE("notes: notes.txt is damaged at byte %d; a copy is in notes.bad", (int)(s - d));
        capk_save(a, "notes.bad", d, size);
    }
    free(d);
    LOGI("notes: loaded %d", nnotes);
}

static void on_save(void *data) { (void)data; save(app); }

static void changed(capk_app *a)        /* saved a second after the first change */
{
    if (kept.open >= 0) notes[kept.open].edited = time(NULL);
    if (!dirty) capk_timer_start(&save_timer, 1000, on_save, NULL);
    dirty = 1;
    capk_redraw(a);
}

/* ------------------------------------------------------------------ layout */

static int scale(capk_app *a) { return capk_dp(a, 2.0f); }
static int margin(capk_app *a) { return capk_dp(a, 16); }
static int bar_h(capk_app *a) { return capk_dp(a, 56); }
static int row_h(capk_app *a) { return capk_dp(a, 68); }
static int text_px(capk_app *a) { return capk_dp(a, 18); }
static int title_px(capk_app *a) { return capk_dp(a, 24); }
static int small_px(capk_app *a) { return capk_dp(a, 14); }
static int box_side(capk_app *a) { return capk_dp(a, 18); }
static int indent(capk_app *a) { return capk_dp(a, 34); }       /* of a todo's text */

static capk_box top_bar(capk_app *a)
{
    capk_box b = { 0, 0, a->width, a->safe_top + bar_h(a) };
    return b;
}
static capk_box bottom_bar(capk_app *a)         /* the buttons; none on a low screen, typing */
{
    int low = capk_bottom(a), top = low - bar_h(a);
    if (a->keyboard_up && top - top_bar(a).h < capk_dp(a, 72)) top = low;
    capk_box b = { 0, top, a->width, a->height - top };
    return b;
}
static capk_box undo_bar(capk_app *a)           /* over the buttons, after a delete */
{
    int h = gone.text && kept.open < 0 ? capk_dp(a, 48) : 0;
    capk_box b = { 0, bottom_bar(a).y - h, a->width, h };
    return b;
}
static capk_box view(capk_app *a)
{
    int top = top_bar(a).h;
    capk_box b = { 0, top, a->width, undo_bar(a).y - top };
    return b;
}
static capk_box button(capk_app *a, int i, int n)
{
    capk_box s = capk_safe(a), b = bottom_bar(a);
    int m = capk_dp(a, 8), h = capk_bottom(a) - b.y;
    capk_box row = { s.x + m, b.y + m, s.w - 2 * m, h > 2 * m ? h - 2 * m : 0 };
    return capk_cell(row, i, n, m);
}
enum { KEYS = 5 };                              /* the editor's buttons */
static int list_buttons(void) { return widgets ? 2 : 3; }
static capk_box theme_box(capk_app *a)
{
    return capk_theme_box(a, scale(a), bar_h(a), capk_dp(a, 8), capk_dp(a, 8));
}
static capk_box list_box(capk_app *a)           /* LIST, at the left of the editor's bar */
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 8);
    capk_box b = { s.x + m, s.y + m, capk_dp(a, 72), bar_h(a) - 2 * m };
    return b;
}
static capk_box find_box(capk_app *a)           /* FIND, beside the list's theme button */
{
    capk_box t = theme_box(a);
    int w = capk_dp(a, 64);
    t.x -= w + capk_dp(a, 8);
    t.w = w;
    return t;
}
static capk_box close_box(capk_app *a)          /* CLOSE, at the right while finding */
{
    capk_box b = list_box(a), s = capk_safe(a);
    b.x = s.x + s.w - b.w - capk_dp(a, 8);
    return b;
}
static capk_box query_box(capk_app *a)
{
    int x = capk_safe(a).x + margin(a);
    capk_box b = { x, a->safe_top, close_box(a).x - margin(a) - x, bar_h(a) };
    return b;
}
static capk_box undo_box(capk_app *a)
{
    capk_box s = capk_safe(a), u = undo_bar(a);
    int m = capk_dp(a, 6), w = capk_dp(a, 80);
    capk_box b = { s.x + s.w - w - capk_dp(a, 8), u.y + m, w, u.h > 2 * m ? u.h - 2 * m : 0 };
    return b;
}
static capk_box page(capk_app *a)               /* where the editor's text goes, unscrolled */
{
    capk_box v = view(a), s = capk_safe(a);
    int m = margin(a);
    capk_box b = { s.x + m, v.y + m / 2, s.w - 2 * m, v.h };
    return b;
}

/* ------------------------------------------------------------------ text */

/* the first n bytes of s, 0-terminated, for the font functions */
static const char *piece(const char *s, int n)
{
    static char *buf;
    static int cap;
    if (n + 1 > cap) {
        char *more = realloc(buf, (size_t)(cap = n + 256));
        if (!more) { cap = 0; free(buf); buf = NULL; return ""; }
        buf = more;
    }
    memcpy(buf, s, (size_t)n);
    buf[n] = 0;
    return buf;
}

static int text_w(int px, const char *s, int n) { return capk_font_width(font, px, piece(s, n)); }
static void text_at(capk_canvas *c, int px, int x, int y, uint32_t color, const char *s, int n)
{
    capk_font_text(c, font, x, y, px, color, piece(s, n));
}
static void text_cut(capk_canvas *c, int px, int x, int y, int w, uint32_t color, const char *s)
{
    capk_font_cut(c, font, x, y, w, px, color, s);
}
static int line_h(int px) { return capk_font_line(font, px); }

static int next_char(const char *s, int at) { return (int)capk_char_next(s, (size_t)at); }
static int prev_char(const char *s, int at) { return (int)capk_char_start(s, (size_t)at - 1); }

/* The open note's lines as they show, wrapped at spaces: capk_edit's rows, and here of each the
   mark of the line it is in, and whether it is the first of that */
static struct { int mark, first; } *of_row;
static int rows_h;                      /* the height of it all */

static void add_row(capk_row r, int m, int first)
{
    static int cap;
    if (edit.nrows == cap) {
        void *more = realloc(of_row, (size_t)(cap + 64) * sizeof *of_row);
        if (!more) return;
        of_row = more;
        cap += 64;
    }
    of_row[edit.nrows].mark = m;
    of_row[edit.nrows].first = first;
    capk_edit_row(&edit, r);
}

static void lay_out(capk_app *a)
{
    capk_box g = page(a);
    int w = g.w, pad = capk_dp(a, 7), y = 0;
    edit.nrows = 0;
    if (kept.open < 0) return;
    const note *n = &notes[kept.open];
    for (int at = 0; ; at++) {
        int m = mark_at(n, at), end = line_end(n, at), x = m ? indent(a) : 0;
        int px = at ? text_px(a) : title_px(a), lh = line_h(px);
        int from = at + (m ? MARK : 0), first = 1;
        if (m) y += pad;                /* todos further apart, to tap them */
        do {
            int to = capk_font_break(font, px, w - x, n->text, from, end);
            add_row((capk_row){ from, to, x, y, px }, m, first);
            y += lh;
            first = 0;
            from = to;
        } while (from < end);
        if (m) y += pad;
        if (!at) y += 2 * pad;          /* a line across, under the title */
        at = end;
        if (at >= n->len) break;
    }
    rows_h = y;
    edit.x = g.x;
    edit.y = g.y - (int)lroundf(kept.edit_y);
}

/* ------------------------------------------------------------------ editing */

static void move_to(capk_app *a, int at) { capk_edit_select(a, &edit, at, at); }

/* the open note's bytes from..to replaced by k bytes of s; the cursor stays on its character */
static int splice(capk_app *a, int from, int to, const char *s, int k)
{
    note *n = &notes[kept.open];
    int len = n->len - (to - from) + k;
    if (len > MAX_TEXT) { capk_toast(a, "This note is full"); return -1; }
    if (len >= n->len) {
        char *more = realloc(n->text, (size_t)len + 2);
        if (!more) return -1;
        n->text = edit.text = more;
    }
    memmove(n->text + from + k, n->text + to, (size_t)(n->len - to) + 1);
    memcpy(n->text + from, s, (size_t)k);
    n->len = len;
    if (!strchr(n->text, '\n')) n->text[n->len++] = '\n';      /* the title's was deleted */
    n->text[n->len] = 0;
    int cur = edit.cur >= to ? edit.cur + k - (to - from) : edit.cur > from ? from : edit.cur;
    move_to(a, cur);
    changed(a);
    return 0;
}

/* from the title on to the text; in a list, the next todo; on an empty one, the list ends */
static void enter(capk_app *a)
{
    const note *n = &notes[kept.open];
    if (in_title(n, edit.cur)) { move_to(a, line_end(n, 0) + 1); return; }
    int start = line_start(n, edit.cur), m = mark_at(n, start);
    if (m && line_end(n, start) == start + MARK) splice(a, start, start + MARK, "", 0);
    else splice(a, edit.cur, edit.cur, "\n[ ] ", m ? 1 + MARK : 1);
}

static void type(capk_app *a, const char *s)
{
    while (*s) {
        int k = (int)strcspn(s, "\r\n");
        if (k && splice(a, edit.cur, edit.cur, s, k)) return;
        s += k;
        if (*s == '\n') enter(a);
        if (*s) s++;
    }
}

/* at the start of a todo, its box goes first; at the start of the text, back to the title */
static void backspace(capk_app *a)
{
    const note *n = &notes[kept.open];
    int start = line_start(n, edit.cur);
    if (mark_at(n, start) && edit.cur == start + MARK) splice(a, start, edit.cur, "", 0);
    else if (edit.cur == line_end(n, 0) + 1) move_to(a, edit.cur - 1);
    else if (edit.cur) splice(a, prev_char(n->text, edit.cur), edit.cur, "", 0);
}

static void delete_next(capk_app *a)
{
    const note *n = &notes[kept.open];
    if (edit.cur >= n->len || edit.cur == line_end(n, 0)) return;       /* the title stays apart */
    int to = next_char(n->text, edit.cur);
    if (n->text[edit.cur] == '\n' && mark(n->text + to)) to += MARK;     /* join: without its box */
    splice(a, edit.cur, to, "", 0);
}

/* the cursor's line, with a box or without; from the title, the first line of the text */
static void toggle_todo(capk_app *a)
{
    const note *n = &notes[kept.open];
    if (in_title(n, edit.cur)) {
        enter(a);
        if (mark_at(n, line_start(n, edit.cur))) return;        /* it has one */
    }
    int start = line_start(n, edit.cur);
    if (mark_at(n, start)) splice(a, start, start + MARK, "", 0);
    else splice(a, start, start, "[ ] ", MARK);
}

static void flip(note *n, int at)       /* n's todo whose line starts at at */
{
    char *box = n->text + at + 1;
    *box = *box == ' ' ? 'x' : ' ';
    int done, total;
    progress(n, &done, &total);
    LOGI("notes: %d of %d done", done, total);
}

static void tick(capk_app *a, int at)   /* the open note's todo whose text starts at at */
{
    flip(&notes[kept.open], at - MARK);
    changed(a);
}

static void paste(capk_app *a, const char *text)
{
    char *s = malloc(strlen(text) + 1);
    if (!s) return;
    const note *n = &notes[kept.open];
    int title = in_title(n, edit.cur), k = 0;
    for (int i = 0; text[i]; i++) if (text[i] != '\r') s[k++] = text[i];
    s[k] = 0;
    if (title && mark(s) && !line_end(n, 0)) splice(a, 0, 0, "\n", 1);        /* todos are no title */
    /* into the title, the first line is it and the rest goes before the text; a list keeps its
       own boxes; other lines, into a list, each get one */
    if (title || strstr(s, "[ ] ") || strstr(s, "[x] ")) splice(a, edit.cur, edit.cur, s, k);
    else type(a, s);
    free(s);
}

/* for capk_edit: text typed or pasted over the bytes from..to */
static void replace(capk_app *a, int from, int to, const char *s, int pasted)
{
    if (kept.open < 0) return;
    if (to > from) splice(a, from, to, "", 0);
    move_to(a, from);
    if (pasted) paste(a, s);
    else type(a, s);
}
static int mark_len(int at) { return kept.open >= 0 && mark_at(&notes[kept.open], at) ? MARK : 0; }
static capk_edit edit = { .px = 1, .box = view, .layout = lay_out, .replace = replace, .mark = mark_len };

static void edit_note(int i)                    /* -1: none */
{
    static char none[1];
    kept.open = i;
    edit.text = i < 0 ? none : notes[i].text;
    edit.cur = edit.sel = edit.menu = 0;
}

/* ------------------------------------------------------------------ open and close */

static void forget_gone(void) { free(gone.text); gone.text = NULL; }

static void open_note(capk_app *a, int i)
{
    forget_gone();
    edit_note(i);
    edit.cur = edit.sel = notes[i].len;
    kept.edit_y = 0;
    LOGI("notes: opened %d, %d bytes", i, notes[i].len);
    capk_redraw(a);
}

static void open_hit(capk_app *a, int i)        /* what the list shows at i, at the place found */
{
    int at = hits[i].at;
    if (a->keyboard_up) capk_keyboard(a, 0, NULL);
    open_note(a, hits[i].note);
    if (at < 0) return;
    lay_out(a);
    kept.edit_y = (float)(capk_edit_place(&edit, at).y - edit.y - view(a).h / 3);
    move_to(a, at);
}

static void on_query(capk_app *a) { (void)a; kept.list_y = 0; relist(); LOGI("notes: found %d of %d", nhits, nnotes); }
static void on_enter(capk_app *a) { capk_keyboard(a, 0, NULL); }
static capk_edit query = { .text = kept.query, .size = sizeof kept.query, .box = query_box,
                           .changed = on_query, .enter = on_enter };

static void find(capk_app *a, int on)
{
    kept.finding = on;
    kept.query[0] = 0;
    kept.list_y = 0;
    query.cur = query.sel = query.menu = 0;
    relist();
    if (on || a->keyboard_up) capk_keyboard(a, on, on ? &query : NULL);
    capk_redraw(a);
}

static void new_note(capk_app *a, const char *text)
{
    note n = { strdup(text), (int)strlen(text), time(NULL) };
    if (!n.text || add_note(0, n)) { free(n.text); return; }
    kept.finding = 0;                           /* it would not be in what was found */
    open_note(a, 0);
    move_to(a, 0);                              /* in the title */
    capk_keyboard(a, 1, &edit);
}

static void close_note(capk_app *a)     /* back to the list; a note with nothing in it goes */
{
    if (a->keyboard_up) capk_keyboard(a, 0, NULL);
    if (blank(&notes[kept.open])) { free(take_note(kept.open).text); dirty = 1; }
    edit_note(-1);
    sort_notes();
    relist();
    save(a);
    capk_redraw(a);
}

static void delete_note(capk_app *a)
{
    if (blank(&notes[kept.open])) { close_note(a); return; }
    if (a->keyboard_up) capk_keyboard(a, 0, NULL);
    forget_gone();
    gone = take_note(kept.open);
    edit_note(-1);
    relist();
    dirty = 1;
    LOGI("notes: deleted one");
    save(a);
    capk_redraw(a);
}

static void undo(capk_app *a)
{
    if (!gone.text || add_note(0, gone)) return;
    gone.text = NULL;                           /* the list has it now */
    sort_notes();
    relist();
    dirty = 1;
    save(a);
    capk_redraw(a);
}

static void on_life(int resumed)
{
    if (resumed) widgets = capk_widget_count(app);
    else save(app);
}

static void drop_blank(void)            /* notes with nothing in them, but for the open one */
{
    for (int i = nnotes - 1; i >= 0; i--) {
        if (i == kept.open || !blank(&notes[i])) continue;
        free(take_note(i).text);
        kept.open -= i < kept.open;
    }
}

/* text that another app shared, as a new note, open: 0 if there is none */
static int take_shared(capk_app *a)
{
    char title[256];
    char *text = capk_opened_text(a, title, sizeof title);
    if (!text) return 0;
    for (char *p = title; *p; p++) if ((unsigned char)*p < ' ') *p = ' ';
    size_t len = strlen(text), k = strlen(title);
    if (len > MAX_TEXT - sizeof title - 2) {
        len = capk_utf8_start(text, MAX_TEXT - sizeof title - 2);
        capk_toast(a, "The text is too long: this is its first part");
    }
    text[len] = 0;
    note n = { malloc(k + len + 3), 0, time(NULL) };
    if (!n.text) { free(text); return 0; }
    memcpy(n.text, title, k);
    /* without one, a first line with more after it can be the title */
    if (k || untitled(text) || !strchr(text, '\n')) n.text[k++] = '\n';
    for (const char *p = text; *p; p++) if (*p != '\r') n.text[k++] = *p;
    n.text[k] = 0;
    if (!strchr(n.text, '\n')) { n.text[k++] = '\n'; n.text[k] = 0; }
    n.len = (int)k;
    free(text);
    if (blank(&n) || add_note(0, n)) { free(n.text); return 0; }
    LOGI("notes: another app shared %d bytes", n.len);
    kept.finding = 0;
    open_note(a, 0);
    dirty = 1;
    save(a);
    return 1;
}

static void draw_widget(capk_app *a, capk_canvas *c);
static void tap_widget(capk_app *a, int what);

void app_init(capk_app *a)
{
    app = a;
    int restored = capk_keep(a, &kept, sizeof kept);
    static int loaded;
    if (!loaded) {                              /* once per process: the notes stay in memory */
        loaded = 1;
        font = capk_font_system("sans-serif");
        load(a);
    }
    capk_on_lifecycle(on_life);                 /* before the widget's own: that draws what was saved here */
    capk_widget(a, draw_widget, tap_widget);
    /* started for the widget alone: the notes stay as they are in the file, since the activity may
       come back with one of them open, kept by its number */
    if (!a->activity) return;
    for (int i = 0; restored && kept.open >= 0 && i < nnotes; i++)
        if (notes[i].edited == kept.edited) { kept.open = i; break; }
    drop_blank();
    edit.font = query.font = font;
    query.cur = query.sel = (int)strlen(kept.query);
    if (!restored && take_shared(a)) return;
    edit_note(kept.open < nnotes ? kept.open : -1);
    move_to(a, kept.cur);
    edit.follow = 0;                            /* it stays scrolled as it was */
    if (kept.open < 0) sort_notes();
    relist();
}

/* ------------------------------------------------------------------ draw */

typedef struct { uint32_t bg, bar, key, ink, dim, line, accent, on_accent, found; } palette;
static const palette light = {
    RGB(255, 253, 245), RGB(248, 226, 160), RGB(236, 206, 122), RGB(40, 36, 28), RGB(120, 112, 96),
    RGB(232, 226, 208), RGB(40, 140, 90), RGB(255, 255, 255), RGB(255, 222, 110),
};
static const palette dark = {
    RGB(24, 23, 20), RGB(44, 40, 30), RGB(74, 66, 44), RGB(238, 232, 216), RGB(150, 142, 124),
    RGB(48, 45, 38), RGB(90, 190, 130), RGB(20, 24, 20), RGB(112, 88, 20),
};

static void clamp_scroll(float *y, int h, int room)
{
    if (*y > h - room) *y = (float)(h - room);
    if (*y < 0) *y = 0;
}

/* "14:05" today, "Dec 14" this year, else "2025-12-14" */
static void when(char *out, size_t size, int64_t t)
{
    time_t at = (time_t)t, now = time(NULL);
    struct tm d, n;
    localtime_r(&at, &d);
    localtime_r(&now, &n);
    const char *fmt = d.tm_year != n.tm_year ? "%Y-%m-%d" : d.tm_yday != n.tm_yday ? "%b %d" : "%H:%M";
    if (!strftime(out, size, fmt, &d)) *out = 0;
}

/* a note's title, and the line under it: the first todo left, or the first line of its text.
   Returns 0 if it has no title, and title says so. */
static int summary(const note *n, char *title, char *under, size_t size)
{
    int done, total, named = 0, open = 0;
    progress(n, &done, &total);
    snprintf(title, size, total ? "Untitled list" : "Untitled note");
    char next[128] = "";
    for (int i = 0; ; i++) {
        int m = mark_at(n, i), from = i + (m ? MARK : 0), end = line_end(n, i);
        if (end > from) {
            int k = end - from < (int)sizeof next - 1 ? end - from : (int)sizeof next - 1;
            k = (int)capk_char_start(n->text + from, (size_t)k);
            if (!i) named = snprintf(title, size, "%.*s", k, n->text) > 0;
            else if (!open && (m == 1 || !*next)) {
                snprintf(next, sizeof next, "%.*s", k, n->text + from);
                open = m == 1;                  /* the first one still to do, if any */
            }
        }
        i = end;
        if (i >= n->len) break;
    }
    if (total && done == total) snprintf(under, size, "All %d done", total);
    else if (total) snprintf(under, size, "%d/%d done%s%s", done, total, *next ? ", " : "", next);
    else snprintf(under, size, "%s", next);
    return named;
}

/* The line that a match of len bytes at at is in, from a little before it, into out; the match is
   *len bytes at the place returned */
static int around(const note *n, int at, int *len, char *out, size_t size)
{
    int from = line_start(n, at), end = line_end(n, at + *len), k = 0;
    if (mark_at(n, from)) from += MARK;
    int near = at;
    for (int i = 0; i < 20 && near > from; i++) near = prev_char(n->text, near);
    if (near > from) {                          /* from a word's start, if there is one */
        int word = near + (int)strcspn(n->text + near, " ");
        from = word < at ? word + 1 : near;
        k = snprintf(out, size, "\xe2\x80\xa6");
    }
    int room = (int)size - 1 - k, m = end - from < room ? end - from : (int)capk_char_start(n->text + from, (size_t)room);
    memcpy(out + k, n->text + from, (size_t)m);
    out[k + m] = 0;
    for (char *s = out; *s; s++) if (*s == '\n') *s = ' ';
    at += k - from;
    if (at + *len > k + m) *len = k + m > at ? k + m - at : 0;
    return at;
}

/* the ground of len bytes at at in s, a text drawn at x, y and cut at w */
static void draw_mark(capk_canvas *c, const palette *p, int px, int x, int y, int w, const char *s, int at, int len)
{
    int l = text_w(px, s, at), r = l + text_w(px, s + at, len);
    if (r > w) r = w;
    if (r > l) capk_rect(c, x + l, y, r - l, line_h(px), p->found);
}

/* the bar over the list or a note; what is right of its text starts at right */
static void draw_top(capk_app *a, capk_canvas *c, const palette *p, int x, int right, const char *text)
{
    int s = scale(a), room = right - x - capk_dp(a, 8);
    capk_box t = top_bar(a);
    capk_rect(c, t.x, t.y, t.w, t.h, p->bar);
    int ts = capk_text_fit(s, 1, room, text);
    capk_text(c, x, a->safe_top + (bar_h(a) - 7 * ts) / 2, ts, p->ink, text);
    capk_theme_button(c, a, theme_box(a), s, p->key, p->ink);
}

static void draw_list(capk_app *a, capk_canvas *c, const palette *p)
{
    int s = scale(a), rh = row_h(a), m = margin(a), px = text_px(a), sp = small_px(a);
    capk_box v = view(a), safe = capk_safe(a);
    clamp_scroll(&kept.list_y, nhits * rh, v.h);
    capk_access_list(c, v, kept.list_y, (float)(nhits * rh - v.h));
    for (int i = (int)(kept.list_y / rh); i < nhits; i++) {
        const note *n = &notes[hits[i].note];
        int y = v.y + i * rh - (int)lroundf(kept.list_y);
        if (y >= v.y + v.h) break;
        char title[128], under[192], date[16];
        int named = summary(n, title, under, sizeof title), at = hits[i].at, len = hits[i].len;
        int in_text = at >= 0 && !in_title(n, at);
        if (in_text) at = around(n, at, &len, under, sizeof under);
        when(date, sizeof date, n->edited);
        capk_box r = { safe.x, y, safe.w, rh }, seen = capk_cross(r, v);
        if (seen.h) capk_button(c, seen, 1, p->bg, p->bg, title);       /* a tap target, for tests too */
        int ty = y + (rh - line_h(px) - line_h(sp)) / 2, dw = text_w(sp, date, (int)strlen(date));
        if (at >= 0 && !in_text && at + len <= (int)strlen(title))
            draw_mark(c, p, px, r.x + m, ty, r.w - 3 * m - dw, title, at, len);
        text_cut(c, px, r.x + m, ty, r.w - 3 * m - dw, named ? p->ink : p->dim, title);
        text_at(c, sp, r.x + r.w - m - dw, ty + (line_h(px) - line_h(sp)) / 2, p->dim, date,
                (int)strlen(date));
        if (in_text) draw_mark(c, p, sp, r.x + m, ty + line_h(px), r.w - 2 * m, under, at, len);
        text_cut(c, sp, r.x + m, ty + line_h(px), r.w - 2 * m, in_text ? p->ink : p->dim, under);
        capk_rect(c, r.x + m, y + rh - capk_dp(a, 1), r.w - 2 * m, capk_dp(a, 1), p->line);
    }
    if (!nhits) capk_text_center(c, v, s, p->dim, nnotes ? "NOTHING FOUND" : "NO NOTES YET");

    if (kept.finding) {
        capk_box t = top_bar(a), q = query_box(a);
        int y = q.y + (q.h - line_h(px)) / 2;
        capk_rect(c, t.x, t.y, t.w, t.h, p->bar);
        query.px = px;
        if (!*kept.query) text_cut(c, px, q.x + capk_dp(a, 4), y, q.w, p->dim, "Find in the notes");
        capk_edit_draw(a, c, &query, p->ink, p->accent, 1);
        capk_rect(c, q.x, y + line_h(px) + capk_dp(a, 2), q.w, capk_dp(a, 1), p->dim);
        capk_button(c, close_box(a), s, p->key, p->ink, "CLOSE");
    } else {
        char text[32];
        snprintf(text, sizeof text, "%d NOTE%s", nnotes, nnotes == 1 ? "" : "S");
        draw_top(a, c, p, safe.x + m, find_box(a).x, text);
        capk_button_fit(c, a, find_box(a), s, p->key, p->ink, "FIND");
    }
    capk_box u = undo_bar(a), b = bottom_bar(a);
    if (u.h) {
        char title[128], under[192];
        summary(&gone, title, under, sizeof title);
        capk_rect(c, u.x, u.y, u.w, u.h, p->line);
        int x = safe.x + m, w = text_w(sp, "Deleted ", 8), y = u.y + (u.h - line_h(sp)) / 2;
        text_at(c, sp, x, y, p->dim, "Deleted ", 8);
        text_cut(c, sp, x + w, y, undo_box(a).x - m - x - w, p->ink, title);
        capk_button(c, undo_box(a), s, p->accent, p->on_accent, "UNDO");
    }
    capk_rect(c, b.x, b.y, b.w, b.h, p->bar);
    int nb = list_buttons();
    capk_button_fit(c, a, button(a, 0, nb), s, p->key, p->ink, "+ NOTE");
    capk_button_fit(c, a, button(a, 1, nb), s, p->key, p->ink, "+ TODO LIST");
    if (nb > 2) capk_button_fit(c, a, button(a, 2, nb), s, p->key, p->ink, "+ WIDGET");
}

/* a todo's box, side pixels wide */
static void draw_box(capk_canvas *c, const palette *p, int x, int y, int side, int thin, int done)
{
    capk_rect(c, x, y, side, side, done ? p->accent : p->dim);
    if (!done) {
        capk_rect(c, x + thin, y + thin, side - 2 * thin, side - 2 * thin, p->bg);
        return;
    }
    int mx = x + side * 2 / 5, my = y + side * 7 / 10;
    capk_line(c, x + side / 4, y + side / 2, mx, my, 2 * thin, p->on_accent);
    capk_line(c, mx, my, x + side * 3 / 4, y + side * 3 / 10, 2 * thin, p->on_accent);
}

static capk_box tick_box(capk_app *a, const capk_row *r)       /* the whole of what a tap ticks */
{
    capk_box g = page(a);
    int pad = capk_dp(a, 7);
    capk_box b = { g.x - margin(a), g.y + r->y - pad - (int)lroundf(kept.edit_y), margin(a) + indent(a),
                   line_h(text_px(a)) + 2 * pad };
    return b;
}

/* the ground of each place in the open note that has what is looked for */
static void draw_found(capk_canvas *c, const palette *p, capk_box v, int top)
{
    const note *n = &notes[kept.open];
    int len = 0, at = *wanted ? find_in(n, 0, &len) : -1;
    for (int i = 0; i < edit.nrows && at >= 0; i++) {
        const capk_row *r = &edit.rows[i];
        int y = top + r->y;
        if (y >= v.y + v.h) break;
        while (at >= 0 && at < r->to) {
            int from = at > r->from ? at : r->from, to = at + len < r->to ? at + len : r->to;
            if (to > from && y + line_h(r->px) > v.y)
                draw_mark(c, p, r->px, edit.x + r->x, y, v.w, n->text + r->from, from - r->from, to - from);
            if (at + len > r->to) break;        /* it goes on in the next row */
            at = find_in(n, at + len, &len);
        }
    }
}

static void draw_editor(capk_app *a, capk_canvas *c, const palette *p)
{
    const note *n = &notes[kept.open];
    int s = scale(a), thin = capk_dp(a, 1.5f), side = box_side(a);
    capk_box v = view(a), g = page(a);
    lay_out(a);

    static int last_h;                          /* the keyboard came up: keep the cursor in sight */
    if (v.h != last_h && a->keyboard_up) edit.follow = 1;
    last_h = v.h;
    capk_box cur = capk_edit_place(&edit, edit.cur);
    int m = margin(a), all = rows_h + m + line_h(text_px(a)), cy = cur.y - edit.y;
    if (edit.follow) {
        if (cy + cur.h + m - kept.edit_y > v.h) kept.edit_y = (float)(cy + cur.h + m - v.h);
        if (cy - kept.edit_y < 0) kept.edit_y = (float)cy;
        edit.follow = 0;
    }
    clamp_scroll(&kept.edit_y, all, v.h);
    capk_access_list(c, v, kept.edit_y, (float)(all - v.h));
    kept.cur = edit.cur;
    kept.edited = n->edited;

    int top = edit.y = g.y - (int)lroundf(kept.edit_y), boxes = 0;
    draw_found(c, p, v, top);
    capk_edit_under(a, c, &edit, p->accent);
    for (int i = 0; i < edit.nrows; i++) {
        const capk_row *r = &edit.rows[i];
        int mark = of_row[i].mark, first = of_row[i].first;
        int y = top + r->y, x = g.x + r->x, done = mark == 2, px = r->px, lh = line_h(px);
        boxes += mark && first;
        if (y + 2 * lh < v.y || y > v.y + v.h + lh) continue;
        if (mark && first) {
            capk_box seen = capk_cross(tick_box(a, r), v);
            char label[16];
            snprintf(label, sizeof label, "TICK %d", boxes);
            if (seen.h) {
                capk_button(c, seen, 1, p->bg, p->bg, label);
                char said[200];
                int end = line_end(n, r->from);
                snprintf(said, sizeof said, "%.*s", end - r->from > 190 ? 190 : end - r->from, n->text + r->from);
                capk_access_is(done ? CAPK_ON : CAPK_OFF, said);
            }
            draw_box(c, p, g.x, y + (lh - side) / 2, side, thin, done);
        }
        int seen = r->to;                       /* without the spaces it was wrapped at */
        while (seen > r->from && n->text[seen - 1] == ' ') seen--;
        int w = text_w(px, n->text + r->from, seen - r->from);
        text_at(c, px, x, y, done ? p->dim : p->ink, n->text + r->from, r->to - r->from);
        if (done) capk_rect(c, x, y + lh * 11 / 20, w, thin, p->dim);
        if (!r->to) text_at(c, px, x, y, p->dim, "Title", 5);           /* a hint, while it is empty */
        if (r->to == line_end(n, 0))
            capk_rect(c, g.x, y + lh + capk_dp(a, 6), g.w, capk_dp(a, 1), p->line);
    }
    if (edit.cur == edit.sel) capk_rect(c, cur.x - thin / 2, top + cy, 2 * thin, cur.h, p->accent);

    char text[48], date[16];
    int d, total;
    progress(n, &d, &total);
    when(date, sizeof date, n->edited);
    if (total) snprintf(text, sizeof text, "%d/%d DONE", d, total);
    else snprintf(text, sizeof text, "%s", date);
    capk_box l = list_box(a), b = bottom_bar(a);
    draw_top(a, c, p, l.x + l.w + capk_dp(a, 12), theme_box(a).x, text);
    capk_button(c, l, s, p->key, p->ink, "LIST");
    capk_rect(c, b.x, b.y, b.w, b.h, p->bar);
    if (!button(a, 0, KEYS).h) return;
    int todo = mark_at(n, line_start(n, edit.cur));
    capk_button_fit(c, a, button(a, 0, KEYS), s, todo ? p->accent : p->key, todo ? p->on_accent : p->ink, "TODO");
    capk_access_is(todo ? CAPK_ON : CAPK_OFF, "This line is a todo");
    static const char *const names[KEYS] = { NULL, "COPY", "PASTE", "SHARE", "DELETE" };
    for (int i = 1; i < KEYS; i++) capk_button_fit(c, a, button(a, i, KEYS), s, p->key, p->ink, names[i]);
}

/* ------------------------------------------------------------------ the home screen widget */

static note *latest(void)               /* what the widget shows: the note edited last; NULL: none */
{
    note *n = NULL;
    for (int i = 0; i < nnotes; i++)
        if (!blank(&notes[i]) && (!n || notes[i].edited > n->edited)) n = &notes[i];
    return n;
}

/* names the todo at at for a tap: where it is, and 15 bits of what it says, since the widget may
   still show the note as it was */
static int todo_name(const note *n, int at)
{
    unsigned h = 0;
    for (int i = at + MARK, end = line_end(n, at); i < end; i++) h = h * 31 + (unsigned char)n->text[i];
    return (int)((h ^ h >> 15) & 0x7fff) << 16 | at;
}

static void tap_widget(capk_app *a, int what)
{
    note *n = latest();
    int at = what & 0xffff;
    if (!n || at >= n->len || line_start(n, at) != at || !mark_at(n, at) || todo_name(n, at) != what) {
        LOGI("notes: that todo has changed");
        return;
    }
    flip(n, at);
    n->edited = time(NULL);
    dirty = 1;
    save(a);
    capk_redraw(a);
}

/* The title, then a line for each line of the note that has text. If they do not all fit, the todos
   that are done are left out, and then the end, with how many more there are. */
static void draw_widget(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    const note *n = latest();
    int m = capk_dp(a, 14), px = text_px(a) * 8 / 9, sp = small_px(a), head = capk_dp(a, 38), row = capk_dp(a, 34);
    int side = box_side(a), thin = capk_dp(a, 1.5f), w = c->w - 2 * m;
    capk_clear(c, p->bg);
    capk_rect(c, 0, 0, c->w, head, p->bar);
    char title[128] = "Notes", under[192], count[32] = "";
    int named = 1, d = 0, total = 0;
    if (n) {
        named = summary(n, title, under, sizeof title);
        progress(n, &d, &total);
    }
    if (total) snprintf(count, sizeof count, "%d/%d", d, total);
    int cw = text_w(sp, count, (int)strlen(count));
    text_cut(c, px, m, (head - line_h(px)) / 2, w - cw - m / 2, named ? p->ink : p->dim, title);
    text_at(c, sp, c->w - m - cw, (head - line_h(sp)) / 2, p->dim, count, (int)strlen(count));
    if (!n) { text_cut(c, px, m, head + (row - line_h(px)) / 2, w, p->dim, "No notes yet"); return; }

    int lines = 0, room = (c->h - head) / row;
    for (int i = line_end(n, 0) + 1; i < n->len; i = line_end(n, i) + 1)
        lines += line_end(n, i) > i + (mark_at(n, i) ? MARK : 0);
    int skip = lines > room, y = head;          /* the todos that are done */
    if (skip)
        for (int i = line_end(n, 0) + 1; i < n->len; i = line_end(n, i) + 1)
            lines -= mark_at(n, i) == 2 && line_end(n, i) > i + MARK;
    for (int i = line_end(n, 0) + 1; i < n->len; i = line_end(n, i) + 1) {
        int k = mark_at(n, i), from = i + (k ? MARK : 0), x = m + (k ? indent(a) : 0), end = line_end(n, i);
        if (end <= from || (skip && k == 2)) continue;
        if (lines > 1 && y + 2 * row > c->h) break;
        int ty = y + (row - line_h(px)) / 2, shown = c->w - m - x;
        const char *s = piece(n->text + from, end - from);
        text_cut(c, px, x, ty, shown, k == 2 ? p->dim : p->ink, s);
        if (k == 2) {
            int tw = capk_font_width(font, px, s);
            capk_rect(c, x, ty + line_h(px) * 11 / 20, tw < shown ? tw : shown, thin, p->dim);
        }
        if (k) {
            draw_box(c, p, m, y + (row - side) / 2, side, thin, k == 2);
            char label[64];
            int said = end - from < 40 ? end - from : (int)capk_char_start(s, 40);
            snprintf(label, sizeof label, "%s %.*s", k == 2 ? "Untick" : "Tick", said, s);
            capk_box b = { 0, y, m + indent(a), row };
            if (i <= 0xffff) capk_widget_tap(b, todo_name(n, i), label);
        }
        y += row;
        lines--;
    }
    char more[32];
    snprintf(more, sizeof more, lines ? "%d more" : "All done", lines);
    if (lines || (skip && y == head)) text_cut(c, sp, m, y + (row - line_h(sp)) / 2, w, p->dim, more);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    capk_clear(c, p->bg);
    if (kept.open < 0) { draw_list(a, c, p); if (kept.finding) capk_edit_over(a, c, &query, p->accent); }
    else { draw_editor(a, c, p); capk_edit_over(a, c, &edit, p->accent); }
}

/* ------------------------------------------------------------------ input */

static int key(capk_app *a, const AInputEvent *e)
{
    int code = AKeyEvent_getKeyCode(e), action = AKeyEvent_getAction(e);
    int down = action == AKEY_EVENT_ACTION_DOWN;
    if (code == AKEYCODE_BACK) {                /* hides the keyboard, then closes the note, then the search */
        if (kept.open < 0 && !kept.finding) return 0;
        if (action == AKEY_EVENT_ACTION_UP) {
            if (a->keyboard_up) { capk_keyboard(a, 0, NULL); capk_redraw(a); }
            else if (kept.open < 0) find(a, 0);
            else close_note(a);
        }
        return 1;
    }
    if (!down || kept.open < 0) return 0;
    switch (code) {
    case AKEYCODE_DEL: backspace(a); return 1;
    case AKEYCODE_FORWARD_DEL: delete_next(a); return 1;
    }
    return 0;
}

static void tap_list(capk_app *a, float y)
{
    int i = (int)((y - view(a).y + kept.list_y) / row_h(a));
    if (i >= 0 && i < nhits) open_hit(a, i);
}

static void tap_page(capk_app *a, float x, float y)     /* ticks a box, or places the cursor */
{
    lay_out(a);
    for (int i = 0; i < edit.nrows; i++)
        if (of_row[i].mark && of_row[i].first && capk_inside(tick_box(a, &edit.rows[i]), x, y)) {
            tick(a, edit.rows[i].from);
            return;
        }
    move_to(a, capk_edit_at(a, &edit, x, y));
    if (!a->keyboard_up) capk_keyboard(a, 1, &edit);
}

static void press_list(capk_app *a, float x, float y)
{
    int n = list_buttons();
    if (kept.finding && capk_inside(close_box(a), x, y)) find(a, 0);
    else if (!kept.finding && capk_inside(find_box(a), x, y)) find(a, 1);
    else if (capk_inside(button(a, 0, n), x, y)) new_note(a, NEW_NOTE);
    else if (capk_inside(button(a, 1, n), x, y)) new_note(a, NEW_LIST);
    else if (n > 2 && capk_inside(button(a, 2, n), x, y)) {
        if (capk_widget_pin(a)) capk_toast(a, "Add it from the home screen: long press there, then Widgets");
    }
    else if (capk_inside(undo_box(a), x, y)) undo(a);
}

static void press_editor(capk_app *a, float x, float y)
{
    const char *copied = notes[kept.open].text;         /* with its title, if it has one */
    if (capk_inside(list_box(a), x, y)) close_note(a);
    else if (capk_inside(button(a, 0, KEYS), x, y)) toggle_todo(a);
    else if (capk_inside(button(a, 1, KEYS), x, y) && edit.cur != edit.sel)
        capk_edit_do(a, &edit, CAPK_COPY);              /* what is selected */
    else if (capk_inside(button(a, 1, KEYS), x, y))
        capk_toast(a, capk_clipboard_set(a, copied + (*copied == '\n')) ? "Copying failed" : "Note copied");
    else if (capk_inside(button(a, 2, KEYS), x, y)) capk_edit_do(a, &edit, CAPK_PASTE);
    else if (capk_inside(button(a, 3, KEYS), x, y)) {
        if (capk_share_text(a, copied + (*copied == '\n'))) capk_toast(a, "Sharing failed");
    } else if (capk_inside(button(a, 4, KEYS), x, y)) delete_note(a);
}

/* buttons act when touched; in the view a drag scrolls, and a tap acts when it ends */
int app_input(capk_app *a, const AInputEvent *e)
{
    static int on, moved;
    static float start_y, last_y;
    if (kept.open >= 0 && capk_edit_input(a, &edit, e)) return 1;
    if (kept.open < 0 && kept.finding && capk_edit_input(a, &query, e)) return 1;
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) return key(a, e);
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    float *scroll = kept.open < 0 ? &kept.list_y : &kept.edit_y;        /* clamped when drawn */
    if (action == AMOTION_EVENT_ACTION_SCROLL) {                        /* a mouse wheel */
        *scroll -= AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_VSCROLL, 0) * capk_dp(a, 64);
        capk_redraw(a);
    } else if (action == AMOTION_EVENT_ACTION_DOWN) {
        on = moved = 0;
        if ((kept.open >= 0 || !kept.finding) && capk_inside(theme_box(a), x, y)) capk_set_theme(a, a->theme + 1);
        else if (capk_inside(view(a), x, y)) { on = 1; start_y = last_y = y; }
        else if (kept.open < 0) press_list(a, x, y);
        else press_editor(a, x, y);
    } else if (action == AMOTION_EVENT_ACTION_MOVE && on) {
        if (fabsf(y - start_y) > capk_dp(a, 8)) moved = 1;
        if (moved) { *scroll -= y - last_y; capk_redraw(a); }
        last_y = y;
    } else if (action == AMOTION_EVENT_ACTION_UP && on) {
        on = 0;
        if (!moved && kept.open < 0) tap_list(a, y);
        else if (!moved) tap_page(a, x, y);
    }
    return 1;
}
