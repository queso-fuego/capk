/*
 * capk runtime: a tiny pure-C layer over NativeActivity.
 *
 * No android_native_app_glue, no threads: everything runs on the activity's
 * main thread, driven by its ALooper. The app provides three functions:
 *
 *   void app_init(capk_app *a);                       at each onCreate (and see capk_wake_at)
 *   void app_draw(capk_app *a, capk_canvas *c);       when a redraw is needed
 *   int  app_input(capk_app *a, const AInputEvent *e) return 1 if handled
 *
 * and calls capk_redraw(a) whenever it wants another frame, or
 * capk_animate(a, 1) to have app_draw called on every display vsync
 * (a->frame_ns / a->dt then give the frame time).
 */
#ifndef CAPK_H
#define CAPK_H

#include <stddef.h>
#include <stdint.h>
#include <android/configuration.h>
#include <android/native_activity.h>
#include <android/input.h>
#include <android/log.h>
#include <android/sensor.h>

#define CAPK_TAG "capk"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, CAPK_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, CAPK_TAG, __VA_ARGS__)

/* Pixels are RGBX_8888: in memory R,G,B,X -> little-endian uint32 0xXXBBGGRR */
#define RGB(r, g, b) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | 0xff000000u)

/* a value that one thread sets and another reads, such as the audio thread */
#define PUT(p, v) __atomic_store_n(p, v, __ATOMIC_RELEASE)
#define GET(p) __atomic_load_n(p, __ATOMIC_ACQUIRE)

typedef struct {
    uint32_t *px;
    int w, h, stride;        /* stride in pixels */
} capk_canvas;

typedef struct capk_app {
    ANativeActivity *activity;
    ANativeWindow *window;
    AInputQueue *input;
    int width, height;
    int resumed, focused;
    int dpi;                 /* screen density (160 = 1dp per px) */
    /* the configuration as it is now: orientation, size in dp, locale, dark mode... (see
       <android/configuration.h>). Read-only; the runtime updates it when the configuration
       changes. Not activity->assetManager's: that one keeps the configuration of the start. */
    AConfiguration *config;
    /* Android 15+ draws apps edge-to-edge, under the status and navigation bars and the
       camera cutout: keep content this many pixels from each edge. The system's own
       insets (runtime/jni.c), updated when the window changes; 48dp top and bottom until
       they are known. */
    int safe_top, safe_bottom, safe_left, safe_right;
    /* the on-screen keyboard (capk_keyboard): up from a show until a hide, or until the user
       closes it (BACK or the keyboard's own button, which the app does not see as keys).
       keyboard_height is how far up from the bottom it covers the window, 0 while hidden. */
    int keyboard_up, keyboard_height;
    /* light or dark (see capk_set_theme): draw dark while dark is 1 */
    int dark;
    int theme;               /* the app's override: CAPK_AUTO (the system's), LIGHT or DARK */
    /* animation (see capk_animate) */
    int animating;
    int64_t frame_ns;        /* CLOCK_MONOTONIC time of the frame being drawn */
    float dt;                /* seconds since the previous animated frame, capped at 0.1 */
    void *user;              /* free for the app */
} capk_app;

void capk_redraw(capk_app *a);

/* light and dark (runtime/capk.c). a->dark says how to draw: it follows the system's dark mode
   setting, unless a->theme, the app's override, is CAPK_LIGHT or CAPK_DARK. capk_set_theme
   changes the override, keeps it in the file "capk.theme" and redraws. The runtime gives the
   status and navigation bars dark icons over a light theme and light icons over a dark one,
   and redraws when the system's setting changes. A button that goes AUTO, LIGHT, DARK:
   capk_theme_button (runtime/ui.c) draws it, and on a tap call capk_set_theme(a, a->theme + 1). */
enum { CAPK_AUTO, CAPK_LIGHT, CAPK_DARK };
void        capk_set_theme(capk_app *a, int theme);   /* past DARK: AUTO again */
/* on=1: call app_draw once per vsync (via AChoreographer) while resumed with a window.
   on=0: back to on-demand drawing. Safe to call from app_draw. */
void capk_animate(capk_app *a, int on);

/* threads, timers and the clock (runtime/loop.c). Drawing, input and every callback run on the
   main thread, so what takes longer than a frame belongs on another one.
   capk_thread: work(data) on a thread of its own, then done(data) on the main thread, so what
   data points to is handed over, with no lock needed. -1: no thread, and neither is called.
   capk_post: fn(data) on the main thread, in the order posted: for work to hand over results as
   they come, before done. Any thread may call it, once the main thread has called either. -1: fn
   is not called. */
typedef void capk_call(void *data);
int  capk_thread(capk_call *work, capk_call *done, void *data);
int  capk_post(capk_call *fn, void *data);
/* fn(data) on the main thread once, ms milliseconds from now; t->on until then. Starting it again
   starts over. A timer is all 0 at first, stays where it is in memory, and can be used again and
   again; capk_timer_free before its memory goes. Main thread only. -1: it will not fire. */
typedef struct { int made, fd, on; capk_call *fn; void *data; } capk_timer;
int  capk_timer_start(capk_timer *t, int ms, capk_call *fn, void *data);
void capk_timer_stop(capk_timer *t);
void capk_timer_free(capk_timer *t);
int64_t capk_now_ns(void);              /* CLOCK_MONOTONIC in nanoseconds, as frame_ns; on any thread */
int64_t capk_boot_ns(void);             /* CLOCK_BOOTTIME, which counts on while the phone sleeps */

/* drawing helpers */
void capk_clear(capk_canvas *c, uint32_t color);
void capk_rect(capk_canvas *c, int x, int y, int w, int h, uint32_t color);
void capk_circle(capk_canvas *c, int cx, int cy, int r, uint32_t color);
void capk_line(capk_canvas *c, int x0, int y0, int x1, int y1, int thick, uint32_t color);
/* 5x7 bitmap font, scaled: each character is 5x7 font pixels in a 6-pixel-wide cell. s is
   UTF-8; the font has printable ASCII, lowercase drawn as capitals, and draws anything else
   as a hollow box. Returns the width drawn (6 * scale per character). */
int  capk_text(capk_canvas *c, int x, int y, int scale, uint32_t color, const char *s);
int  capk_text_width(int scale, const char *s);     /* without the last cell's empty column */
/* the code point at *s, moving *s past it; a malformed sequence is U+FFFD */
unsigned capk_utf8_next(const char **s);
/* cp as UTF-8 into d, with no 0 after it; returns how many bytes: at most 4 */
int      capk_utf8_put(char *d, unsigned cp);
/* where the character starts that byte at of s is in. To cut s at n bytes at most:
   s[capk_utf8_start(s, n)] = 0. The character before at: capk_utf8_start(s, at - 1). */
size_t   capk_utf8_start(const char *s, size_t at);
/* the next place at or after byte from where find is in text, and in *len how many bytes of text it
   takes; -1: none. Upper and lower case are the same (Latin, Greek, Cyrillic), as are letters with
   and without accents, curly and straight quotes, the dashes, and a line's end and a space. */
int      capk_find(const char *text, int from, const char *find, int *len);
/* The same for what a person sees as one character (runtime/emoji.c), which can be several code
   points: a letter and the accents after it, a flag, an emoji of several with joiners between them.
   A cursor goes from one to the next, and a string is best cut between two. capk_char_next is where
   the one at at ends, and capk_char_start where the one that byte at is in starts. */
size_t   capk_char_next(const char *s, size_t at);
size_t   capk_char_start(const char *s, size_t at);
/* 1 if a line may end before the character at at, though there is no space: in Chinese, Japanese and
   Korean, but not before a full stop or after an opening bracket */
int      capk_char_breaks(const char *s, size_t at);

/* UI helpers (runtime/ui.c): work out boxes from the screen size when drawing, and again to
   hit-test a touch with capk_inside; nothing is kept between calls. */
typedef struct { int x, y, w, h; } capk_box;
int      capk_dp(const capk_app *a, float dp);   /* dp -> pixels, rounded; at least 1 if dp > 0 */
int      capk_inside(capk_box b, float x, float y);
/* the i-th of n equal cells across row, gap pixels apart; together they fill the row */
capk_box capk_cell(capk_box row, int i, int n, int gap);
capk_box capk_inset(capk_box b, int d);         /* d pixels smaller on every side */
capk_box capk_cross(capk_box a, capk_box b);    /* what both have; w or h is 0 if nothing */
/* where a w x h picture goes in b, centered: as big as fits, or (fill) so that none of b is left */
capk_box capk_fit(capk_box b, int w, int h, int fill);
/* the screen inside the system bars and the camera cutout (a->safe_*): where buttons and text
   can go. capk_inset(capk_safe(a), m) adds a margin. */
capk_box capk_safe(const capk_app *a);
int      capk_bottom(const capk_app *a);        /* the y where that ends, or the on-screen keyboard starts */
void     capk_text_center(capk_canvas *c, capk_box b, int scale, uint32_t color, const char *s);
/* text at the top right of b */
void     capk_text_right(capk_canvas *c, capk_box b, int scale, uint32_t color, const char *s);
/* the largest scale from max down to min at which s is at most w pixels wide (min if none) */
int      capk_text_fit(int max, int min, int w, const char *s);
/* a filled box with its label centered */
void     capk_button(capk_canvas *c, capk_box b, int scale, uint32_t bg, uint32_t fg,
                     const char *label);
/* the same, with the label smaller if it would not fit */
void     capk_button_fit(capk_canvas *c, const capk_app *a, capk_box b, int scale, uint32_t bg,
                         uint32_t fg, const char *label);
/* the theme button (see capk_set_theme): a half-filled circle and AUTO, LIGHT or DARK, its
   label for tests too. At scale it needs CAPK_THEME_W * scale pixels across; in a narrower box
   it draws smaller. */
#define CAPK_THEME_W 43
void     capk_theme_button(capk_canvas *c, const capk_app *a, capk_box b, int scale, uint32_t bg,
                           uint32_t fg);
/* its box at the right of a top bar h pixels high: right from the screen's edge, inset from the
   bar's top and bottom */
capk_box capk_theme_box(const capk_app *a, int scale, int h, int right, int inset);
const char *capk_theme_name(const capk_app *a);       /* "AUTO", "LIGHT" or "DARK" */
/* UTF-8 text inside b, wrapped at spaces (a word wider than b breaks anywhere), CAPK_LINE font
   pixels from line to line; '\n' starts a new line. Stops at the bottom of b and returns
   where it stopped (the terminating 0 if all of s fit). *cx, *cy (if not NULL) get the place
   for the next character, which may be past the right edge. c NULL: measure only. */
#define CAPK_LINE 10
const char *capk_text_wrap(capk_canvas *c, capk_box b, int scale, uint32_t color, const char *s,
                           int *cx, int *cy);

/* What a screen reader such as TalkBack finds (runtime/access.c). The runtime tells it by itself of what
   app_draw draws with capk_button, capk_edit_draw, capk_scroll_bar and the functions for text. The app
   names the rest with these, each time it draws, after the thing's background. In capk_access, what a tap
   does something on is a CAPK_BUTTON, a dial or a game's board a CAPK_PICTURE, and a CAPK_TEXT puts texts
   together, such as a value and its name. label is what is read out. It takes the place of the texts drawn
   in b; NULL: those are the label, as for a row of a list. A button's double tap is a tap in the middle of b,
   for app_input as any other.
   A slider is the bar b, on which a tap sets what it is for: at, 0 to 1, is how far along it is, and value
   says it in words, or is NULL: so many percent.
   capk_access_is says more of the one before it, a capk_button too: that it is a switch, on or off; the
   one chosen of several; that it does something else when held down; that it is to be read out when it
   changes; and say, if it is not NULL, is read out for a label that is a sign or cut short. What is on the
   screen is read row by row; CAPK_AFTER: this one right after the one before it, wherever the two are, as for
   the columns of a page. */
enum { CAPK_TEXT = 1, CAPK_BUTTON, CAPK_PICTURE, CAPK_FIELD, CAPK_LIST, CAPK_SLIDER };
enum { CAPK_ON = 16, CAPK_OFF = 32, CAPK_CHOSEN = 64, CAPK_HOLD = 128, CAPK_LIVE = 256, CAPK_AFTER = 512 };
void     capk_access(capk_canvas *c, capk_box b, int kind, const char *label);
void     capk_access_slider(capk_canvas *c, capk_box b, const char *label, float at, const char *value);
/* for a list that scrolls without capk_scroll_bar: view is where it is, at how far down it is, of most */
void     capk_access_list(capk_canvas *c, capk_box view, float at, float most);
void     capk_access_is(int what, const char *say);
/* 1 once a screen reader or the like has asked what is on the screen: for work that is only for these */
int      capk_access_on(void);
/* 1 while touches explore the screen for a screen reader: show no controls that go away again */
int      capk_access_touch(const capk_app *a);

/* A list that scrolls (runtime/scroll.c): a finger moves it, and a quick one leaves it moving for a
   while. y is how far down it is, in pixels, which the app keeps; the rest is in a capk_scroll,
   all 0 at first; capk_scroll_stop stops it.
   capk_scroll_input takes the motion events; view is where the list is (w 0: nothing to touch
   now), and a notch of a mouse's wheel moves it by so many pixels. It returns 1 for a tap: on
   what the app has at the event's place.
   capk_scroll_move, in app_draw before y is used, moves it on and keeps it in 0..most.
   capk_scroll_bar shows how far down it is, if the list, all pixels high, is higher than view. */
typedef struct { float fling, speed, y0, last; int64_t t; int on, moved; } capk_scroll;
int      capk_scroll_input(capk_app *a, capk_scroll *s, float *y, const AInputEvent *e, capk_box view,
                           int notch);
void     capk_scroll_move(capk_app *a, capk_scroll *s, float *y, int most);
void     capk_scroll_stop(capk_app *a, capk_scroll *s);
void     capk_scroll_bar(capk_canvas *c, const capk_app *a, float y, int all, capk_box view,
                         uint32_t color);

/* TrueType text (runtime/font.c), beside the 5x7 font, which stays the one for buttons and
   labels: for text to read, in lower case and with accents. capk reads the outlines
   (glyf, CFF) itself and draws them anti-aliased, with no hinting and no kerning; a variable font
   draws its default instance. A character the font lacks is drawn in another of the phone's fonts
   that has it (Chinese, Thai, arrows), as the system would; one that none has, as a box.
   Emoji are drawn in color, from the phone's own emoji font, in text of any of these fonts (and
   of NULL), each sequence of them as the one picture it stands for. No shaping otherwise: scripts
   that need it (Arabic, the Indic scripts) stay boxes.
   A font keeps a cache of the glyphs it drew, at each size.
   capk_font_system: the phone's font for a family ("sans-serif", "serif", "monospace"), as
   libandroid's font matcher picks it; NULL if that cannot be read. capk_font_file: a font file, mapped into memory (index: the font in a
   .ttc collection, else 0). capk_font_open: a font in memory, such as capk_asset's buffer,
   which the caller keeps until capk_font_free. All three return NULL for what is not a
   font capk can read. The other functions take NULL for the 5x7 font, at a scale that
   fits px.
   capk_font_system_style: the same in bold, italic or both. Where the phone has that style only
   inside a variable font, capk thickens or slants the regular outlines instead. */
typedef struct capk_font capk_font;
capk_font *capk_font_system(const char *family);
capk_font *capk_font_system_style(const char *family, int bold, int italic);
capk_font *capk_font_file(const char *path, int index);
capk_font *capk_font_open(const void *ttf, size_t size);
void       capk_font_free(capk_font *f);
/* px is the em size in pixels (capk_dp(a, 16) for 16dp text). x, y is the top left of the
   line, as for capk_text: the baseline is capk_font_ascent below y. color is drawn with
   anti-aliased edges, and its alpha is honored (premultiplied, like an image's). Returns the
   width drawn; c NULL measures only. Controls ('\n' included) draw nothing. */
int  capk_font_text(capk_canvas *c, capk_font *f, int x, int y, int px, uint32_t color,
                    const char *s);
int  capk_font_width(capk_font *f, int px, const char *s);
/* s up to its first newline, with "..." for the end of it if it is wider than w pixels */
int  capk_font_cut(capk_canvas *c, capk_font *f, int x, int y, int w, int px, uint32_t color,
                   const char *s);
/* how far one character moves the pen, in 1/64 pixel: capk_font_text draws a string's as their
   sum, rounded to a pixel for each. capk_font_step is for text: it takes the character at *s
   (capk_char_next), which ends by end, and moves *s past it. capk_font_advance is for a code point
   alone. They touch no cache, so any thread may call them. */
int  capk_font_step(const capk_font *f, int px, const char **s, const char *end);
int  capk_font_advance(const capk_font *f, int px, unsigned cp);
int  capk_font_has(const capk_font *f, unsigned cp);     /* 1 if it has that character itself */
int  capk_font_ascent(capk_font *f, int px);     /* top of the line to the baseline */
int  capk_font_line(capk_font *f, int px);       /* from one line to the next */
/* as capk_text_wrap, in a TrueType font: lines capk_font_line apart */
const char *capk_font_wrap(capk_canvas *c, capk_font *f, capk_box b, int px, uint32_t color,
                           const char *s, int *cx, int *cy);
/* where a line of the bytes from..end of s, at most w pixels wide, has to end: after a space, or
   anywhere in a word that is wider than that; end if all of it fits */
int  capk_font_break(capk_font *f, int px, int w, const char *s, int from, int end);

/* Text that the user edits (runtime/edit.c), on the on-screen keyboard or a hardware one: a tap
   places the cursor; a long press selects a word, or several as the finger moves on; handles
   then set both ends of the selection, and a menu by it cuts, copies, pastes and selects all.
   An app has one of these for each such text, sets the first fields, and calls capk_edit_input
   first in app_input, capk_edit_draw in app_draw and capk_edit_over at its end. Places in the
   text are bytes of UTF-8. Main thread only. */
typedef struct { int from, to, x, y, px; } capk_row;    /* bytes from..to of the text, at x, y, px high */
typedef struct {
    char *text;                         /* a string in an array of size bytes */
    size_t size;
    capk_font *font;                    /* what it is drawn in, as capk_font_text */
    int px;
    capk_box (*box)(capk_app *a);       /* where it is on the screen now; it scrolls in there */
    void (*changed)(capk_app *a);       /* the user changed the text (NULL: never mind) */
    void (*enter)(capk_app *a);         /* it is a single line, and enter calls this; NULL: lines, wrapped */
    int address;                        /* a web address: the keyboard corrects no words in it */

    /* the cursor, and the selection's other end: the same place if nothing is selected.
       Set them with capk_edit_select, or at the start. */
    int cur, sel;
    int follow;                         /* the next draw scrolls to the cursor */
    int menu;                           /* the menu is shown */

    /* only for an app with a layout of its own (NULL otherwise). It draws its text itself, with
       capk_edit_under before it, handles taps and backspace, and scrolls when follow is set. */
    void (*layout)(capk_app *a);        /* sets nrows to 0, calls capk_edit_row for each, sets x and y */
    /* the bytes from..to are to be replaced by s, typed ("\n" for enter) or pasted: the app does
       so as it sees fit, and sets cur, sel, and text if that moved */
    void (*replace)(capk_app *a, int from, int to, const char *s, int pasted);
    int (*mark)(int at);                /* how many bytes the line that starts at at begins with that the
                                           cursor is never in, as a todo's box */
    int x, y;                           /* where the rows' 0, 0 is on the screen */
    capk_row *rows;                     /* from top to bottom; a wrapped row's to is the next one's from */
    int nrows;
    /* edit.c's own */
    int cap, scroll_x, scroll_y, seen_h;
} capk_edit;
int  capk_edit_input(capk_app *a, capk_edit *e, const AInputEvent *ev);     /* 1: the app is to ignore ev */
/* the text in its box, with the cursor if that is not 0; accent is the cursor's color and the selection's */
void capk_edit_draw(capk_app *a, capk_canvas *c, capk_edit *e, uint32_t ink, uint32_t accent, int cursor);
/* the handles and the menu, over all else */
void capk_edit_over(capk_app *a, capk_canvas *c, const capk_edit *e, uint32_t accent);
void capk_edit_under(capk_app *a, capk_canvas *c, const capk_edit *e, uint32_t accent);   /* the selection */
void capk_edit_row(capk_edit *e, capk_row r);
void capk_edit_select(capk_app *a, capk_edit *e, int from, int to);         /* the cursor at to; from == to: just that */
void capk_edit_insert(capk_app *a, capk_edit *e, const char *s);            /* as typed, over the selection */
enum { CAPK_CUT, CAPK_COPY, CAPK_PASTE, CAPK_ALL };
void capk_edit_do(capk_app *a, capk_edit *e, int what);                     /* what the menu does */
int  capk_edit_at(capk_app *a, capk_edit *e, float x, float y);             /* the place in the text nearest to x, y */
capk_box capk_edit_place(const capk_edit *e, int at);       /* where the cursor is drawn at at: its w is 0 */

/* files (runtime/files.c). capk_asset reads the APK's assets/NAME (NAME given without
   "assets/"); capk_load reads NAME from the app's private data directory, or from anywhere
   if NAME is a full path ("/storage/emulated/0/..." needs a storage permission). Both return a
   malloc'd buffer with a 0 byte after the data (so text can be parsed in place), its size in
   *size if size is not NULL, or NULL if it is missing. capk_save writes NAME there
   atomically (a temporary file, synced, then renamed over it); 0 on success, -1 on error. */
void *capk_asset(capk_app *a, const char *name, size_t *size);
void *capk_load(capk_app *a, const char *name, size_t *size);
int   capk_save(capk_app *a, const char *name, const void *data, size_t size);
/* a struct saved with capk_save(a, name, &state, sizeof state), back into state: 1 if the file
   holds exactly size bytes, else 0 and state is left alone (no file, or a struct of another
   size, from another build). It cannot tell two layouts of the same size apart: start the
   struct with a number that changes with its layout, and check it. */
int   capk_load_into(capk_app *a, const char *name, void *state, size_t size);

/* images (runtime/image.c, Android's AImageDecoder): PNG, JPEG, WebP, GIF (the first frame;
   capk_anim below plays the rest), HEIF, BMP and whatever else the device decodes, from the encoded bytes: a file from
   capk_asset or capk_load, or an http body. The image is a canvas of its own, which the
   drawing helpers can draw on too. Its top byte is alpha, premultiplied (each color already
   scaled by it), and its colors are sRGB. A bigger image than max_w x max_h (0: no limit) is
   shrunk to fit, keeping its shape: the decoder does that better, and in less memory, than
   drawing it smaller. 0, or -1 (img->px NULL) if the bytes are not an image the device can
   decode. */
int  capk_image_decode(const void *data, size_t size, int max_w, int max_h, capk_canvas *img);
void capk_image_free(capk_canvas *img);               /* and img->px back to NULL */
/* what is drawn on c, as a PNG file: name as for capk_save. Its top byte is not looked at: the
   picture is not see-through. 0 or -1 */
int  capk_image_save(capk_app *a, const char *name, const capk_canvas *c);
/* gfx.c: img stretched over the box x, y, w, h (bilinear), blended over the canvas by its
   alpha. Only the part on the canvas is drawn, so a zoomed-in image costs what shows. Shrinking
   it to less than half its size skips pixels: decode it smaller instead. */
void capk_image_draw(capk_canvas *c, const capk_canvas *img, int x, int y, int w, int h);
/* An animated GIF or WebP, played; a still image works too, as a single frame.
   capk_anim_open decodes the first frame as capk_image_decode does, keeping a copy of the
   bytes for the rest: NULL if they do not decode. capk_anim_frame, from app_draw, gives the
   frame to show now, the next one once its time is up, and asks for a redraw when the one
   after is due: draw on demand, no capk_animate. While nothing draws (the app in the
   background) it waits, and goes on from there. It loops as often as the file says, mostly
   forever, then stays on the last frame. capk_anim_close stops it and frees it all. */
typedef struct capk_anim capk_anim;
capk_anim *capk_anim_open(capk_app *a, const void *data, size_t size, int max_w, int max_h);
const capk_canvas *capk_anim_frame(capk_anim *m);
int  capk_anim_animated(const capk_anim *m);         /* 1 if it has more than one frame */
void capk_anim_close(capk_anim *m);                   /* NULL is fine */

/* QR codes (runtime/qr.c), drawn; apps/scan reads them. capk_qr_make puts text, UTF-8, into the
   smallest code that holds it, with as much error correction as still fits: 0, or -1 if it is too
   long: 2953 bytes, more if it is all digits (7089) or capitals, digits and $%*+-./: (4296).
   capk_qr_draw draws it as large as whole pixels for its modules allow, in the middle of b,
   black on white whatever the theme, with the white margin that scanners need: returns where. */
typedef struct {
    int size;                /* modules on each side: 21, 25 ... 177, or 0: no code */
    uint8_t m[177 * 177];    /* size * size of them, row by row: 1 is dark */
} capk_qr;
int      capk_qr_make(capk_qr *q, const char *text);
capk_box capk_qr_draw(capk_canvas *c, const capk_qr *q, capk_box b);

/* the camera (runtime/camera.c, Android's camera2 NDK API). capk_camera_count lists the
   cameras, which needs no permission; capk_camera_facing says which way camera i looks.
   capk_camera_start(a, i, max_w, max_h) opens camera i for a live picture: frames no bigger
   than max_w x max_h either way round (the screen's size is plenty), in the shape of its
   photos, which are the largest it can take with frames of their shape. It needs
   <uses-permission android:name="android.permission.CAMERA"/>: without it, it asks and
   returns 0, and the camera opens when the activity resumes with it granted. The camera is
   closed while the app is paused, for other apps to use, and opened again on resume.
   capk_camera_frame gives the newest frame, NULL until the first: a canvas with alpha 255,
   already turned upright for the screen as it is now, and mirrored for a front camera, as a
   mirror would show it. Each frame asks for a redraw: draw it with capk_image_draw in
   app_draw. It is converted from the camera's YUV on a thread of its own, and stays valid
   until the next app_draw. Starting another camera replaces the first. */
enum { CAPK_FACING_FRONT, CAPK_FACING_BACK, CAPK_FACING_EXTERNAL };
enum {
    CAPK_CAMERA_OFF,         /* not started, or stopped */
    CAPK_CAMERA_WAITING,     /* for the CAMERA permission (capk_permission says if refused) */
    CAPK_CAMERA_ON,          /* open (paused: opens again on resume) */
    CAPK_CAMERA_BUSY,        /* another app has it; tried again at the next resume */
    CAPK_CAMERA_FAILED       /* no such camera, disabled by policy, or an error: Waydroid's
                                webcam fails, its camera HAL unable to fill the frames */
};
int  capk_camera_count(capk_app *a);
int  capk_camera_facing(capk_app *a, int i);       /* CAPK_FACING_*, or -1 */
int  capk_camera_start(capk_app *a, int i, int max_w, int max_h);   /* 1, 0 waiting, or -1 */
int  capk_camera_state(capk_app *a);
const capk_canvas *capk_camera_frame(capk_app *a);
/* A photo, at the size capk_camera_start chose, turned as the screen is now (not mirrored): fn gets
   the JPEG file on the main thread, valid until it returns, or NULL and 0 if it failed. One
   at a time: -1 if one is on its way or the camera is not on. To keep it, write it with open
   and write: an app can create images in shared storage's DCIM and Pictures directories
   ("/storage/emulated/0/DCIM/...") with no permission, and read them back. Then
   capk_media_scan, for the gallery to show it. */
typedef void capk_photo_fn(capk_app *a, void *user, const void *jpeg, size_t size);
int  capk_camera_photo(capk_app *a, capk_photo_fn *fn, void *user);
/* Films (runtime/film.c, mp4.c). capk_camera_video(a, 1), before capk_camera_start or while the camera is on,
   makes it a video camera: the frames then are 16:9, as the film will be, and there are no photos; with 0, all
   of it is as before. capk_camera_record starts a film once frames come: 1920x1080 pixels, or less if the
   camera has no such size, 30 a second in H.264, about 120 MB a minute, and with sound if the app holds
   RECORD_AUDIO, for which it has to ask before. It takes over two files, open for reading and writing and
   empty: the film, and its index, which is for the app's own directory (internalDataPath). -1 if it does not
   start: they are closed then.
   The film ends with capk_camera_record_stop, and also when the app is paused, when the camera is lost and
   when the phone is full. over(), on the main thread, says that it is written and closed, and the index can
   be deleted: bad is 0, 1 if its end is missing, or -1 if there is no film at all. capk_camera_record_ms is
   how long it is, or -1 if none is recorded: ask it now and then, as that also ends one that cannot go on.
   If the app was ended in the middle of a film, the two files are still there. capk_camera_rescue makes a
   film of them, on a thread of the app's; it closes them: 0, or -1 if there is nothing in it. */
typedef void capk_film_fn(capk_app *a, void *user, int bad);
void    capk_camera_video(capk_app *a, int on);
int     capk_camera_record(capk_app *a, int file, int index, capk_film_fn *over, void *user);
void    capk_camera_record_stop(capk_app *a);
int64_t capk_camera_record_ms(capk_app *a);
int     capk_camera_rescue(int file, int index);
void capk_camera_stop(capk_app *a);

/* state kept across a restart (runtime/capk.c). Android may stop an app in the background,
   process and all, and start it again when the user comes back, expecting it to look as it
   did; it also recreates the activity on some changes (dark mode, language). Put what should
   survive in one struct with no pointers in it, and call capk_keep(a, &state, sizeof state)
   from app_init: the runtime copies the struct out whenever Android saves the activity's
   state, and capk_keep copies it back in on a restart. It returns 1 if it did (the struct
   holds what was saved), or 0 if there was nothing to restore (a fresh start, or saved state
   of another size, from another build). Keep it small: Android holds it in memory and passes
   it between processes; more than 256 KiB is refused. Data that must outlive the app being
   closed for good belongs in a file (capk_save). */
int   capk_keep(capk_app *a, void *state, size_t size);

/* audio (runtime/audio.c): one AAudio output stream of interleaved float samples, low
   latency. It plays while the activity is resumed (stopped on pause, started again on
   resume; but see capk_media, below) and is reopened if the output device changes. fill() must write frames * channels
   samples; it runs on AAudio's real-time thread, not the main thread, so it must not block,
   allocate or log, and it should share state with the main thread through atomics only.
   rate is the stream's sample rate, which can change when the stream is reopened.
   capk_audio_start returns the sample rate, or -1 if no stream could be opened.
   capk_audio_stop closes the stream; it does not return until fill() has returned. */
typedef void capk_audio_fill(void *user, float *out, int frames, int channels, int rate);
int  capk_audio_start(capk_app *a, int channels, capk_audio_fill *fill, void *user);
void capk_audio_stop(capk_app *a);
/* For sound that nobody waits for, such as a song's: called with 1 before capk_audio_start, the
   stream is opened without low latency, with a delay of some 150 ms. fill() is then called far
   less often, for more frames at a time, and the processor can sleep in between. The same goes for
   capk_audio_record, which then uses the phone's usual input for recordings, not the one for live music:
   that evens out how loud a voice is. */
void capk_audio_relaxed(int on);
/* how long it takes until what fill() wrote last is heard, in ms; 0: not known (yet) */
int  capk_audio_latency(void);

/* recording: an AAudio input stream, the same way. take() gets frames * channels samples
   from the microphone, on AAudio's thread, with the same rules as fill(). It needs
   <uses-permission android:name="android.permission.RECORD_AUDIO"/>; capk_audio_record asks
   for it if the app does not hold it, and the stream opens when the activity resumes with it
   granted. capk_audio_record returns the sample rate, 0 while it waits for the permission,
   or -1 if no stream could be opened. Input and output can run at the same time. */
typedef void capk_audio_take(void *user, const float *in, int frames, int channels, int rate);
int  capk_audio_record(capk_app *a, int channels, capk_audio_take *take, void *user);
void capk_audio_record_stop(capk_app *a);
/* The microphone too is on only while the activity is resumed, but for this: it goes on in the background,
   with the screen off, and after Back closed the activity, as long as the notification n is shown. Call it
   again to change that, and with NULL when the recording is over. Start it while the app is on the screen,
   after capk_audio_record: 0, or -1 if Android says no.
   Needs RECORD := 1 in the app's Makefile, which adds the class capk.Record to the APK (tools/mkdex.c), and
   in the manifest the permissions RECORD_AUDIO, FOREGROUND_SERVICE, FOREGROUND_SERVICE_MICROPHONE and
   WAKE_LOCK (android.permission.*), android:hasCode="true" and, inside <application>,
   <service android:name="capk.Record" android:exported="false" android:foregroundServiceType="microphone"/>. */
typedef struct capk_notice capk_notice;                   /* below */
int  capk_record_background(capk_app *a, const capk_notice *n);

/* compressed sound (runtime/decode.c), read with Android's codecs: MP3, FLAC, Ogg Vorbis and
   Opus, AAC (M4A), WAV and whatever else the device decodes. It comes as floats, interleaved,
   at the rate and with the channels that were asked for, such as what capk_audio_start
   returned: resampled and mixed as needed. All of these may take a while: call them on a
   thread of the app's own (capk_thread), one at a time for each decoder, never from fill().
   capk_decode_open takes the file over and closes it, also when it fails (NULL).
   capk_decode_read returns how many frames it wrote: fewer than asked for only at the end,
   0 after it, -1 if the rest of the file cannot be decoded. capk_decode_seek goes to a place
   in the file, also after the end; -1 if it cannot. */
#define CAPK_DECODE_CHANNELS 8
typedef struct capk_decoder capk_decoder;
typedef struct {
    char codec[32];          /* "mpeg", "vorbis", "opus", "mp4a-latm"; "raw": WAV, and mostly FLAC too */
    int rate, channels;      /* the file's own */
    int kbps;                /* 0: not known */
    int64_t ms;              /* how long it is; 0: not known */
} capk_decode_info;
capk_decoder *capk_decode_open(int fd, int rate, int channels);
int  capk_decode_read(capk_decoder *d, float *out, int frames);
int  capk_decode_seek(capk_decoder *d, int64_t ms);
const capk_decode_info *capk_decode_about(const capk_decoder *d);
void capk_decode_close(capk_decoder *d);              /* NULL is fine */

/* sound written (runtime/encode.c, mp4.c), as AAC with 1 or 2 channels. capk_encode_open writes to fd, which it
   takes over, a stream that can be played at any time up to what was written last (an .aac file): a
   recording that is cut short is not lost. rate is what capk_audio_record returned, or another usual one;
   for a voice 64 to 96 kbps are plenty. NULL if that cannot be. capk_encode_write takes interleaved floats,
   capk_encode_close writes the rest: both 0, or -1 if something could not be written.
   capk_encode_m4a puts such a stream, from, into to, an M4A file, which can be sought in, and which more
   apps play. Both are closed. As with decoding, all of it takes a
   while: call it on a thread of the app's own, never from take(). */
typedef struct capk_encoder capk_encoder;
capk_encoder *capk_encode_open(int fd, int rate, int channels, int kbps);
int  capk_encode_write(capk_encoder *e, const float *in, int frames);
int  capk_encode_close(capk_encoder *e);
int  capk_encode_m4a(int from, int to);
/* Ask the phone's other players to pause (on 1), as a player does when it starts; 0 when it
   stops. 0, or -1 if Android says no, as it does during a call. (runtime/jni.c) */
int  capk_audio_focus(capk_app *a, int on);

/* Playing on in the background and with the screen off (runtime/jni.c, play.c). Call
   capk_media(a, 1, ms, fn) when the app starts to play, at ms in the song, and capk_media(a, 0,
   ms, fn) when it holds; again when it moves in the song. -1: it must not play now, as during a
   call. capk_audio_start's stream then goes on when the activity pauses, and also after Back
   closed it (a->activity is NULL then). The system shows a notification with buttons and a bar
   to seek in, and the song: tell it which with capk_media_song, when it changes. fn gets what is pressed there or on a headset. It is also told to hold (CAPK_PAUSE)
   when another player starts, when headphones are unplugged, and for a call, after which
   CAPK_PLAY follows; capk_audio_focus is not needed. The notification goes when it is held for
   ten minutes, swiped off the recents while held, or with capk_media_stop.
   Needs PLAY := 1 in the app's Makefile, which adds the classes capk.Play, capk.Keys and
   capk.Noisy to the APK (tools/mkdex.c), and in the manifest the permissions FOREGROUND_SERVICE,
   FOREGROUND_SERVICE_MEDIA_PLAYBACK and WAKE_LOCK (android.permission.*), android:hasCode="true"
   and, inside <application>,
   <service android:name="capk.Play" android:exported="false"
            android:foregroundServiceType="mediaPlayback"/>. */
enum {
    CAPK_PLAY, CAPK_PAUSE, CAPK_NEXT, CAPK_PREVIOUS,
    CAPK_SEEK,               /* to arg ms */
    CAPK_QUIET               /* arg 1: something short is said over it, such as directions; 0: it is over */
};
typedef void capk_media_fn(capk_app *a, int what, int64_t arg);
typedef struct {
    const char *title, *artist, *album;     /* NULL: not known */
    int64_t length;                         /* ms; 0: not known */
    const capk_canvas *cover;               /* NULL: none */
    const capk_canvas *icon;                /* for the status bar, as in capk_notice */
} capk_song;
int  capk_media(capk_app *a, int playing, int64_t ms, capk_media_fn *fn);
void capk_media_song(capk_app *a, const capk_song *s);       /* the one capk_media is about */
void capk_media_stop(capk_app *a);

/* sensors (runtime/sensor.c): fn gets every event of sensor TYPE (ASENSOR_TYPE_*, see
   <android/sensor.h>; e.g. e->u.vector.x), about every period_us microseconds, on the main
   thread, while the activity is resumed: the sensor is off while paused. capk_sensor_start
   returns 0, or -1 if the device has no such sensor (Waydroid has none). Starting the same
   type again replaces its callback and rate. */
typedef void capk_sensor_fn(capk_app *a, const ASensorEvent *e);
int  capk_sensor_start(capk_app *a, int type, int period_us, capk_sensor_fn *fn);
void capk_sensor_stop(capk_app *a, int type);

/* Where the phone is, by GPS (runtime/jni.c, location.c). fn gets the place about every period_ms
   milliseconds on the main thread, and NULL when only capk_location_status has changed. As a sensor, the
   GPS is on only while the activity is resumed, and while the user allows it: ask for
   "android.permission.ACCESS_FINE_LOCATION" with capk_permission, and the places come once it is given.
   The first one takes seconds to minutes, under an open sky. -1: the phone has no GPS.
   capk_location_background(a, n) keeps it on in the background and with the screen off, also after Back
   closed the app (a->activity is NULL then), until it is called with n NULL. Android shows the notice n
   for as long; call it again to change that. Start it while the app is on the screen: 0, or -1 if
   Android says no.
   Needs LOCATION := 1 in the app's Makefile, which adds the classes capk.Place, capk.Sky and
   capk.Follow to the APK (tools/mkdex.c), and in the manifest the permissions ACCESS_FINE_LOCATION,
   ACCESS_COARSE_LOCATION, FOREGROUND_SERVICE, FOREGROUND_SERVICE_LOCATION and WAKE_LOCK
   (android.permission.*), android:hasCode="true" and, inside <application>,
   <service android:name="capk.Follow" android:exported="false" android:foregroundServiceType="location"/>. */
typedef struct {
    double lat, lon;         /* degrees (WGS 84) */
    int64_t ms;              /* when it was there: UTC, in ms since 1970 */
    int64_t ns;              /* and by CLOCK_BOOTTIME */
    /* each of these is NAN if it is not known */
    float accuracy;          /* m: with a chance of 2 in 3 it is at most so far off */
    float altitude;          /* m above the sea; before Android 14 above the ellipsoid, up to 100 m off that */
    float speed, bearing;    /* m/s; degrees from true north, clockwise, of the way it moves */
} capk_place;
typedef void capk_location_fn(capk_app *a, const capk_place *p);
int  capk_location_start(capk_app *a, int period_ms, capk_location_fn *fn);
void capk_location_stop(capk_app *a);
int  capk_location_background(capk_app *a, const capk_notice *n);
/* 1 if the GPS is on for the app, 0 if the user switched the phone's location off, -1 if it is not
   started, paused or not allowed; and how many satellites it hears, and works the place out from */
int  capk_location_status(int *seen, int *used);
/* Just once, and only about where: by the Wi-Fi and the cells around, or whatever the phone has that is
   quickest. fn gets the place, some km exact, or NULL if none came in 30 s. It takes "android.permission.
   ACCESS_COARSE_LOCATION" alone, granted before, and LOCATION := once in the Makefile (or 1). -1: not
   allowed, or the phone's location is switched off; fn is not called then. */
int  capk_location_once(capk_app *a, capk_location_fn *fn);

/* Bluetooth LE: what is near, and what it says (runtime/jni.c, ble.c). Main thread only.
   capk_ble_scan: fn gets each advertisement, of which a device sends up to ten a second, and before these
   the devices that are paired with the phone, which may be silent. NULL: capk_ble_status has changed. As a
   sensor, it scans only while the activity is resumed, nothing is connected, Bluetooth is on and the user
   allows it: ask for "android.permission.BLUETOOTH_SCAN" with capk_permission, which asks for
   BLUETOOTH_CONNECT too, as one question. -1: the phone has no Bluetooth LE.
   Needs BLE := 1 in the app's Makefile, which adds the classes capk.Near, capk.Link and capk.Radio to the
   APK (tools/mkdex.c), and in the manifest android:hasCode="true" and the permissions BLUETOOTH_CONNECT and
   BLUETOOTH_SCAN, this one with android:usesPermissionFlags="neverForLocation": then Android asks nothing
   about the location, and leaves out the beacons that would give it away. */
typedef struct {
    char address[18];           /* "AA:BB:CC:DD:EE:FF". Phones and watches change theirs every few minutes */
    char name[64];              /* a paired one's; else "": it is in the data, if it has one */
    int paired;                 /* one of those that come first: none of the below is known */
    int connectable;
    int rssi;                   /* how strong it is, in dBm: -40 is very close, -100 barely there */
    const uint8_t *data;        /* the advertisement and the scan response: length, type, data, length ... */
    int size;
} capk_ble_device;
typedef void capk_ble_scan_fn(capk_app *a, const capk_ble_device *d);
int  capk_ble_scan(capk_app *a, capk_ble_scan_fn *fn);
void capk_ble_scan_stop(capk_app *a);
/* 1: it scans; 0: Bluetooth is off; -1: not started, paused, connected or not allowed; -2: Android failed */
int  capk_ble_status(void);
int  capk_ble_turn_on(capk_app *a);     /* Android asks the user to switch Bluetooth on; -1: it cannot */

/* One device at a time can be connected. Then it tells what values it has, each with an id and in a
   service, both UUIDs: "00002a19-0000-1000-8000-00805f9b34fb" is the battery's 0x2a19. They are read, or
   listened to, one after the other, and each comes to fn. Android itself asks the user to pair the two when
   the device insists on it. The connection ends when the app is no longer on the screen. */
enum { CAPK_BLE_READ = 2, CAPK_BLE_WRITE = 4 | 8, CAPK_BLE_LISTEN = 16 | 32 };
typedef struct { char service[37], id[37]; int can; } capk_ble_value;     /* can: any of the bits above */
enum {
    CAPK_BLE_OPEN,              /* connected, and the values are known: capk_ble_value_at */
    CAPK_BLE_DATA,              /* the value: read, or told because it is listened to */
    CAPK_BLE_FAILED,            /* it could not be read or listened to, for status */
    CAPK_BLE_CLOSED,            /* the connection is over, or did not come about, for status. The last event */
};
/* status is Android's: 5 or 15: not paired, 8: out of reach, 19: the device hung up, 133 or 147: no answer
   for 30 s; -1: not even tried */
typedef struct { int what, value, status, size; const uint8_t *data; } capk_ble_event;    /* value: its number */
typedef void capk_ble_fn(capk_app *a, const capk_ble_event *e);
int  capk_ble_connect(capk_app *a, const char *address, capk_ble_fn *fn);     /* 0, or -1 */
void capk_ble_disconnect(capk_app *a);                                        /* without an event */
const capk_ble_value *capk_ble_value_at(int i);                               /* NULL after the last */
int  capk_ble_read(capk_app *a, int i);
int  capk_ble_listen(capk_app *a, int i, int on);

/* Java-only features, through JNI (runtime/jni.c). Main thread only, which is where every
   capk callback runs. Failures are logged, with the Java exception's stack trace. */
void  capk_toast(capk_app *a, const char *text);       /* a short message near the bottom */
/* buzz for ms milliseconds; needs <uses-permission android:name="android.permission.VIBRATE"/>
   in the manifest. 0 or -1 */
int   capk_vibrate(capk_app *a, int ms);
int   capk_clipboard_set(capk_app *a, const char *utf8);       /* 0 or -1 */
char *capk_clipboard_get(capk_app *a);       /* malloc'd UTF-8, or NULL if empty or failed */
/* show a web page (or any URI) in the app that handles it: 0, or -1 if none does */
int   capk_open_url(capk_app *a, const char *url);
/* tell the media store that a file in shared storage is new or changed, so the gallery and
   other apps' pickers show it: a file an app writes there itself stays out of them until it
   is scanned. 0, or -1 if the request failed; the scan itself runs later. */
int   capk_media_scan(capk_app *a, const char *path);
/* the Unicode character a key event types (shift and the keyboard's layout applied), or 0 */
int   capk_key_char(capk_app *a, const AInputEvent *e);
/* Show or hide the on-screen keyboard. It types into the text of e (capk_edit, above), which must
   stay where it is in memory: it sees the line that the cursor is in, so it can suggest and
   correct words. Backspace at the start of a line, and a hardware keyboard's keys, come to
   app_input as key events. With e NULL every key comes as a key event, but keyboards then type
   only what has a key code (no é, no emoji). */
void  capk_keyboard(capk_app *a, int show, capk_edit *e);
/* replace the bytes from..to of text, a string in an array of size bytes, by utf8: the new
   length, or -1 if it does not fit */
int   capk_splice(char *text, size_t size, int from, int to, const char *utf8);

/* 1 if the app holds permission `name` ("android.permission.POST_NOTIFICATIONS"). If not and
   ask is set, Android asks the user; the answer is not reported, so check again later (at the
   next resume, say). The permission must be in the manifest too. With ACCESS_FINE_LOCATION, have
   ACCESS_COARSE_LOCATION in the manifest as well: the user is asked which of the two. Before Android 13,
   READ_MEDIA_IMAGES, _VIDEO and _AUDIO are all READ_EXTERNAL_STORAGE: ask for the new one, and
   have both in the manifest. */
int   capk_permission(capk_app *a, const char *name, int ask);

/* A notification, which the system draws, so it stays right while the app is frozen in the
   background. With alert it rings (the alarm sound, again and again until seen), vibrates and
   pops up, and on the lock screen opens the app; otherwise it is quiet, stays until cancelled,
   shows on the lock screen too, and on Android 16+ asks to be a status bar chip (with POST_PROMOTED_NOTIFICATIONS in the
   manifest). Tapping it opens the app. Android 13+ shows it only with POST_NOTIFICATIONS
   granted (capk_permission). id: one notification per id, posting again replaces it. Works
   also once the activity is gone, if the app made any JNI call while it had one. */
struct capk_notice {
    const char *title, *text;   /* text may be NULL */
    int64_t clock;              /* a CLOCK_BOOTTIME time (ns): the system shows a clock counting
                                   up from it, or with countdown down to it; 0 for none */
    int countdown;
    int alert;
    int timeout;                /* seconds after which it goes away by itself; 0: it stays */
    const capk_canvas *icon;    /* the status bar icon: only its alpha counts, so draw it in
                                   RGB(255, 255, 255) on 0; NULL: the launcher icon */
};
int   capk_notify(capk_app *a, int id, const capk_notice *n);
void  capk_notify_cancel(capk_app *a, int id);
/* For other work than sound or places: the app goes on in the background, after Back too (a->activity is NULL
   then), as long as the notification n is shown, and Android neither freezes it nor ends it for its memory,
   unless there is hardly any left. With awake the processor stays on while the screen is off, which costs battery;
   without, all waits while the phone sleeps. Call it again to change either, and with n NULL when the work is
   done. Start it while the app is on the screen, or in capk_on_lifecycle's fn as it leaves it: 0, or -1 if
   Android says no. Without the permission POST_NOTIFICATIONS it works, but the notification does not show.
   Needs STAY := 1 in the app's Makefile, which adds the class capk.Stay to the APK (tools/mkdex.c), and in the
   manifest the permissions FOREGROUND_SERVICE, FOREGROUND_SERVICE_SPECIAL_USE, POST_NOTIFICATIONS and
   WAKE_LOCK (android.permission.*), android:hasCode="true" and, inside <application>,
   <service android:name="capk.Stay" android:exported="false" android:foregroundServiceType="specialUse"/>. */
int   capk_background(capk_app *a, const capk_notice *n, int awake);

/* Android freezes an app soon after it leaves the screen, and then its looper and timerfds
   wait. capk_wake_at(a, when) thaws it at `when` (CLOCK_BOOTTIME, ns) with an alarm, so a
   timerfd due then runs on time; 0 cancels. If Android killed the process meanwhile (the app
   swiped off the recents, say), the alarm starts a new one, and app_init runs in it with
   a->activity NULL: load the state, see what is due, capk_notify. Opened after that, the app
   gets app_init again, now with its activity. A force stop cancels the alarm until the app is
   next opened. So does a reboot, unless the receiver also gets BOOT_COMPLETED, as in
   apps/timer's manifest: then app_init runs after the reboot, as above, and can set it again.
   Needs WAKE := 1 in the app's Makefile, which adds the class capk.Wake to the APK
   (tools/mkdex.c), and in the manifest
   <uses-permission android:name="android.permission.USE_EXACT_ALARM"/> (else the alarm can be
   minutes late), android:hasCode="true" and, inside <application>,
   <receiver android:name="capk.Wake" android:exported="false"/>. */
int   capk_wake_at(capk_app *a, int64_t when);

/* Work that has to be done every so often, also when the app is closed, as for a widget that shows news.
   capk_job(a, minutes, fn), in app_init: Android calls fn about every so many minutes (15 at the least) when
   there is a network, also after a reboot. It chooses the time, and does it less often in an app that is hardly
   used. The app may be on the screen, or closed, and app_init may have run just for this, with a->activity NULL,
   as with capk_wake_at. The app is not frozen until fn, or what it started, calls capk_job_done, for some
   minutes at most. minutes 0: no more; fn is still called if one runs already. 0, or -1.
   Needs JOB := 1 in the app's Makefile, which adds the class capk.Job to the APK, and in the manifest
   <uses-permission android:name="android.permission.RECEIVE_BOOT_COMPLETED"/>, the same with
   ACCESS_NETWORK_STATE, android:hasCode="true" and, inside <application>, <service android:name="capk.Job" android:exported="false"
   android:permission="android.permission.BIND_JOB_SERVICE"/>. */
int   capk_job(capk_app *a, int minutes, void (*fn)(capk_app *a));
void  capk_job_done(capk_app *a);

/* A widget for the home screen (runtime/widget.c, jni.c), drawn on a canvas as the app is. Call
   capk_widget in app_init. draw(a, c) draws it, c being the size that the user gave it: a->dpi and
   a->dark are right for it, but not a->width, a->safe_* or capk_safe. With the theme AUTO it is drawn
   light and dark, and the launcher shows the one that the system's setting asks for. The launcher
   rounds its corners. A tap on it opens the app, but for the places that draw names with
   capk_widget_tap: a tap on one calls tap(a, what) instead, and then draw; label is what a screen
   reader says for it. The app stays closed then, and app_init may have run just for this, with
   a->activity NULL, as with capk_wake_at: keep in files what the widget shows.
   capk_widget_update draws it again, when what it shows has changed; while the app is on the screen
   that waits until it leaves it. draw and tap run on the main thread.
   Needs WIDGET := 1 in the app's Makefile, which adds the class capk.Widget and a layout to the APK,
   and in the manifest android:hasCode="true" and, inside <application>, the receiver of
   apps/notes/AndroidManifest.xml. The app's widget.xml, if it has one, says how large it can be;
   mk/widget.xml is used without it. */
void  capk_widget(capk_app *a, void (*draw)(capk_app *a, capk_canvas *c), void (*tap)(capk_app *a, int what));
void  capk_widget_tap(capk_box b, int what, const char *label);       /* in draw; at most 32 */
void  capk_widget_update(capk_app *a);
/* how many of them the user has on the home screen */
int   capk_widget_count(capk_app *a);
/* ask the user to put one there, in a dialog of the launcher's: 0, or -1 if it cannot */
int   capk_widget_pin(capk_app *a);

/* show the activity over the lock screen, turning the screen on (on 1), or not (0) */
int   capk_lock_screen(capk_app *a, int show);

/* hide the system's bars (on 1), as for a video: a swipe from the edge shows them for a while.
   a->safe_* go on leaving room for them, so that what is drawn over it does not move. */
int   capk_fullscreen(capk_app *a, int on);
/* keep the activity upright or lying down, however the phone is held, or (0) as the phone has it */
enum { CAPK_AS_HELD, CAPK_UPRIGHT, CAPK_LYING };
int   capk_orientation(capk_app *a, int how);
/* how far the screen is turned from the way the device is made to be held, in degrees: 0, 90 (a phone
   lying on its left side: its right edge is up), 180 or 270; -1 if unknown. A sensor's x and y stay
   the device's own, so this says where they are on the screen. Turning a phone from one side straight
   to the other changes neither the size nor the configuration: ask again now and then. */
int   capk_rotation(capk_app *a);

/* HTTP (runtime/net.c): capk_http_get fetches an http:// or https:// URL on a worker thread,
   and calls fn on the main thread with the response, which is valid until fn returns. https
   goes through Android's own TLS (Java's SSLSocket, by JNI): the certificate must chain to a
   CA the system trusts and be for the host, or the request fails with an error. Returns 0, or -1 if it
   could not start (fn is then not called); a bad URL or a failed request still calls fn, with status 0 and an error. The app needs
   <uses-permission android:name="android.permission.INTERNET"/>. Redirects are not followed:
   look at the Location header. */
typedef struct {
    const char *url;
    int status;              /* 200, 404, ...; 0 if there was no response */
    const char *error;       /* why there was no response, or NULL */
    const char *headers;     /* the status line and the header lines, "\r\n" between them */
    const char *body;        /* 0-terminated, though it may also contain 0 bytes: see size */
    size_t size;
    int ms;                  /* from the request to the end of the response */
    const char *tls;         /* https: the protocol and cipher, "TLSv1.3 TLS_AES_..."; else NULL */
} capk_http_response;
typedef void capk_http_fn(capk_app *a, void *user, const capk_http_response *r);
int capk_http_get(capk_app *a, const char *url, capk_http_fn *fn, void *user);
/* The same with something sent: POST, PUT, DELETE and so on. All that q points to is copied before it returns.
       capk_http_send(a, url, &(capk_http_request){ .type = "application/json", .body = s, .size = strlen(s) }, fn, NULL);
       capk_http_field f[] = { { .name = "title", .value = "Lake" }, { .name = "photo", .value = "lake.jpg", .file = d, .size = n } };
       capk_http_send(a, url, &(capk_http_request){ .fields = f, .nfields = 2 }, fn, NULL);
   Send passwords and tokens to https only, and in the headers or the body, not in the URL. When a status of
   301, 302 or 303 answers a POST, it was done, and Location is the page to get next (with capk_http_get). If the
   connection fails, the server may have done it all the same: sending again can do it twice. */
typedef struct {
    const char *name, *value;    /* a file's value is its name */
    const void *file;            /* its bytes (size of them); NULL: a text, all of it in value */
    size_t size;
    const char *type;            /* the file's; NULL: application/octet-stream */
} capk_http_field;
typedef struct {
    const char *method;          /* NULL: POST with a body or fields, or else GET */
    const char *headers;         /* more of them, "Authorization: Bearer ...\nX-Name: value", or NULL. Host and
                                    Content-Length are not to be among them; one that capk sends too replaces it */
    const char *type;            /* the body's Content-Type, or NULL */
    const void *body;
    size_t size;
    const capk_http_field *fields;   /* or, instead of a body, a web form's fields, encoded as browsers do: */
    int nfields;                     /* as multipart/form-data if one of them is a file */
    int timeout_ms;              /* to connect, and to wait for the server at any point; 0: 15 seconds */
} capk_http_request;
int capk_http_send(capk_app *a, const char *url, const capk_http_request *q, capk_http_fn *fn, void *user);
/* header NAME's value (any case) copied into buf (n bytes), or NULL if there is none */
const char *capk_http_header(const capk_http_response *r, const char *name, char *buf, size_t n);

/* fn(1) when the activity resumes, fn(0) when it pauses (it may be closing, or going to the
   background). Up to 8 functions; registering one twice is harmless. The runtime's modules
   use it too, so capk.c refers to none of their libraries: an app that does not call
   capk_audio_start does not link libaaudio. */
void capk_on_lifecycle(void (*fn)(int resumed));

/* GPU drawing (runtime/gl.c), with OpenGL ES 3 (<GLES3/gl3.h>): for scenes the canvas is too
   slow for. Call capk_gl from app_init. The runtime then draws each frame in two parts:
   - scene(a, fresh), with a GLES 3 context current, the window's framebuffer bound and the
     viewport set to the whole window (a->width x a->height). It draws the scene, clearing it
     first. fresh is 1 the first time after app_init and after the context was lost: make the
     programs, buffers and textures then, since earlier ones are gone.
   - then app_draw's canvas, laid over the scene: buttons, the 5x7 font and TrueType text work
     as always, and the parts app_draw leaves alone show the scene. app_draw is not called each
     frame but only when the canvas must change: after capk_redraw, a resize, a theme change.
     Its canvas starts transparent each time: draw no background (no capk_clear).
   With capk_animate, scene runs at each vsync and app_draw still only on capk_redraw. The
   runtime may change any GL state outside scene: set the state scene needs each time.
   Returns 0, or -1 if the phone has no GLES 3 (the app then draws with the canvas as usual). */
int      capk_gl(capk_app *a, void (*scene)(capk_app *a, int fresh));
/* compile a vertex and a fragment shader (GLSL ES source) and link them: the program, or 0
   after logging why not */
unsigned capk_gl_program(const char *vertex, const char *fragment);

/* video (runtime/video.c): the picture of an MP4, WebM or Matroska file and whatever else the phone
   decodes, drawn by the GPU: for a scene of capk_gl's. A thread of its own decodes a little ahead,
   with Android's codecs, and the pictures stay in the GPU's memory. It has no sound and no clock:
   the sound comes from capk_decode_open with another fd of the same file, and the app says what
   time it is. capk_video_open takes fd over and starts at ms; fn is called on the main thread:
   - CAPK_VIDEO_READY: capk_video_about says what it is.
   - CAPK_VIDEO_FRAME: the first picture after the opening or a seek is there, to be drawn: time to
     start the sound, or only to draw if it is held.
   - CAPK_VIDEO_FAILED: it does not open, or not go on. What was drawn last still draws; only
     capk_video_close is left to do. Android takes codecs from apps in the background, so one that
     worked is worth opening again.
   capk_video_draw draws the picture for the time us in the box b (which may be larger than the
   screen), and lets go of those before it: call it in scene, at each vsync while it plays. 0 if
   there is none yet. After a seek it draws the old one until the first new one is there.
   capk_video_seek starts at the last whole picture before ms, of which there may be one in several
   seconds: with exact it then shows nothing until it is at ms, and else, as for a finger on a seek
   bar, it shows what it has.
   capk_video_still is a small picture of it, at most max pixels big, from about ms on: for a thread
   of the app's. It takes fd over; 0, or -1. about may be NULL. */
typedef struct capk_video capk_video;
typedef struct {
    char codec[32];          /* "avc" (H.264), "hevc", "x-vnd.on2.vp9", "av01" ... */
    int w, h;                /* as it is to be seen: upright, and its pixels square */
    int turn;                /* how far the file's pictures are turned for that */
    int fps;                 /* 0: not known */
    int sound;               /* 1: the file has sound too */
    int64_t ms;              /* 0: not known */
} capk_video_info;
enum { CAPK_VIDEO_READY, CAPK_VIDEO_FRAME, CAPK_VIDEO_FAILED };
typedef void capk_video_fn(capk_app *a, void *user, int what);
capk_video *capk_video_open(capk_app *a, int fd, int64_t ms, capk_video_fn *fn, void *user);   /* NULL: no thread */
const capk_video_info *capk_video_about(const capk_video *v);
void capk_video_seek(capk_video *v, int64_t ms, int exact);
int  capk_video_draw(capk_video *v, capk_box b, int64_t us);
int  capk_video_ended(const capk_video *v);          /* 1: the last picture is the one drawn */
void capk_video_close(capk_video *v);                /* fn is not called again; NULL is fine */
int  capk_video_still(int fd, int64_t ms, int max, capk_canvas *img, capk_video_info *about);

/* PDF (runtime/pdf.c), drawn by Android's PdfRenderer, through JNI, on a thread of its own:
   pages take from a few milliseconds to seconds. capk_pdf_open takes over fd, an open PDF file,
   and what happens comes to fn on the main thread:
   - CAPK_PDF_READY: it is open, with capk_pdf_pages pages. CAPK_PDF_FAILED: it is not, and
     error says why; only capk_pdf_close is left to do.
   - CAPK_PDF_SIZES: more pages were measured, after which capk_pdf_size is right for them. The
     others are taken to be like the first page.
   - CAPK_PDF_DRAWN: a view asked for with capk_pdf_want, in *img, its alpha 255. fn may keep the
     image by taking img->px and setting it to NULL; otherwise it is freed. An image with px NULL
     is a page that does not draw.
   - CAPK_PDF_FOUND: page has matches for what capk_pdf_find looks for, n boxes (a match over two
     lines has two) in points, from the page's top left. CAPK_PDF_SEARCHED: that was the last.
   capk_pdf_want says what to draw now, the most important first, and replaces what was asked before
   and not started: call it from app_draw with what is missing. A view is the box x, y, w, h of
   the page drawn pw x ph pixels big.
   - CAPK_PDF_TEXT: what page has written on it, asked for with capk_pdf_read: n lines in the order they
     are read, each with its box; if Android does not say where each is, all have the box around them all.
     They are gone when fn returns. n 0: no text, as on a scanned page.
   capk_pdf_find looks for text in every page from page first on and round again; NULL stops. It and
   capk_pdf_read return -1 where Android cannot: capk_pdf_finds says whether it can (since 15). */
typedef struct capk_pdf capk_pdf;
typedef struct { int page, pw, ph, x, y, w, h; } capk_pdf_view;
typedef struct { float x0, y0, x1, y1; } capk_pdf_box;
typedef struct { const char *text; capk_pdf_box box; } capk_pdf_line;
enum { CAPK_PDF_READY, CAPK_PDF_FAILED, CAPK_PDF_SIZES, CAPK_PDF_DRAWN, CAPK_PDF_FOUND, CAPK_PDF_SEARCHED, CAPK_PDF_TEXT };
typedef struct {
    int what;
    const char *error;
    capk_pdf_view view;      /* DRAWN */
    capk_canvas *img;
    int page, n;             /* FOUND, TEXT */
    const capk_pdf_box *box;
    const capk_pdf_line *line;       /* TEXT */
} capk_pdf_event;
typedef void capk_pdf_fn(capk_app *a, void *user, const capk_pdf_event *e);
capk_pdf *capk_pdf_open(capk_app *a, int fd, capk_pdf_fn *fn, void *user);    /* NULL: no thread */
int   capk_pdf_pages(const capk_pdf *p);
void  capk_pdf_size(const capk_pdf *p, int page, float *w, float *h);          /* in points, 1/72 inch */
void  capk_pdf_want(capk_pdf *p, const capk_pdf_view *v, int n);
int   capk_pdf_finds(const capk_app *a);
int   capk_pdf_find(capk_pdf *p, const char *text, int first);
int   capk_pdf_read(capk_pdf *p, int page);
void  capk_pdf_close(capk_pdf *p);       /* fn is not called again; NULL is fine */

/* Look for files (runtime/walk.c): found gets each one in dir, and in the folders in it, whose name
   wanted takes (1), with its size in bytes and when it was changed, in seconds since 1970, until
   it returns 1. Left out are what starts with a dot, and the folders right in dir that skip names
   (NULL ends it). It may take seconds: call it on a thread. It returns how many folders there were. */
typedef int capk_found(void *user, const char *path, int64_t size, int64_t changed);
int   capk_walk(const char *dir, const char *const *skip, int (*wanted)(const char *name), capk_found *found, void *user);
char *capk_file_title(const char *path);      /* the file's name without its folder and ending, malloc'd */

/* 1 if the app may read all of shared storage ("All files access"). Android shows an app only the
   pictures, sound and video there otherwise, not PDFs or other files. If not and ask is set, it opens the
   page in Settings where the user allows it: check again at the next resume. It needs
   <uses-permission android:name="android.permission.MANAGE_EXTERNAL_STORAGE"/>. */
int   capk_all_files(capk_app *a, int ask);
/* "Open with": a file another app asked this one to show, if that started the activity. The
   manifest says which with an <intent-filter> for android.intent.action.VIEW. Returns it open
   for reading and its name, -1 if there is none, or -2 if it does not open. The activity may be
   a second one in a running process: app_init runs again in either case. A file shared with this app
   comes the same way, with an <intent-filter> for android.intent.action.SEND. */
int   capk_opened_file(capk_app *a, char *name, size_t size);
/* Text that another app shared with this one, malloc'd, if that started the activity, and its title
   ("" if it has none), such as a web page's. NULL if there is none, or if it was there before: the
   activity was closed, and opened again from the list of recent apps. The manifest says that the app
   takes text with an <intent-filter> for android.intent.action.SEND and text/plain. */
char *capk_opened_text(capk_app *a, char *title, size_t size);
/* The share sheet, where the user picks an app to send something to: 0, or -1 if it does not open.
   capk_share_file sends a file that the app can read: one of its own, by the name it has for
   capk_save, or one with a whole path, in shared storage. Its name's ending says what it is. The other
   app may read it later, when this one is gone, so it should stay for a while as it is. It needs
   SHARE := 1 in the app's Makefile, and in the manifest, hasCode="true" and in <application>
     <provider android:name="capk.Share" android:authorities="PACKAGE.files"
               android:exported="false" android:grantUriPermissions="true"/> */
int   capk_share_text(capk_app *a, const char *text);
int   capk_share_file(capk_app *a, const char *name);
/* The same file opened in the app that the user has for its kind, or picks: 0, or -1 if there is none. */
int   capk_open_file(capk_app *a, const char *name);

/* internal */
/* between camera.c and film.c, so that an app without films does not link the encoders: a window for the video,
   which camera.c asks for as it opens; the camera is about to close, and has closed */
typedef struct {
    ANativeWindow *(*window)(int w, int h);
    void (*ending)(void), (*closed)(void);
} capk__film_hooks;
void capk__camera_film(const capk__film_hooks *f);        /* NULL: photos */
int  capk__camera_shoot(void);                            /* the camera's pictures go to that window too */
int  capk__camera_turn(void);                             /* degrees clockwise that turn them upright */
void capk__camera_reopen(void);
extern int capk__audio_camera;                            /* audio.c: for the input that is opened next */
int64_t capk__audio_in_ns(int frames);                    /* in take(): when its first frame was heard */
capk_encoder *capk__encode_to(int (*put)(void *user, const uint8_t *d, size_t n), void *user,
                              int rate, int channels, int kbps);        /* each frame of AAC to put(), without a header */
/* mp4.c: a film's frames go into a file after capk__mp4_begin, and a line on each into another, the index,
   after its head; capk__mp4_film makes the file whole, and closes both. sound: it is for an .m4a. */
typedef struct {
    uint32_t magic;
    int32_t w, h, turn;                                   /* of the pictures as they are encoded; clockwise */
    int32_t rate, channels, delay;                        /* the sound, 0 without; samples that come before it */
    uint32_t nsps, npps;                                  /* H.264's parameters */
    uint8_t sps[256], pps[128];
} capk__film_head;
typedef struct { uint32_t size, kind; int64_t us; } capk__film_line;
enum { CAPK__FILM = 0x6d6c6631, CAPK__PICTURE = 0, CAPK__KEY, CAPK__SOUND };
extern const int capk__aac_rates[16];                    /* the 12 that ADTS has, by their number in it, and 0 */
int    capk__write_all(int fd, const void *p, size_t n); /* 0 or -1 */
int    capk__mp4_begin(int fd, int sound);
int    capk__mp4_film(int fd, int index);
int    capk__mp4_parameters(const uint8_t *d, size_t n, capk__film_head *f);     /* sps and pps, from the encoder's */
size_t capk__mp4_units(const uint8_t *d, size_t n, uint8_t *out);                /* a frame of its, as a file has them */
const char *capk__data_dir(void);                         /* internalDataPath, kept */
void capk__wake(void *env, void *context);                /* from wake.c: the alarm came; widget.c, job.c */
extern void (*capk__on_theme)(capk_app *a);               /* capk_set_theme was called */
/* jni.c, for widget.c: hand the launcher its pictures, which draw makes: w x h dp, at dpi */
typedef struct { capk_box box; int what; const char *label; } capk__tap;
typedef struct { capk_canvas c; const capk__tap *tap; int ntaps; } capk__widget_page;
typedef int capk__widget_draw(capk_app *a, float w, float h, int dpi, int dark, capk__widget_page *p);
int  capk__widget_show(capk_app *a, capk__widget_draw *draw);    /* how many widgets, or -1 */
int  capk__widget_tapped(void *env, void *intent, int *what);    /* 1 a tap, 0 draw it, -1 neither */
extern int capk__recording;                               /* set by jni.c: capk_record_background */
void capk__record_service(void *env, void *service);      /* from record.c */
void capk__stay_service(void *env, void *service);        /* from stay.c */
extern int capk__background;                              /* set by jni.c: capk_media keeps the sound going */
void capk__media_event(int what, int64_t arg);            /* from play.c, these four */
void capk__media_focus(int change);
void capk__media_service(void *env, void *service, void *intent);
void capk__media_stop(int unless_playing);
void capk__location_service(void *env, void *service);    /* from location.c; the next three from place.c */
void capk__location_place(void *env, void *location);
void capk__location_sky(void *env, void *status);
void capk__location_on(int on);
void capk__ble_near(void *env, void *result);              /* from ble.c, these seven */
void capk__ble_scan_failed(int why);
void capk__ble_radio(void *env, void *intent);
void capk__ble_state(void *env, void *gatt, int status, int state);
void capk__ble_services(void *env, void *gatt, int status);
void capk__ble_data(void *env, void *gatt, void *characteristic, void *bytes, int status, int asked);
void capk__ble_listening(void *env, void *gatt, int status);
int  capk__job_start(void *env, void *service, void *params);     /* from job.c, these two */
void capk__job_stop(void *env);
void *capk__share_open(void *env, void *uri);             /* from share.c, these three */
void *capk__share_type(void *env, void *uri);
void *capk__share_about(void *env, void *uri, void *columns);
int  capk__adopt(void *env, void *context, char *dir, size_t size);   /* jni.c: no activity yet */
void capk__typed(capk_app *a);                /* jni.c: what the on-screen keyboard typed */
/* edit.c, for jni.c: what the keyboard sees of the text, and what it made of that */
const char *capk__edit_text(capk_edit *e, int *len, int *cur, int *sel);
void capk__edit_typed(capk_app *a, capk_edit *e, int from, int to, const char *s, int cur, int sel);
int  capk__read_insets(capk_app *a);
int  capk__light_bars(capk_app *a, int light);           /* jni.c: dark icons on the bars */
int  capk__read_config(capk_app *a, AConfiguration *cfg);  /* jni.c: the current one; 0 or -1 */
/* jni.c: https for net.c, through Android's TLS, on its worker thread (attached from open to
   close); errors are put in err */
typedef struct capk__tls capk__tls;
int  capk__java_ready(capk_app *a);      /* on the main thread first: 0, or -1 if no Java */
capk__tls *capk__tls_open(const char *host, int port, int timeout_ms, char *err, size_t n,
                          char *proto, size_t pn);
int  capk__tls_write(capk__tls *t, const void *p, size_t n, const char *host, char *err, size_t en);
long capk__tls_read(capk__tls *t, void *p, size_t n, const char *host, char *err, size_t en);
void capk__tls_close(capk__tls *t);
/* jni.c: PdfRenderer for pdf.c, on its worker thread (attached from open to close) */
typedef struct capk__pdf capk__pdf;
capk__pdf *capk__pdf_open(int fd, int *pages, char *err, size_t n);            /* takes fd over */
int  capk__pdf_size(capk__pdf *p, int page, float *w, float *h);               /* 0 or -1 */
int  capk__pdf_draw(capk__pdf *p, const capk_pdf_view *v, uint32_t *px);       /* v->w x v->h pixels */
int  capk__pdf_find(capk__pdf *p, int page, const char *text, capk_pdf_box **box);  /* how many; malloc'd */
char *capk__pdf_text(capk__pdf *p, int page, capk_pdf_box **box, int *n);     /* lines, and n boxes for them; both malloc'd, or NULL */
void capk__pdf_close(capk__pdf *p);
/* gfx.c: a YUV 4:2:0 frame (w and h even), turned clockwise by turn degrees, then mirrored
   left to right if mirror, into c->px (room for w * h pixels): sets c->w, h and stride */
typedef struct {
    const uint8_t *y, *u, *v;
    int w, h, y_stride, uv_stride, uv_step;      /* bytes; uv_step: 1 or 2 (interleaved) */
} capk__yuv;
/* an 8-bit coverage mask (w x h, rows w apart) at x, y in color: TrueType glyphs */
void capk__alpha_draw(capk_canvas *c, const uint8_t *mask, int w, int h, int x, int y,
                      uint32_t color);
void capk__yuv_to_canvas(const capk__yuv *f, int turn, int mirror, capk_canvas *c);
void capk__ui_note(capk_box b, const char *label);        /* ui.c: as a button, for the tests */
void capk__ui_frame(void);                                /* ui.c: a frame starts */
int  capk__ui_drawn(int i, capk_box *b, const char **label);  /* its i-th button, if any */
/* access.c. The hooks are NULL until a screen reader or the like asks, and gfx.c has them, since what
   draws calls them: capk.c a frame's begin and end, a rectangle, a text (n bytes), and so on. */
typedef struct {
    void (*begin)(const capk_canvas *c);
    void (*end)(capk_app *a, capk_canvas *c);
    void (*rect)(capk_canvas *c, int x, int y, int w, int h);
    void (*text)(capk_canvas *c, capk_box b, const char *s, size_t n);
    void (*node)(capk_canvas *c, capk_box b, int kind, const char *label);
    void (*field)(capk_canvas *c, capk_box b, capk_edit *e);
    void (*list)(capk_canvas *c, capk_box b, float at, float most);
    void (*slider)(capk_canvas *c, capk_box b, const char *label, float at, const char *value);
    void (*is)(int what, const char *say);
} capk__access_hooks;
extern const capk__access_hooks *capk__access;
enum { CAPK__SAYS = 1, CAPK__MOVED = 2 };
enum { CAPK__MORE = 1 << 16, CAPK__GROUP = 1 << 17 };        /* a kind's: the texts in the box follow the label; a CAPK_TEXT with others in it */
typedef struct {
    int id, parent, kind;                  /* parent: the id of the list it is in, or 0 */
    capk_box box;                          /* on the canvas */
    const char *label, *value;
    int chain;                             /* in_order's: the one it follows */
    capk_edit *edit;
    int at, most;                          /* a list: how far down it is, and can be; a slider: of 1000;
                                              a field: its cursor, and the selection's other end */
    int was;                               /* CAPK__...: what changed that Android has not been told */
} capk__node;
void capk__access_begin(void);             /* from the next frame on */
capk__node *capk__access_nodes(int *n);
int  capk__access_at(float x, float y);
/* jni.c, for access.c and capk.c */
void capk__access_open(capk_app *a);       /* the activity's window is there: Android can ask */
void capk__access_ring(int *id, uint32_t *color, int *thick);
void capk__access_changed(capk_app *a, int changed);
void capk__access_typed(const capk__node *n, const char *old);
void capk__access_test(capk_app *a, const char *what);
int  capk__access_hover(capk_app *a, const AInputEvent *e);
jobject capk__access_provider(JNIEnv *env, jobject view);
jobject capk__access_info(JNIEnv *env, int id);
jobject capk__access_focus(JNIEnv *env, int which);
int  capk__access_do(JNIEnv *env, int id, int action, jobject args);
void capk__input(const AInputEvent *e);    /* capk.c: to app_input, as if it were the user's */
void capk__draw(void);                     /* and a frame, at once */
/* the bitmap font's text, of which a screen reader is not told: a part of one that it is told of */
int  capk__text(capk_canvas *c, int x, int y, int scale, uint32_t color, const char *s);
/* qr.c, for apps/scan too: how a code of version 1..40 (17 + 4 * version modules on each side)
   and level 0..3 (L M Q H) is laid out: its bytes, all of them, the blocks they are split into,
   and the error correction bytes that end each block */
typedef struct { int words, blocks, ecc; } capk__qr_plan;
enum { CAPK__QR_FIXED = 2, CAPK__QR_WORDS = 3706 };       /* the most words, at version 40 */
capk__qr_plan capk__qr_layout(int version, int level);
/* the modules that are the same in every code of that version: CAPK__QR_FIXED, and 1 if dark; the
   rest, 0, are for data */
void     capk__qr_frame(uint8_t *m, int version);
/* the next data module after *at (0 at first), in the order the bits go: its index in m, or -1 */
int      capk__qr_next(const uint8_t *m, int size, int *at);
int      capk__qr_mask(int mask, int x, int y);           /* 1: mask 0..7 turns this module over */
/* the 15 bits that say the level and the mask, and where bit i of each of their 2 copies is */
unsigned capk__qr_format_bits(int level, int mask);
void     capk__qr_format_at(int size, int copy, int i, int *x, int *y);
void     capk__qr_format(uint8_t *m, int size, unsigned bits);
/* codec.c, for decode.c and video.c: the file in fd, which is closed, and its size: NULL if Android
   cannot read it; and what comes next of it into each input buffer that is free: 1 if there was one */
struct AMediaExtractor;
struct AMediaCodec;
struct AMediaExtractor *capk__codec_file(int fd, int64_t *size);
int  capk__codec_feed(struct AMediaExtractor *ex, struct AMediaCodec *codec, int *fed);  /* *fed: the last of it is in */
/* gl.c, set by capk_gl: capk.c draws through these (so an app without capk_gl links no GL) */
typedef struct {
    int  (*frame)(capk_app *a, int ui);    /* ui: app_draw must run; 0 if nothing was drawn */
    void (*window)(capk_app *a, ANativeWindow *w);    /* a new window, or NULL: it is going */
    void (*destroy)(void);                 /* the activity is gone: free the context */
} capk__gl_hooks;
extern const capk__gl_hooks *capk__gl;
extern int capk__gl_context;               /* counts the contexts: what was made in an earlier one is gone */

/* supplied by the app */
void app_init(capk_app *a);
void app_draw(capk_app *a, capk_canvas *c);
int  app_input(capk_app *a, const AInputEvent *e);

/* optional, in the app's icon.c: draw the launcher icon. It runs on the build machine (tools/
   mkicon.c), not on the phone, with only the drawing functions above. The canvas is the
   adaptive icon's 108dp square at any size: draw all of it, opaque, but keep what matters inside
   the middle 66dp circle (radius 0.305 * c->w), since launchers crop the rest to their shape. */
void app_icon(capk_canvas *c);
/* optional, beside app_icon: the themed icon of Android 13+, which the launcher colors to suit
   the wallpaper. The same square, cleared to black: draw the shape in white, keeping it inside
   the same circle. Only brightness counts: white is solid, gray partly see-through, black
   clear. Outlines and holes read better than shading, since the theme gives it one color. */
void app_icon_mono(capk_canvas *c);

#endif
