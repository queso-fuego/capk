/* notes: notes and todo lists. A note has a title and a text, kept as one: the first line is
 * the title, which may be empty, and the text always follows it. In the text, a line that
 * starts with "[ ] " or "[x] " is a todo, shown with a box that a tap ticks, so one note can
 * hold both. The list shows the notes, the last edited first, and how much of each is done.
 *
 * The text is drawn in the phone's own font (capk_font_system), wrapped and laid out here so
 * that a tap can place the cursor. It is typed on the on-screen keyboard (capk_keyboard) or a
 * hardware one. All the notes are in one file, notes.txt, saved a second after a change and
 * whenever a note or the app is left. */
#include "capk.h"
#include <android/looper.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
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
} kept = { -1, 0, 0, 0 };

static capk_app *app;
static capk_font *font;                 /* NULL: no TrueType font, the 5x7 one instead */
static int dirty, save_fd = -1;
static int follow;                      /* the next draw scrolls to the cursor */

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
    else { dirty = 0; LOGI("notes: saved %d", nnotes); }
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
        if ((blank(&n) && nnotes != kept.open) || add_note(nnotes, n)) free(n.text);
        s = text + len + 1;
    }
    if (s < end) {                      /* not as this app writes it: keep it aside */
        LOGE("notes: notes.txt is damaged at byte %d; a copy is in notes.bad", (int)(s - d));
        capk_save(a, "notes.bad", d, size);
    }
    free(d);
    LOGI("notes: loaded %d", nnotes);
}

static void save_in(int seconds)
{
    struct itimerspec it = { { 0, 0 }, { seconds, 0 } };
    timerfd_settime(save_fd, 0, &it, NULL);
}
static int on_save(int fd, int events, void *data)
{
    (void)events; (void)data;
    uint64_t n;
    if (read(fd, &n, sizeof n) == (ssize_t)sizeof n) save(app);
    return 1;
}

static void changed(capk_app *a)        /* saved a second after the first change */
{
    if (kept.open >= 0) notes[kept.open].edited = time(NULL);
    if (!dirty) save_in(1);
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
static int lowest(capk_app *a)                  /* above the keyboard, or the system's bar */
{
    int up = a->keyboard_up ? a->keyboard_height : 0;
    return a->height - (up > a->safe_bottom ? up : a->safe_bottom);
}
static capk_box bottom_bar(capk_app *a)         /* the buttons; none on a low screen, typing */
{
    int low = lowest(a), top = low - bar_h(a);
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
    int m = capk_dp(a, 8), h = lowest(a) - b.y;
    capk_box row = { s.x + m, b.y + m, s.w - 2 * m, h > 2 * m ? h - 2 * m : 0 };
    return capk_cell(row, i, n, m);
}
static capk_box theme_box(capk_app *a)
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 8), w = CAPK_THEME_W * scale(a);
    capk_box b = { s.x + s.w - w - m, s.y + m, w, bar_h(a) - 2 * m };
    return b;
}
static capk_box list_box(capk_app *a)           /* LIST, at the left of the editor's bar */
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 8);
    capk_box b = { s.x + m, s.y + m, capk_dp(a, 72), bar_h(a) - 2 * m };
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

static int old_scale(int px) { return px / 9 > 1 ? px / 9 : 1; }       /* the 5x7 font's */
static int text_w(int px, const char *s, int n)
{
    const char *p = piece(s, n);
    if (font) return capk_font_width(font, px, p);
    for (n = 0; *p; n++) capk_utf8_next(&p);
    return n * 6 * old_scale(px);
}
static void text_at(capk_canvas *c, int px, int x, int y, uint32_t color, const char *s, int n)
{
    if (font) capk_font_text(c, font, x, y, px, color, piece(s, n));
    else capk_text(c, x, y + old_scale(px), old_scale(px), color, piece(s, n));
}
static int line_h(int px) { return font ? capk_font_line(font, px) : 10 * old_scale(px); }

static int next_char(const char *s, int at)
{
    const char *p = s + at;
    capk_utf8_next(&p);
    return (int)(p - s);
}
static int prev_char(const char *s, int at)
{
    do at--; while (at > 0 && ((unsigned char)s[at] & 0xc0) == 0x80);
    return at;
}

/* s up to its newline, cut to w pixels with "..." if it is wider */
static void text_cut(capk_canvas *c, int px, int x, int y, int w, uint32_t color, const char *s)
{
    int n = (int)strcspn(s, "\n"), dots = text_w(px, "...", 3), k = 0;
    if (n > 400) n = 400;                       /* wider than any screen */
    while (n && ((unsigned char)s[n] & 0xc0) == 0x80) n--;
    if (text_w(px, s, n) <= w) { text_at(c, px, x, y, color, s, n); return; }
    for (int q = 0; q < n && text_w(px, s, q = next_char(s, q)) + dots <= w; ) k = q;
    text_at(c, px, x, y, color, s, k);
    text_at(c, px, x + text_w(px, s, k), y, color, "...", 3);
}

/* The open note's lines as they show, wrapped at spaces. A byte offset belongs to the last
   line that starts at or before it. */
typedef struct {
    int from, to;                       /* bytes of the text; a wrapped line's to is the next's from */
    int x, y, px;                       /* in the page, and the size of the text */
    int mark;                           /* of the note's line it is in */
    int first, last;                    /* of that line */
} row;
static row *rows;
static int nrows, rows_h;               /* rows_h: the height of it all */

static void add_row(row r)
{
    static int cap;
    if (nrows == cap) {
        row *more = realloc(rows, (size_t)(cap + 64) * sizeof *more);
        if (!more) return;
        rows = more;
        cap += 64;
    }
    rows[nrows++] = r;
}

static int wrap(const char *s, int from, int end, int px, int w)     /* where the next row starts */
{
    int fit = from;
    while (fit < end) {                 /* a word more, and the spaces after it */
        int e = fit;
        while (e < end && s[e] != ' ') e++;
        if (text_w(px, s + from, e - from) > w) break;
        while (e < end && s[e] == ' ') e++;
        fit = e;
    }
    if (fit > from) return fit;
    while (fit < end) {                 /* a word wider than the page breaks anywhere */
        int e = next_char(s, fit);
        if (fit > from && text_w(px, s + from, e - from) > w) break;
        fit = e;
    }
    return fit;
}

static void lay_out(capk_app *a)
{
    const note *n = &notes[kept.open];
    int w = page(a).w, pad = capk_dp(a, 7), y = 0;
    nrows = 0;
    for (int at = 0; ; at++) {
        int m = mark_at(n, at), end = line_end(n, at), x = m ? indent(a) : 0;
        int px = at ? text_px(a) : title_px(a), lh = line_h(px);
        int from = at + (m ? MARK : 0), first = 1;
        if (m) y += pad;                /* todos further apart, to tap them */
        do {
            int to = wrap(n->text, from, end, px, w - x);
            add_row((row){ from, to, x, y, px, m, first, to >= end });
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
}

static int row_of(int at)
{
    int i = nrows - 1;
    while (i > 0 && rows[i].from > at) i--;
    return i;
}
static int cursor_x(const row *r)
{
    return r->x + text_w(r->px, notes[kept.open].text + r->from, kept.cur - r->from);
}

/* the place in row r nearest to x */
static int at_x(const row *r, float x)
{
    const char *s = notes[kept.open].text;
    int best = r->from;
    float near = fabsf(x - r->x);
    for (int at = r->from; at < r->to; ) {
        at = next_char(s, at);
        if (at == r->to && !r->last) break;            /* that is the next row's start */
        float d = fabsf(x - (r->x + text_w(r->px, s + r->from, at - r->from)));
        if (d >= near) break;
        near = d;
        best = at;
    }
    return best;
}

/* ------------------------------------------------------------------ editing */

static void fix_cursor(void)                    /* not inside a mark */
{
    const note *n = &notes[kept.open];
    if (kept.cur > n->len) kept.cur = n->len;
    if (kept.cur < 0) kept.cur = 0;
    while (kept.cur && ((unsigned char)n->text[kept.cur] & 0xc0) == 0x80) kept.cur--;
    int start = line_start(n, kept.cur);
    if (mark_at(n, start) && kept.cur < start + MARK) kept.cur = start + MARK;
}

static void move_to(capk_app *a, int at)
{
    kept.cur = at;
    fix_cursor();
    follow = 1;
    capk_redraw(a);
}

/* the open note's bytes from..to replaced by k bytes of s; the cursor stays on its character */
static int splice(capk_app *a, int from, int to, const char *s, int k)
{
    note *n = &notes[kept.open];
    int len = n->len - (to - from) + k;
    if (len > MAX_TEXT) { capk_toast(a, "This note is full"); return -1; }
    if (len > n->len) {
        char *more = realloc(n->text, (size_t)len + 1);
        if (!more) return -1;
        n->text = more;
    }
    memmove(n->text + from + k, n->text + to, (size_t)(n->len - to) + 1);
    memcpy(n->text + from, s, (size_t)k);
    n->len = len;
    if (kept.cur >= to) kept.cur += k - (to - from);
    else if (kept.cur > from) kept.cur = from;
    fix_cursor();
    follow = 1;
    changed(a);
    return 0;
}

/* from the title on to the text; in a list, the next todo; on an empty one, the list ends */
static void enter(capk_app *a)
{
    const note *n = &notes[kept.open];
    if (in_title(n, kept.cur)) { move_to(a, line_end(n, 0) + 1); return; }
    int start = line_start(n, kept.cur), m = mark_at(n, start);
    if (m && line_end(n, start) == start + MARK) splice(a, start, start + MARK, "", 0);
    else splice(a, kept.cur, kept.cur, "\n[ ] ", m ? 1 + MARK : 1);
}

static void type(capk_app *a, const char *s)
{
    if (kept.open < 0) return;
    while (*s) {
        int k = (int)strcspn(s, "\r\n");
        if (k && splice(a, kept.cur, kept.cur, s, k)) return;
        s += k;
        if (*s == '\n') enter(a);
        if (*s) s++;
    }
}

/* at the start of a todo, its box goes first; at the start of the text, back to the title */
static void backspace(capk_app *a)
{
    const note *n = &notes[kept.open];
    int start = line_start(n, kept.cur);
    if (mark_at(n, start) && kept.cur == start + MARK) splice(a, start, kept.cur, "", 0);
    else if (kept.cur == line_end(n, 0) + 1) move_to(a, kept.cur - 1);
    else if (kept.cur) splice(a, prev_char(n->text, kept.cur), kept.cur, "", 0);
}

static void delete_next(capk_app *a)
{
    const note *n = &notes[kept.open];
    if (kept.cur >= n->len || kept.cur == line_end(n, 0)) return;       /* the title stays apart */
    int to = next_char(n->text, kept.cur);
    if (n->text[kept.cur] == '\n' && mark(n->text + to)) to += MARK;     /* join: without its box */
    splice(a, kept.cur, to, "", 0);
}

/* the cursor's line, with a box or without; from the title, the first line of the text */
static void toggle_todo(capk_app *a)
{
    const note *n = &notes[kept.open];
    if (in_title(n, kept.cur)) {
        enter(a);
        if (mark_at(n, line_start(n, kept.cur))) return;        /* it has one */
    }
    int start = line_start(n, kept.cur);
    if (mark_at(n, start)) splice(a, start, start + MARK, "", 0);
    else splice(a, start, start, "[ ] ", MARK);
}

static void tick(capk_app *a, int at)   /* the todo whose text starts at at */
{
    note *n = &notes[kept.open];
    char *box = n->text + at - MARK + 1;
    *box = *box == ' ' ? 'x' : ' ';
    int done, total;
    progress(n, &done, &total);
    LOGI("notes: %d of %d done", done, total);
    changed(a);
}

static void paste(capk_app *a)
{
    char *s = capk_clipboard_get(a);
    if (!s) { capk_toast(a, "Nothing to paste"); return; }
    const note *n = &notes[kept.open];
    int title = in_title(n, kept.cur), k = 0;
    for (int i = 0; s[i]; i++) if (s[i] != '\r') s[k++] = s[i];
    s[k] = 0;
    if (title && mark(s) && !line_end(n, 0)) splice(a, 0, 0, "\n", 1);        /* todos are no title */
    /* into the title, the first line is it and the rest goes before the text; a list keeps its
       own boxes; other lines, into a list, each get one */
    if (title || strstr(s, "[ ] ") || strstr(s, "[x] ")) splice(a, kept.cur, kept.cur, s, k);
    else type(a, s);
    free(s);
}

/* ------------------------------------------------------------------ open and close */

static void on_text(capk_app *a, const char *utf8) { type(a, utf8); }

static void forget_gone(void) { free(gone.text); gone.text = NULL; }

static void open_note(capk_app *a, int i)
{
    forget_gone();
    kept.open = i;
    kept.cur = notes[i].len;
    kept.edit_y = 0;
    LOGI("notes: opened %d, %d bytes", i, notes[i].len);
    capk_redraw(a);
}

static void new_note(capk_app *a, const char *text)
{
    note n = { strdup(text), (int)strlen(text), time(NULL) };
    if (!n.text || add_note(0, n)) { free(n.text); return; }
    open_note(a, 0);
    kept.cur = 0;                               /* in the title */
    follow = 1;
    capk_keyboard(a, 1, on_text);
}

static void close_note(capk_app *a)     /* back to the list; a note with nothing in it goes */
{
    if (a->keyboard_up) capk_keyboard(a, 0, NULL);
    if (blank(&notes[kept.open])) { free(take_note(kept.open).text); dirty = 1; }
    kept.open = -1;
    sort_notes();
    save(a);
    capk_redraw(a);
}

static void delete_note(capk_app *a)
{
    if (blank(&notes[kept.open])) { close_note(a); return; }
    if (a->keyboard_up) capk_keyboard(a, 0, NULL);
    forget_gone();
    gone = take_note(kept.open);
    kept.open = -1;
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
    dirty = 1;
    save(a);
    capk_redraw(a);
}

static void on_life(int resumed) { if (!resumed) save(app); }

void app_init(capk_app *a)
{
    app = a;
    capk_keep(a, &kept, sizeof kept);
    if (save_fd < 0) {                          /* once per process: the notes stay in memory */
        save_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        ALooper_addFd(ALooper_forThread(), save_fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT,
                      on_save, NULL);
        font = capk_font_system("sans-serif");
        load(a);
    }
    if (kept.open >= nnotes) kept.open = -1;
    if (kept.open < 0) sort_notes();
    else fix_cursor();
    capk_on_lifecycle(on_life);
}

/* ------------------------------------------------------------------ draw */

typedef struct { uint32_t bg, bar, key, ink, dim, line, accent, on_accent; } palette;
static const palette light = {
    RGB(255, 253, 245), RGB(248, 226, 160), RGB(236, 206, 122), RGB(40, 36, 28), RGB(120, 112, 96),
    RGB(232, 226, 208), RGB(40, 140, 90), RGB(255, 255, 255),
};
static const palette dark = {
    RGB(24, 23, 20), RGB(44, 40, 30), RGB(74, 66, 44), RGB(238, 232, 216), RGB(150, 142, 124),
    RGB(48, 45, 38), RGB(90, 190, 130), RGB(20, 24, 20),
};

/* b's part inside v, which may be empty */
static capk_box within(capk_box b, capk_box v)
{
    int y0 = b.y > v.y ? b.y : v.y, y1 = b.y + b.h < v.y + v.h ? b.y + b.h : v.y + v.h;
    b.y = y0;
    b.h = y1 > y0 ? y1 - y0 : 0;
    return b;
}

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
            while (k < end - from && k && ((unsigned char)n->text[from + k] & 0xc0) == 0x80) k--;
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

static void draw_top(capk_app *a, capk_canvas *c, const palette *p, int x, const char *text)
{
    int s = scale(a), room = theme_box(a).x - x - capk_dp(a, 8);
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
    clamp_scroll(&kept.list_y, nnotes * rh, v.h);
    for (int i = (int)(kept.list_y / rh); i < nnotes; i++) {
        int y = v.y + i * rh - (int)lroundf(kept.list_y);
        if (y >= v.y + v.h) break;
        char title[128], under[192], date[16];
        int named = summary(&notes[i], title, under, sizeof title);
        when(date, sizeof date, notes[i].edited);
        capk_box r = { safe.x, y, safe.w, rh }, seen = within(r, v);
        if (seen.h) capk_button(c, seen, 1, p->bg, p->bg, title);       /* a tap target, for tests too */
        int ty = y + (rh - line_h(px) - line_h(sp)) / 2, dw = text_w(sp, date, (int)strlen(date));
        text_cut(c, px, r.x + m, ty, r.w - 3 * m - dw, named ? p->ink : p->dim, title);
        text_at(c, sp, r.x + r.w - m - dw, ty + (line_h(px) - line_h(sp)) / 2, p->dim, date,
                (int)strlen(date));
        text_cut(c, sp, r.x + m, ty + line_h(px), r.w - 2 * m, p->dim, under);
        capk_rect(c, r.x + m, y + rh - capk_dp(a, 1), r.w - 2 * m, capk_dp(a, 1), p->line);
    }
    if (!nnotes) capk_text_center(c, v, s, p->dim, "NO NOTES YET");

    char text[32];
    snprintf(text, sizeof text, "%d NOTE%s", nnotes, nnotes == 1 ? "" : "S");
    draw_top(a, c, p, safe.x + m, text);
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
    capk_button(c, button(a, 0, 2), s, p->key, p->ink, "+ NOTE");
    capk_button(c, button(a, 1, 2), s, p->key, p->ink, "+ TODO LIST");
}

static capk_box tick_box(capk_app *a, const row *r)       /* the whole of what a tap ticks */
{
    capk_box g = page(a);
    int pad = capk_dp(a, 7);
    capk_box b = { g.x - margin(a), g.y + r->y - pad - (int)lroundf(kept.edit_y), margin(a) + indent(a),
                   line_h(text_px(a)) + 2 * pad };
    return b;
}

static void draw_editor(capk_app *a, capk_canvas *c, const palette *p)
{
    const note *n = &notes[kept.open];
    int s = scale(a), thin = capk_dp(a, 1.5f), side = box_side(a);
    capk_box v = view(a), g = page(a);
    lay_out(a);

    static int last_h;                          /* the keyboard came up: keep the cursor in sight */
    if (v.h != last_h && a->keyboard_up) follow = 1;
    last_h = v.h;
    const row *cr = &rows[row_of(kept.cur)];
    int m = margin(a), ch = line_h(cr->px), all = rows_h + m + line_h(text_px(a));
    if (follow) {
        if (cr->y + ch + m - kept.edit_y > v.h) kept.edit_y = (float)(cr->y + ch + m - v.h);
        if (cr->y - kept.edit_y < 0) kept.edit_y = (float)cr->y;
        follow = 0;
    }
    clamp_scroll(&kept.edit_y, all, v.h);

    int top = g.y - (int)lroundf(kept.edit_y), boxes = 0;
    for (int i = 0; i < nrows; i++) {
        const row *r = &rows[i];
        int y = top + r->y, x = g.x + r->x, done = r->mark == 2, px = r->px, lh = line_h(px);
        boxes += r->mark && r->first;
        if (y + 2 * lh < v.y || y > v.y + v.h + lh) continue;
        if (r->mark && r->first) {
            capk_box seen = within(tick_box(a, r), v);
            char label[16];
            snprintf(label, sizeof label, "TICK %d", boxes);
            if (seen.h) capk_button(c, seen, 1, p->bg, p->bg, label);
            int bx = g.x, by = y + (lh - side) / 2;
            capk_rect(c, bx, by, side, side, done ? p->accent : p->dim);
            if (done) {
                capk_line(c, bx + side / 4, by + side / 2, bx + side * 2 / 5, by + side * 7 / 10, 2 * thin,
                          p->on_accent);
                capk_line(c, bx + side * 2 / 5, by + side * 7 / 10, bx + side * 3 / 4, by + side * 3 / 10,
                          2 * thin, p->on_accent);
            } else {
                capk_rect(c, bx + thin, by + thin, side - 2 * thin, side - 2 * thin, p->bg);
            }
        }
        int seen = r->to;                       /* without the spaces it was wrapped at */
        while (seen > r->from && n->text[seen - 1] == ' ') seen--;
        int w = text_w(px, n->text + r->from, seen - r->from);
        text_at(c, px, x, y, done ? p->dim : p->ink, n->text + r->from, r->to - r->from);
        if (done) capk_rect(c, x, y + lh * 11 / 20, w, thin, p->dim);
        if (!r->to) text_at(c, px, x, y, p->dim, "Title", 5);           /* a hint, while it is empty */
        if (r->last && r->to == line_end(n, 0))
            capk_rect(c, g.x, y + lh + capk_dp(a, 6), g.w, capk_dp(a, 1), p->line);
    }
    capk_rect(c, g.x + cursor_x(cr) - thin / 2, top + cr->y, 2 * thin, ch, p->accent);

    char text[48], date[16];
    int d, total;
    progress(n, &d, &total);
    when(date, sizeof date, n->edited);
    if (total) snprintf(text, sizeof text, "%d/%d DONE", d, total);
    else snprintf(text, sizeof text, "%s", date);
    capk_box l = list_box(a), b = bottom_bar(a);
    draw_top(a, c, p, l.x + l.w + capk_dp(a, 12), text);
    capk_button(c, l, s, p->key, p->ink, "LIST");
    capk_rect(c, b.x, b.y, b.w, b.h, p->bar);
    if (!button(a, 0, 4).h) return;
    capk_button(c, button(a, 0, 4), s, cr->mark ? p->accent : p->key, cr->mark ? p->on_accent : p->ink,
                "TODO");
    capk_button(c, button(a, 1, 4), s, p->key, p->ink, "COPY");
    capk_button(c, button(a, 2, 4), s, p->key, p->ink, "PASTE");
    capk_button(c, button(a, 3, 4), s, p->key, p->ink, "DELETE");
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    capk_clear(c, p->bg);
    if (kept.open < 0) draw_list(a, c, p);
    else draw_editor(a, c, p);
}

/* ------------------------------------------------------------------ input */

static void up_down(capk_app *a, int by)        /* the cursor to the row above or below */
{
    lay_out(a);
    int i = row_of(kept.cur), k = i + by;
    if (k < 0) move_to(a, 0);
    else if (k >= nrows) move_to(a, notes[kept.open].len);
    else move_to(a, at_x(&rows[k], (float)cursor_x(&rows[i])));
}

static int key(capk_app *a, const AInputEvent *e)
{
    int code = AKeyEvent_getKeyCode(e), action = AKeyEvent_getAction(e);
    int down = action == AKEY_EVENT_ACTION_DOWN;
    if (code == AKEYCODE_BACK) {                /* hides the keyboard, then closes the note */
        if (kept.open < 0) return 0;
        if (action == AKEY_EVENT_ACTION_UP) {
            if (a->keyboard_up) { capk_keyboard(a, 0, NULL); capk_redraw(a); }
            else close_note(a);
        }
        return 1;
    }
    if (!down || kept.open < 0) return 0;
    const note *n = &notes[kept.open];
    int start = line_start(n, kept.cur);
    switch (code) {
    case AKEYCODE_DEL: backspace(a); return 1;
    case AKEYCODE_FORWARD_DEL: delete_next(a); return 1;
    case AKEYCODE_ENTER: case AKEYCODE_NUMPAD_ENTER: enter(a); return 1;
    case AKEYCODE_DPAD_LEFT:                    /* from a todo's start, past its box */
        if (mark_at(n, start) && kept.cur == start + MARK) move_to(a, start - 1);
        else if (kept.cur) move_to(a, prev_char(n->text, kept.cur));
        return 1;
    case AKEYCODE_DPAD_RIGHT:
        if (kept.cur < n->len) move_to(a, next_char(n->text, kept.cur));
        return 1;
    case AKEYCODE_DPAD_UP: up_down(a, -1); return 1;
    case AKEYCODE_DPAD_DOWN: up_down(a, 1); return 1;
    case AKEYCODE_MOVE_HOME: move_to(a, start); return 1;
    case AKEYCODE_MOVE_END: move_to(a, line_end(n, kept.cur)); return 1;
    }
    int ch = capk_key_char(a, e);
    if (ch < 32) return 0;
    char u[5] = { 0 };
    if (ch < 0x80) u[0] = (char)ch;
    else if (ch < 0x800) { u[0] = (char)(0xc0 | ch >> 6); u[1] = (char)(0x80 | (ch & 0x3f)); }
    else if (ch < 0x10000) {
        u[0] = (char)(0xe0 | ch >> 12); u[1] = (char)(0x80 | (ch >> 6 & 0x3f));
        u[2] = (char)(0x80 | (ch & 0x3f));
    } else {
        u[0] = (char)(0xf0 | ch >> 18); u[1] = (char)(0x80 | (ch >> 12 & 0x3f));
        u[2] = (char)(0x80 | (ch >> 6 & 0x3f)); u[3] = (char)(0x80 | (ch & 0x3f));
    }
    type(a, u);
    return 1;
}

static void tap_list(capk_app *a, float y)
{
    int i = (int)((y - view(a).y + kept.list_y) / row_h(a));
    if (i >= 0 && i < nnotes) open_note(a, i);
}

static void tap_page(capk_app *a, float x, float y)     /* ticks a box, or places the cursor */
{
    lay_out(a);
    for (int i = 0; i < nrows; i++)
        if (rows[i].mark && rows[i].first && capk_inside(tick_box(a, &rows[i]), x, y)) {
            tick(a, rows[i].from);
            return;
        }
    capk_box g = page(a);
    float py = y - g.y + kept.edit_y;
    int i = nrows - 1;
    while (i > 0 && py < rows[i].y - (rows[i].mark && rows[i].first ? capk_dp(a, 7) : 0)) i--;
    move_to(a, py >= rows_h ? notes[kept.open].len : at_x(&rows[i], x - g.x));    /* below: the end */
    if (!a->keyboard_up) capk_keyboard(a, 1, on_text);
}

static void press_list(capk_app *a, float x, float y)
{
    if (capk_inside(button(a, 0, 2), x, y)) new_note(a, NEW_NOTE);
    else if (capk_inside(button(a, 1, 2), x, y)) new_note(a, NEW_LIST);
    else if (capk_inside(undo_box(a), x, y)) undo(a);
}

static void press_editor(capk_app *a, float x, float y)
{
    const char *copied = notes[kept.open].text;         /* with its title, if it has one */
    if (capk_inside(list_box(a), x, y)) close_note(a);
    else if (capk_inside(button(a, 0, 4), x, y)) toggle_todo(a);
    else if (capk_inside(button(a, 1, 4), x, y))
        capk_toast(a, capk_clipboard_set(a, copied + (*copied == '\n')) ? "Copying failed" : "Note copied");
    else if (capk_inside(button(a, 2, 4), x, y)) paste(a);
    else if (capk_inside(button(a, 3, 4), x, y)) delete_note(a);
}

/* buttons act when touched; in the view a drag scrolls, and a tap acts when it ends */
int app_input(capk_app *a, const AInputEvent *e)
{
    static int on, moved;
    static float start_y, last_y;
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
        if (capk_inside(theme_box(a), x, y)) capk_set_theme(a, a->theme + 1);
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
