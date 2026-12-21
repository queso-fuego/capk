/* scan: reads QR codes and barcodes. SCAN shows the camera's picture with the codes in it outlined,
 * and below it what one says, to OPEN, COPY or, as a QR code, MAKE QR. MAKE draws the QR code of any
 * text. SHARE sends another app what a code says, or the code as a picture. A picture opened with this
 * app, or shared with it, is read like the camera's; text shared with it goes to MAKE. codes.h finds and reads the codes,
 * on a thread of its own: always the newest frame, and the next one when that is done. */
#include "codes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define PERM "android.permission.CAMERA"

/* ------------------------------------------------------------------ state */

enum { SCAN, MAKE };
enum { MAX_CODES = 8, TYPED = 2954 };   /* as many bytes as fit in a QR code, and a 0 */

#define MAGIC 0x7363616eu               /* "scan": change with the layout */
static struct {
    uint32_t magic;
    int mode;
    int kind;                           /* what was read last, -1: nothing yet */
    char text[CODE_TEXT];
    char typed[TYPED];                  /* what MAKE draws */
} kept;

static capk_app *app;
static capk_font *font;
static capk_canvas still;               /* a picture opened with the app, shown instead of the camera's */

/* the picture that is being looked at, on a thread */
static struct {
    uint8_t *gray;
    int w, h, size, negative, busy, n;
    const uint32_t *of;                 /* its pixels: still's, or not */
    code found[MAX_CODES];
} look;

/* what the last look found, for the outlines */
static struct { int kind; spot at[4]; } seen[MAX_CODES];
static int nseen, seen_w, seen_h, chosen = -1, misses, looked;
static spot tapped;                     /* where a code was tapped, for the look going on then */
static int tap;

static capk_qr qr;
static int too_long;

static void typed_changed(capk_app *a);
static capk_box typed_box(capk_app *a);
static capk_edit edit = { .text = kept.typed, .size = sizeof kept.typed, .box = typed_box, .changed = typed_changed };

/* ------------------------------------------------------------------ what the codes say */

static void choose(int i)
{
    chosen = i;
    if (kept.kind == look.found[i].kind && !strcmp(kept.text, look.found[i].text)) return;
    kept.kind = look.found[i].kind;
    strcpy(kept.text, look.found[i].text);
    LOGI("scan: read %s, %zu bytes", code_name(kept.kind), strlen(kept.text));
    capk_vibrate(app, 30);
}

static void do_look(void *data)         /* on its thread */
{
    (void)data;
    look.n = codes_find(look.gray, look.w, look.h, look.negative, look.found, MAX_CODES);
}

static void start_look(const capk_canvas *c, int negative);

static void on_look(void *data)
{
    (void)data;
    look.busy = 0;
    if (look.of != still.px) { capk_redraw(app); return; }      /* the picture changed meanwhile */
    if (still.px && !look.n && !look.negative) { start_look(&still, 1); return; }
    looked = 1;
    if (!look.n) {
        /* dark on light, light on dark, in turn until there is one. Once missed, a code may only
           have shaken. */
        look.negative = !look.negative;
        if (++misses > 1) { nseen = 0; chosen = -1; }
        capk_redraw(app);
        return;
    }
    misses = 0;
    nseen = look.n;
    seen_w = look.w;
    seen_h = look.h;
    chosen = -1;
    int nearest = 0;
    spot to = tap ? tapped : (spot){ (float)look.w / 2, (float)look.h / 2 };
    float least = 1e12f;
    for (int i = 0; i < nseen; i++) {
        seen[i].kind = look.found[i].kind;
        memcpy(seen[i].at, look.found[i].at, sizeof seen[i].at);
        float x = (seen[i].at[0].x + seen[i].at[2].x) / 2 - to.x, y = (seen[i].at[0].y + seen[i].at[2].y) / 2 - to.y;
        if (x * x + y * y < least) { least = x * x + y * y; nearest = i; }
        if (look.found[i].kind == kept.kind && !strcmp(look.found[i].text, kept.text)) chosen = i;
    }
    /* the one that was read last, for as long as it is there */
    if (chosen < 0 || tap) choose(nearest);
    tap = 0;
    capk_redraw(app);
}

static void start_look(const capk_canvas *c, int negative)
{
    if (look.busy) return;
    if (look.size < c->w * c->h) {
        free(look.gray);
        look.size = c->w * c->h;
        if (!(look.gray = malloc((size_t)look.size))) { look.size = 0; return; }
    }
    look.w = c->w;
    look.h = c->h;
    look.of = still.px;
    look.negative = negative;
    for (int y = 0; y < c->h; y++) {    /* green is close to the brightness */
        const uint32_t *p = c->px + (size_t)y * c->stride;
        uint8_t *d = look.gray + (size_t)y * c->w;
        for (int x = 0; x < c->w; x++) d[x] = (uint8_t)(p[x] >> 8);
    }
    look.busy = !capk_thread(do_look, on_look, NULL);
}

/* field `name` of a Wi-Fi code, "WIFI:T:WPA;S:the name;P:the password;;", without its \ escapes */
static int wifi_field(char name, char *d, size_t n)
{
    *d = 0;
    if (kept.kind != CODE_QR || strncasecmp(kept.text, "WIFI:", 5)) return 0;
    for (const char *s = kept.text + 5; *s;) {
        int ours = *s == name && s[1] == ':';
        size_t k = 0;
        for (; *s && *s != ';'; s++) {
            if (*s == '\\' && s[1]) s++;
            if (ours && k + 1 < n) d[k++] = *s;
        }
        if (ours) {
            d[k] = 0;
            memmove(d, d + 2, k - 1);
            return 1;
        }
        if (*s) s++;
    }
    return 0;
}

/* the address that the text is, if it is one that another app shows. Only these kinds: a code can
   say anything, and others could make an app do something at once. */
static int address(char *d, size_t n)
{
    static const char *const schemes[] = { "http:", "https:", "mailto:", "tel:", "sms:", "smsto:", "geo:" };
    const char *s = kept.text;
    size_t len = strlen(s);
    if (kept.kind != CODE_QR || len + 9 > n) return 0;
    for (const char *p = s; *p; p++) if ((unsigned char)*p <= ' ') return 0;
    if (!strncasecmp(s, "www.", 4)) { snprintf(d, n, "https://%s", s); return 1; }
    for (size_t i = 0; i < sizeof schemes / sizeof *schemes; i++) {
        size_t k = strlen(schemes[i]);
        if (strncasecmp(s, schemes[i], k) || !s[k]) continue;
        snprintf(d, n, "%s%s", schemes[i], s + k);      /* Android wants it in small letters */
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ modes */

static void make_qr(void)
{
    too_long = *kept.typed && capk_qr_make(&qr, kept.typed);
    if (!*kept.typed) qr.size = 0;
}
static void typed_changed(capk_app *a) { make_qr(); capk_redraw(a); }

static void use_text(capk_app *a, const char *text);

static void set_mode(capk_app *a, int mode)
{
    kept.mode = mode;
    capk_keyboard(a, 0, NULL);
    nseen = looked = misses = tap = 0;
    chosen = -1;
    if (mode == SCAN && !still.px) {
        int cam = 0;                    /* a back camera, if there is one */
        for (int i = capk_camera_count(a) - 1; i >= 0; i--)
            if (capk_camera_facing(a, i) == CAPK_FACING_BACK) cam = i;
        capk_camera_start(a, cam, 1920, 1080);
    } else {
        capk_camera_stop(a);
        if (mode == SCAN) start_look(&still, 0);
    }
    capk_redraw(a);
}

/* the picture another app asked this one to show, if one did */
static int open_picture(capk_app *a)
{
    char name[256];
    int fd = capk_opened_file(a, name, sizeof name);
    if (fd == -1) return 0;
    size_t n = 0, size = 0;
    uint8_t *d = NULL;
    for (ssize_t got = fd < 0 ? 0 : 1; got > 0; n += (size_t)got) {
        if (n == size) {
            uint8_t *more = size < 64 << 20 ? realloc(d, size += 1 << 20) : NULL;
            if (!more) { n = 0; break; }
            d = more;
        }
        got = read(fd, d + n, size - n);
        if (got < 0) got = 0;
    }
    if (fd >= 0) close(fd);
    capk_image_free(&still);
    int ok = n && !capk_image_decode(d, n, 2000, 2000, &still);
    free(d);
    if (!ok) { capk_toast(a, "That picture could not be opened"); return 0; }
    LOGI("scan: a picture, %dx%d", still.w, still.h);
    return 1;
}

void app_init(capk_app *a)
{
    app = a;
    int restored = capk_keep(a, &kept, sizeof kept) && kept.magic == MAGIC;
    if (!restored) {
        memset(&kept, 0, sizeof kept);
        kept.magic = MAGIC;
        kept.kind = -1;
    }
    kept.text[sizeof kept.text - 1] = kept.typed[sizeof kept.typed - 1] = 0;
    if (!font) font = capk_font_system("sans-serif");
    make_qr();
    char title[8], *text = restored ? NULL : capk_opened_text(a, title, sizeof title);
    if (text) {
        use_text(a, text);
        kept.mode = MAKE;
        LOGI("scan: another app shared %zu bytes of text", strlen(kept.typed));
        free(text);
    } else if (!restored && open_picture(a)) kept.mode = SCAN;
    set_mode(a, kept.mode);
}

/* ------------------------------------------------------------------ layout */

static int scale(capk_app *a) { return capk_dp(a, 2.5f); }
static int bar_h(capk_app *a) { return capk_dp(a, 48); }
static int margin(capk_app *a) { return capk_dp(a, 12); }
static int wide(capk_app *a) { return a->width > a->height; }
static capk_box theme_box(capk_app *a) { return capk_theme_box(a, scale(a), bar_h(a), capk_dp(a, 8), capk_dp(a, 6)); }
static capk_box tab_box(capk_app *a, int i)
{
    int w = capk_dp(a, 78);
    return (capk_box){ capk_safe(a).x + capk_dp(a, 8) + i * (w + capk_dp(a, 6)), a->safe_top + capk_dp(a, 6), w,
                       bar_h(a) - capk_dp(a, 12) };
}

/* what is under the bar: the picture and, below it or beside it, what the code says */
static capk_box body(capk_app *a)
{
    capk_box s = capk_safe(a);
    s.y += bar_h(a);
    s.h -= bar_h(a);
    return s;
}
static capk_box panel_box(capk_app *a)
{
    capk_box b = body(a);
    int w = b.w * 2 / 5, h = capk_dp(a, 196);
    return wide(a) ? (capk_box){ b.x + b.w - w, b.y, w, b.h } : (capk_box){ b.x, b.y + b.h - h, b.w, h };
}
static capk_box view_box(capk_app *a)
{
    capk_box b = body(a), p = panel_box(a);
    if (wide(a)) b.w -= p.w;
    else b.h -= p.h;
    return b;
}
static capk_box row_of(capk_app *a, capk_box b)         /* for buttons, at the bottom of b */
{
    int h = capk_dp(a, 48);
    b = capk_inset(b, margin(a));
    return (capk_box){ b.x, b.y + b.h - h, b.w, h };
}
static capk_box middle_button(capk_app *a)              /* ALLOW, in the picture's place */
{
    capk_box v = view_box(a);
    return (capk_box){ v.x + v.w / 4, v.y + v.h / 2, v.w / 2, capk_dp(a, 52) };
}
static capk_box camera_button(capk_app *a)              /* back from a picture to the camera */
{
    capk_box v = view_box(a);
    int w = capk_dp(a, 130), h = capk_dp(a, 48);
    return (capk_box){ v.x + (v.w - w) / 2, v.y + v.h - h - margin(a), w, h };
}

/* MAKE: the text, above its code or beside it */
static capk_box make_box(capk_app *a)
{
    capk_box b = capk_inset(body(a), margin(a));
    int end = capk_bottom(a) - margin(a);
    if (b.y + b.h > end) b.h = end - b.y;
    return b;
}
static capk_box typed_side(capk_app *a)
{
    capk_box b = make_box(a);
    if (wide(a)) b.w = (b.w - margin(a)) / 2;
    else b.h = capk_dp(a, 170);
    return b;
}
static capk_box typed_frame(capk_app *a)
{
    capk_box b = typed_side(a);
    b.h -= capk_dp(a, 48) + margin(a);
    if (b.h < capk_dp(a, 40)) b.h = capk_dp(a, 40);
    return b;
}
static capk_box typed_box(capk_app *a) { return capk_inset(typed_frame(a), capk_dp(a, 8)); }
static capk_box make_row(capk_app *a)
{
    capk_box f = typed_frame(a);
    return (capk_box){ f.x, f.y + f.h + margin(a), f.w, capk_dp(a, 48) };
}
static capk_box code_side(capk_app *a)
{
    capk_box b = make_box(a), t = typed_side(a);
    if (wide(a)) { b.x += t.w + margin(a); b.w -= t.w + margin(a); }
    else { b.y += t.h + margin(a); b.h -= t.h + margin(a); }
    return b;
}

/* ------------------------------------------------------------------ the buttons */

enum { OPEN, COPY, SHARE, MAKE_QR, PASTE, CLEAR, IN_ROW = 4 };
static const char *const labels[] = { "OPEN", "COPY", "SHARE", "MAKE QR", "PASTE", "CLEAR" };

/* those there are now, in their row */
static int buttons(capk_app *a, capk_box *row, int what[IN_ROW])
{
    char to[CODE_TEXT + 9];
    int n = 0;
    if (kept.mode == MAKE) {
        *row = make_row(a);
        what[n++] = PASTE;
        what[n++] = COPY;
        what[n++] = SHARE;
        what[n++] = CLEAR;
    } else if (kept.kind >= 0) {
        *row = row_of(a, panel_box(a));
        if (address(to, sizeof to)) what[n++] = OPEN;
        what[n++] = COPY;
        what[n++] = SHARE;
        what[n++] = MAKE_QR;
    }
    return n;
}

/* what the code says, as the panel shows it: 1 if it is a Wi-Fi network */
static int words(char *d, size_t size)
{
    char name[256], key[256];
    int wifi = wifi_field('S', name, sizeof name);
    if (!wifi) snprintf(d, size, "%s", kept.text);
    else if (wifi_field('P', key, sizeof key) && *key) snprintf(d, size, "Network: %s\nPassword: %s", name, key);
    else snprintf(d, size, "Network: %s\nNo password", name);
    return wifi;
}

/* MAKE's code, as a picture about 1000 pixels wide */
static int share_code(capk_app *a)
{
    int side = (qr.size + 8) * (1000 / (qr.size + 8));      /* with its margin */
    capk_canvas c = { malloc((size_t)side * (size_t)side * sizeof *c.px), side, side, side };
    if (!c.px) return -1;
    capk_qr_draw(&c, &qr, (capk_box){ 0, 0, side, side });
    int r = capk_image_save(a, "code.png", &c);
    free(c.px);
    return r ? r : capk_share_file(a, "code.png");
}

static void use_text(capk_app *a, const char *text)     /* in MAKE */
{
    size_t n = strlen(text);
    if (n >= sizeof kept.typed) n = capk_utf8_start(text, sizeof kept.typed - 1);
    memcpy(kept.typed, text, n);
    kept.typed[n] = 0;
    capk_edit_select(a, &edit, 0, 0);
    make_qr();
}

static void press(capk_app *a, int what)
{
    char t[CODE_TEXT + 40];
    switch (what) {
    case OPEN:
        if (address(t, sizeof t) && capk_open_url(a, t)) capk_toast(a, "No app opens that");
        break;
    case COPY:
        if (kept.mode == MAKE) {
            if (*kept.typed && !capk_clipboard_set(a, kept.typed)) capk_toast(a, "Copied");
        } else if (wifi_field('P', t, sizeof t) && *t) {
            if (!capk_clipboard_set(a, t)) capk_toast(a, "Copied the password");
        } else if (!capk_clipboard_set(a, kept.text)) capk_toast(a, "Copied");
        break;
    case SHARE:
        if (kept.mode == MAKE && !qr.size) break;
        if (kept.mode == SCAN) words(t, sizeof t);
        if (kept.mode == MAKE ? share_code(a) : capk_share_text(a, t)) capk_toast(a, "Sharing failed");
        break;
    case MAKE_QR:
        use_text(a, kept.text);
        set_mode(a, MAKE);
        break;
    case PASTE: capk_edit_do(a, &edit, CAPK_PASTE); break;
    case CLEAR:
        *kept.typed = 0;
        capk_edit_select(a, &edit, 0, 0);
        typed_changed(a);
        break;
    }
}

/* ------------------------------------------------------------------ drawing */

typedef struct { uint32_t bg, bar, ink, soft, key, key_on, on_ink, mark, field; } palette;
static const palette light = {
    RGB(238, 240, 246), RGB(250, 251, 253), RGB(26, 30, 44), RGB(98, 106, 126), RGB(214, 219, 232),
    RGB(52, 74, 150), RGB(255, 255, 255), RGB(30, 200, 150), RGB(255, 255, 255),
};
static const palette dark = {
    RGB(14, 16, 22), RGB(24, 27, 37), RGB(232, 235, 244), RGB(146, 154, 176), RGB(48, 54, 74),
    RGB(116, 144, 232), RGB(10, 14, 26), RGB(90, 230, 180), RGB(30, 34, 46),
};

static const capk_canvas *picture(capk_app *a)
{
    if (still.px) return &still;
    return capk_camera_state(a) == CAPK_CAMERA_ON ? capk_camera_frame(a) : NULL;
}

/* where code i's outline goes; 0 if it is of a picture of another shape, before a turn */
static int outline(capk_app *a, int i, spot at[4])
{
    const capk_canvas *f = picture(a);
    if (!f || f->w != seen_w || f->h != seen_h) return 0;
    capk_box v = capk_fit(view_box(a), f->w, f->h, 0);
    for (int k = 0; k < 4; k++)
        at[k] = (spot){ (float)v.x + seen[i].at[k].x * (float)v.w / (float)f->w,
                        (float)v.y + seen[i].at[k].y * (float)v.h / (float)f->h };
    return 1;
}

static void draw_picture(capk_app *a, capk_canvas *c, const palette *p)
{
    capk_box v = view_box(a);
    const capk_canvas *f = picture(a);
    int s = scale(a), st = still.px ? CAPK_CAMERA_ON : capk_camera_state(a);
    if (!f) {
        const char *say = st == CAPK_CAMERA_WAITING ? "ALLOW THE CAMERA TO SCAN"
                          : st == CAPK_CAMERA_BUSY ? "ANOTHER APP HAS THE CAMERA"
                          : st == CAPK_CAMERA_FAILED ? (capk_camera_count(a) ? "THE CAMERA FAILED" : "NO CAMERA")
                          : "STARTING";
        capk_box t = { v.x, v.y + v.h / 2 - 20 * s, v.w, 7 * s };
        capk_text_center(c, t, capk_text_fit(s, 1, v.w - 2 * margin(a), say), p->ink, say);
        if (st == CAPK_CAMERA_WAITING) capk_button(c, middle_button(a), s, p->key_on, p->on_ink, "ALLOW");
        return;
    }
    capk_box at = capk_fit(v, f->w, f->h, 0);
    capk_image_draw(c, f, at.x, at.y, at.w, at.h);
    if (!still.px) start_look(f, look.negative);
    for (int i = 0; i < nseen; i++) {
        spot q[4];
        if (!outline(a, i, q)) break;
        for (int k = 0; k < 4; k++)
            capk_line(c, (int)q[k].x, (int)q[k].y, (int)q[(k + 1) % 4].x, (int)q[(k + 1) % 4].y,
                      capk_dp(a, i == chosen ? 5 : 2), p->mark);
    }
    if (still.px) capk_button(c, camera_button(a), s, p->key_on, p->on_ink, "CAMERA");
}

/* s in b; what does not fit ends in "..." */
static void draw_text(capk_canvas *c, capk_box b, int px, uint32_t color, const char *s)
{
    static char cut[CODE_TEXT + 4];
    const char *end = capk_font_wrap(NULL, font, b, px, color, s, NULL, NULL);
    if (*end) {
        size_t n = (size_t)(end - s);
        n = n > 4 ? capk_utf8_start(s, n - 4) : 0;
        memcpy(cut, s, n);
        strcpy(cut + n, "...");
        s = cut;
    }
    capk_font_wrap(c, font, b, px, color, s, NULL, NULL);
}

static void draw_panel(capk_app *a, capk_canvas *c, const palette *p)
{
    capk_box b = panel_box(a), t = capk_inset(b, margin(a));
    int s = scale(a), small = s * 3 / 4 > 0 ? s * 3 / 4 : 1, px = capk_dp(a, 16);
    capk_rect(c, b.x, b.y, b.w, b.h, p->bar);
    if (kept.kind < 0) {
        draw_text(c, t, px, p->soft, still.px && looked ? "There is no code in this picture that can be read."
                  : "Point the camera at a QR code or a barcode.");
        return;
    }
    char to[CODE_TEXT + 9];
    static char says[CODE_TEXT + 40];
    int wifi = words(says, sizeof says);
    snprintf(says, sizeof says, "%s%s", code_name(kept.kind), wifi ? ", WI-FI" : address(to, sizeof to) ? ", A LINK" : "");
    capk_text(c, t.x, t.y, small, p->soft, says);
    int used = 7 * small + capk_dp(a, 8);
    t.y += used;
    t.h = row_of(a, b).y - capk_dp(a, 8) - t.y;
    words(says, sizeof says);
    if (!strchr(kept.text, '\n')) capk__ui_note(t, kept.text);      /* for the device test */
    draw_text(c, t, px, p->ink, says);
    capk_access(c, b, CAPK_TEXT, NULL);
    capk_access_is(CAPK_LIVE, NULL);
}

static void draw_make(capk_app *a, capk_canvas *c, const palette *p)
{
    capk_box f = typed_frame(a), q = code_side(a);
    int px = capk_dp(a, 16);
    capk_rect(c, f.x, f.y, f.w, f.h, p->field);
    edit.font = font;
    edit.px = px;
    if (!*kept.typed && !a->keyboard_up)
        capk_font_cut(c, font, typed_box(a).x, typed_box(a).y, typed_box(a).w, px, p->soft, "Text or an address");
    capk_edit_draw(a, c, &edit, p->ink, p->key_on, a->keyboard_up);
    if (too_long) capk_font_wrap(c, font, q, px, p->ink, "That is too long for a QR code.", NULL, NULL);
    else if (qr.size && !capk_qr_draw(c, &qr, q).w)
        capk_font_wrap(c, font, q, px, p->ink, a->keyboard_up ? "Close the keyboard to see the code."
                       : "The code has more squares than fit here.", NULL, NULL);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    int s = scale(a), what[IN_ROW];
    capk_clear(c, p->bg);
    capk_rect(c, 0, 0, c->w, a->safe_top + bar_h(a), p->bar);
    for (int i = 0; i < 2; i++) {
        capk_button(c, tab_box(a, i), s, kept.mode == i ? p->key_on : p->key, kept.mode == i ? p->on_ink : p->ink,
                    i == SCAN ? "SCAN" : "MAKE");
        capk_access_is(kept.mode == i ? CAPK_CHOSEN : 0, NULL);
    }
    capk_theme_button(c, a, theme_box(a), s, p->key, p->ink);
    if (kept.mode == SCAN) {
        draw_picture(a, c, p);
        draw_panel(a, c, p);
    } else draw_make(a, c, p);
    capk_box row;
    int n = buttons(a, &row, what);
    for (int i = 0; i < n; i++) {
        capk_box b = capk_cell(row, i, n, capk_dp(a, 8));
        int on = what[i] == OPEN;
        capk_button_fit(c, a, b, s, on ? p->key_on : p->key, on ? p->on_ink : p->ink, labels[what[i]]);
    }
    if (kept.mode == MAKE) capk_edit_over(a, c, &edit, p->key_on);
}

/* ------------------------------------------------------------------ input */

static void to_camera(capk_app *a) { capk_image_free(&still); set_mode(a, SCAN); }

int app_input(capk_app *a, const AInputEvent *e)
{
    if (kept.mode == MAKE && capk_edit_input(a, &edit, e)) return 1;
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        if (AKeyEvent_getKeyCode(e) != AKEYCODE_BACK || (kept.mode == SCAN && !still.px)) return 0;
        if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_UP) {
            if (kept.mode == MAKE) set_mode(a, SCAN);
            else to_camera(a);
        }
        return 1;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    if ((AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN) return 1;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    if (capk_inside(theme_box(a), x, y)) { capk_set_theme(a, a->theme + 1); return 1; }
    for (int i = 0; i < 2; i++)
        if (capk_inside(tab_box(a, i), x, y)) { if (kept.mode != i) set_mode(a, i); return 1; }
    capk_box row;
    int what[IN_ROW], n = buttons(a, &row, what);
    for (int i = 0; i < n; i++)
        if (capk_inside(capk_cell(row, i, n, capk_dp(a, 8)), x, y)) { press(a, what[i]); return 1; }
    if (kept.mode == MAKE) return 1;
    if (still.px && capk_inside(camera_button(a), x, y)) to_camera(a);
    else if (!still.px && capk_camera_state(a) == CAPK_CAMERA_WAITING && capk_inside(middle_button(a), x, y))
        capk_permission(a, PERM, 1);
    /* another of the codes in the picture: while a look is going on, what it says is known after that */
    for (int i = 0; i < nseen; i++) {
        spot q[4];
        if (!outline(a, i, q)) break;
        float x0 = 1e9f, x1 = 0, y0 = 1e9f, y1 = 0;
        for (int k = 0; k < 4; k++) {
            x0 = q[k].x < x0 ? q[k].x : x0;
            x1 = q[k].x > x1 ? q[k].x : x1;
            y0 = q[k].y < y0 ? q[k].y : y0;
            y1 = q[k].y > y1 ? q[k].y : y1;
        }
        if (x < x0 || x > x1 || y < y0 || y > y1) continue;
        if (look.busy) {
            tap = 1;
            tapped = (spot){ (seen[i].at[0].x + seen[i].at[2].x) / 2, (seen[i].at[0].y + seen[i].at[2].y) / 2 };
        } else choose(i);
        capk_redraw(a);
        break;
    }
    return 1;
}
