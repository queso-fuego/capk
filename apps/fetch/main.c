/* fetch: type an http:// or https:// address, GO fetches it with capk_http_get and shows the
 * response, the body or the headers, scrolled by dragging, with the TLS protocol for https.
 * A body whose Content-Type is an image is decoded (capk_anim_open) and shown as the
 * picture, played if it is animated. Redirects are followed; OPEN hands the address to the
 * browser. GET at the top switches to POST, which sends what is typed in a second field: JSON if
 * it starts as that does, or else a form, as name=value&other=value. */
#include "capk.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_URL 1024
#define MAX_SHOWN (256 << 10)           /* bytes of a body to show */
#define MAX_REDIRECTS 5
#define MAX_FIELDS 32
#define MAX_PICTURE 2048                /* a bigger image is decoded smaller */

static struct {                        /* survives a restart: see capk_keep */
    char url[MAX_URL];
    int fetched;                        /* GO was tapped: fetch the page again on a restart */
    int show_headers;
    int scroll;                         /* lines scrolled past */
    int post;                           /* send data, and not only get */
    char data[4096];
} kept = { .url = "https://example.com/" };
static size_t url_len;
static capk_edit edit, data_edit;       /* the address and the data, as they are typed */
static capk_edit *typing = &edit;       /* the one that the keyboard is for */
static unsigned gen;                    /* the request whose response is wanted */
static int loading, redirects;
static char status[200] = "TAP GO TO FETCH THE ADDRESS";
static char *body, *headers;            /* what is shown, cleaned up for the 5x7 font */
static capk_anim *anim;                 /* the body, if it is an image (NULL if not) */
static capk_canvas picture;             /* its frame, which the next is decoded into */
static int restored_scroll;             /* where to scroll when the page comes back */
static int total_lines, lines_width = -1;
static float drag_y;
static int drag_lines, dragging;

/* ------------------------------------------------------------------ layout */

static int scale(capk_app *a) { return capk_dp(a, 2.5f); }
static int bar_h(capk_app *a) { return capk_dp(a, 48); }
static int margin(capk_app *a) { return capk_dp(a, 8); }
static capk_box url_box(capk_app *a)
{
    capk_box s = capk_inset(capk_safe(a), margin(a));
    capk_box b = { s.x, s.y + bar_h(a), s.w, capk_dp(a, 44) };
    return b;
}
static capk_box field_box(capk_app *a)          /* the data's, only for POST */
{
    capk_box u = url_box(a);
    if (kept.post) { u.y += u.h + margin(a); u.h = capk_dp(a, 80); }
    return u;
}
static capk_box button(capk_app *a, int i)      /* 0 go, 1 headers/body, 2 open */
{
    capk_box u = field_box(a), row = { u.x, u.y + u.h + margin(a), u.w, capk_dp(a, 44) };
    return capk_cell(row, i, 3, margin(a));
}
static capk_box status_box(capk_app *a)
{
    capk_box b = button(a, 0), u = url_box(a);
    capk_box s = { u.x, b.y + b.h + margin(a), u.w, 2 * CAPK_LINE * scale(a) };
    return s;
}
static capk_box text_box(capk_app *a)
{
    capk_box s = status_box(a), in = capk_inset(capk_safe(a), margin(a));
    int y = s.y + s.h + margin(a);
    capk_box b = { s.x, y, s.w, in.y + in.h - y };
    return b;
}

/* ------------------------------------------------------------------ the response */

/* a copy for showing: "\r\n" to "\n", tabs and other control bytes to spaces */
static char *clean(const char *s, size_t n)
{
    if (n > MAX_SHOWN) n = MAX_SHOWN;
    char *d = malloc(n + 1), *p = d;
    if (!d) return NULL;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '\r' && i + 1 < n && s[i + 1] == '\n') continue;
        *p++ = ch == '\n' || ch >= 32 ? (char)ch : ' ';
    }
    *p = 0;
    return d;
}

static void fetch(capk_app *a, const char *address, int post);
static int posting;                     /* the request is a POST */

static void on_response(capk_app *a, void *user, const capk_http_response *r)
{
    if ((unsigned)(uintptr_t)user != gen) return;      /* an older request: GO was tapped again */
    char where[MAX_URL] = "";
    if (r->status >= 300 && r->status < 400 && capk_http_header(r, "Location", where, sizeof where)) {
        if (!strncmp(where, "/", 1) && strncmp(where, "//", 2)) {   /* same server */
            const char *host = strstr(r->url, "://") + 3, *end = strchr(host, '/');
            int n = end ? (int)(end - r->url) : (int)strlen(r->url);
            char full[MAX_URL];
            snprintf(full, sizeof full, "%.*s%s", n, r->url, where);
            snprintf(where, sizeof where, "%s", full);
        }
        if ((!strncmp(where, "http://", 7) || !strncmp(where, "https://", 8))
            && !(posting && r->status >= 307) && redirects++ < MAX_REDIRECTS) {
            /* the page after a POST is a GET's; 307 and 308 ask for the data once more, at another address,
               which is left to the user */
            snprintf(kept.url, sizeof kept.url, "%s", where);
            url_len = strlen(kept.url);
            edit.cur = edit.sel = (int)url_len;
            fetch(a, kept.url, 0);
            return;
        }
    }
    loading = 0;
    free(body); free(headers);
    capk_anim_close(anim);
    anim = NULL;
    picture = (capk_canvas){ NULL, 0, 0, 0 };
    body = clean(r->body, r->size);
    headers = clean(r->headers, strlen(r->headers));
    kept.scroll = restored_scroll;      /* 0 but on a restart */
    restored_scroll = 0;
    lines_width = -1;
    if (r->error) {
        snprintf(status, sizeof status, "%s", r->error);
    } else {
        char type[64] = "";
        capk_http_header(r, "Content-Type", type, sizeof type);
        const char *reason = strchr(r->headers, ' ');
        reason = reason ? strchr(reason + 1, ' ') : NULL;
        int rn = reason ? (int)strcspn(reason + 1, "\r\n") : 0;
        snprintf(status, sizeof status, "%d %.*s  %zu BYTES  %d MS\n%.*s%s%s", r->status, rn,
                 reason ? reason + 1 : "", r->size, r->ms, r->tls ? (int)strcspn(r->tls, " ") : 0,
                 r->tls ? r->tls : "", r->tls ? "  " : "", type);
        static const char image[] = "image/";
        int is_image = 1;
        for (int i = 0; image[i]; i++) is_image &= tolower((unsigned char)type[i]) == image[i];
        if (is_image && (anim = capk_anim_open(a, r->body, r->size, MAX_PICTURE, MAX_PICTURE))) {
            picture = *capk_anim_frame(anim);
            LOGI("fetch: image %dx%d%s", picture.w, picture.h, capk_anim_animated(anim) ? ", animated" : "");
            size_t n = strlen(status);
            snprintf(status + n, sizeof status - n, "  %dx%d", picture.w, picture.h);
        }
    }
    capk_redraw(a);
}

/* the data as it is to be sent: JSON as it is, or name=value&... cut into fields, in d */
static int ask(capk_app *a, const char *address, char *d, void *user)
{
    capk_http_request q = { .body = d, .size = strlen(d), .type = "application/json" };
    capk_http_field f[MAX_FIELDS];
    if (d[strspn(d, " \n")] != '{' && d[strspn(d, " \n")] != '[') {
        int n = 0;
        for (char *p = d, *next; p && *p; p = next) {
            if ((next = strchr(p, '&'))) *next++ = 0;
            if (!*p) continue;
            if (n == MAX_FIELDS) return -1;
            char *value = strchr(p, '=');
            if (value) *value++ = 0;
            f[n++] = (capk_http_field){ .name = p, .value = value };
        }
        q = (capk_http_request){ .method = "POST", .fields = f, .nfields = n };
    }
    return capk_http_send(a, address, &q, on_response, user);
}

static void fetch(capk_app *a, const char *address, int post)
{
    loading = 1;
    posting = post;
    char data[sizeof kept.data];
    memcpy(data, kept.data, sizeof data);
    snprintf(status, sizeof status, "%s %s", post ? "SENDING TO" : "LOADING", address);
    void *user = (void *)(uintptr_t)++gen;
    if (post ? ask(a, address, data, user) : capk_http_get(a, address, on_response, user)) {
        loading = 0;
        snprintf(status, sizeof status, "COULD NOT START THE REQUEST");
    }
    capk_redraw(a);
}

static void go(capk_app *a)
{
    if (!url_len) { snprintf(status, sizeof status, "TYPE AN ADDRESS FIRST"); capk_redraw(a); return; }
    if (!strstr(kept.url, "://")) {                 /* "example.com" means http://example.com */
        memmove(kept.url + 7, kept.url, url_len + 1 < MAX_URL - 7 ? url_len + 1 : MAX_URL - 8);
        memcpy(kept.url, "http://", 7);
        kept.url[MAX_URL - 1] = 0;
        url_len = strlen(kept.url);
        capk_edit_select(a, &edit, (int)url_len, (int)url_len);
    }
    if (a->keyboard_up) capk_keyboard(a, 0, NULL);
    redirects = 0;
    kept.fetched = !kept.post;                      /* what was sent is not sent again by a restart */
    fetch(a, kept.url, kept.post);
}

/* ------------------------------------------------------------------ editing the address */

static capk_box address_box(capk_app *a) { return capk_inset(url_box(a), margin(a)); }
static void changed(capk_app *a) { (void)a; url_len = strlen(kept.url); }
static capk_edit edit = { .text = kept.url, .size = sizeof kept.url, .box = address_box, .changed = changed,
                          .enter = go, .address = 1 };
static capk_box typed_box(capk_app *a) { return capk_inset(field_box(a), margin(a)); }
static capk_edit data_edit = { .text = kept.data, .size = sizeof kept.data, .box = typed_box, .address = 1 };

/* the keyboard is for the other field now */
static void type_in(capk_app *a, capk_edit *e)
{
    if (typing == e) return;
    capk_edit_select(a, typing, typing->cur, typing->cur);
    typing = e;
    if (a->keyboard_up) capk_keyboard(a, 1, e);
}

/* ------------------------------------------------------------------ draw */

void app_init(capk_app *a)
{
    if (capk_keep(a, &kept, sizeof kept)) {
        kept.url[MAX_URL - 1] = 0;
        kept.data[sizeof kept.data - 1] = 0;
        if (kept.fetched) {                     /* the page was not kept: fetch it again */
            restored_scroll = kept.scroll;
            redirects = 0;
            fetch(a, kept.url, 0);
        }
    }
    url_len = strlen(kept.url);
    edit.cur = edit.sel = (int)url_len;
    data_edit.cur = data_edit.sel = (int)strlen(kept.data);
    edit.follow = data_edit.follow = 1;
}

/* the text after n wrapped lines */
static const char *skip_lines(capk_box t, int s, const char *text, int n)
{
    if (n <= 0) return text;
    capk_box b = { t.x, 0, t.w, (n - 1) * CAPK_LINE * s + 7 * s };
    return capk_text_wrap(NULL, b, s, 0, text, NULL, NULL);
}

static int visible_lines(capk_app *a) { return (text_box(a).h - 7 * scale(a)) / (CAPK_LINE * scale(a)) + 1; }

static capk_box theme_box(capk_app *a)
{
    return capk_theme_box(a, scale(a), bar_h(a), margin(a), capk_dp(a, 6));
}

static capk_box method_box(capk_app *a)
{
    capk_box b = theme_box(a);
    b.w = capk_text_width(scale(a), "POST") + 2 * capk_dp(a, 8);
    b.x -= b.w + margin(a);
    return b;
}

/* the colors, light and dark */
typedef struct {
    uint32_t bg, bar, bar_key, field, field_on, line, ink, key, status, page, empty, thumb;
} palette;
static const palette light = {
    RGB(236, 239, 244), RGB(50, 90, 170), RGB(76, 114, 190), RGB(250, 251, 253),
    RGB(255, 255, 255), RGB(190, 196, 206), RGB(30, 30, 30), RGB(205, 210, 220),
    RGB(70, 76, 90), RGB(255, 255, 255), RGB(150, 150, 155), RGB(160, 166, 178),
};
static const palette dark = {
    RGB(20, 23, 30), RGB(36, 64, 124), RGB(56, 86, 150), RGB(34, 38, 48),
    RGB(42, 47, 60), RGB(70, 76, 90), RGB(225, 230, 240), RGB(48, 54, 68),
    RGB(150, 158, 175), RGB(28, 32, 40), RGB(110, 114, 124), RGB(90, 96, 110),
};

static void draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    int s = scale(a), m = margin(a);
    capk_clear(c, p->bg);
    int under = a->dark ? 0 : a->safe_top;    /* light: the status bar's dark icons on bg */
    capk_rect(c, 0, under, c->w, a->safe_top + bar_h(a) - under, p->bar);
    capk_text(c, a->safe_left + m, a->safe_top + (bar_h(a) - 7 * s) / 2, s, RGB(255, 255, 255),
              loading ? "FETCH ..." : "FETCH");
    capk_theme_button(c, a, theme_box(a), s, p->bar_key, RGB(255, 255, 255));

    capk_button(c, method_box(a), s, p->bar_key, RGB(255, 255, 255), kept.post ? "POST" : "GET");

    for (int i = 0; i <= kept.post; i++) {
        capk_edit *e = i ? &data_edit : &edit;
        capk_box u = i ? field_box(a) : url_box(a), in = e->box(a);
        int on = a->keyboard_up && typing == e;
        capk_rect(c, u.x, u.y, u.w, u.h, on ? p->field_on : p->field);
        capk_rect(c, u.x, u.y + u.h - capk_dp(a, 2), u.w, capk_dp(a, 2), on ? light.bar : p->line);
        e->px = 9 * s;                          /* the 5x7 font at scale s */
        capk_edit_draw(a, c, e, p->ink, RGB(220, 60, 60), on);
        if (i && !*kept.data && !on) capk_text_wrap(c, in, s, p->empty, "name=value&... or JSON", NULL, NULL);
    }

    capk_button(c, button(a, 0), s, light.bar, RGB(255, 255, 255), "GO");
    capk_button(c, button(a, 1), s, p->key, p->ink, kept.show_headers ? "BODY" : "HEADERS");
    capk_button(c, button(a, 2), s, p->key, p->ink, "OPEN");
    capk_text_wrap(c, status_box(a), s, p->status, status, NULL, NULL);

    /* the response, scrolled */
    capk_box t = text_box(a);
    capk_rect(c, t.x, t.y, t.w, t.h, p->page);
    const char *text = kept.show_headers ? headers : body;
    if (!text) return;
    capk_box tin = capk_inset(t, capk_dp(a, 4));
    if (!kept.show_headers && picture.px) {        /* the picture: smaller to fit, never above its size in dp */
        float k = a->dpi / 160.0f, kx = (float)tin.w / picture.w, ky = (float)tin.h / picture.h;
        if (kx < k) k = kx;
        if (ky < k) k = ky;
        int w = (int)(picture.w * k + 0.5f), h = (int)(picture.h * k + 0.5f);
        capk_anim_frame(anim);
        capk_image_draw(c, &picture, tin.x + (tin.w - w) / 2, tin.y + (tin.h - h) / 2, w, h);
        return;
    }
    if (lines_width != tin.w) {                    /* count the lines once per text and width */
        int cy;
        capk_box all = { tin.x, 0, tin.w, 1 << 30 };
        capk_text_wrap(NULL, all, s, 0, text, NULL, &cy);
        total_lines = cy / (CAPK_LINE * s) + 1;
        lines_width = tin.w;
    }
    int max_scroll = total_lines - visible_lines(a) + 1;
    if (kept.scroll > max_scroll) kept.scroll = max_scroll;
    if (kept.scroll < 0) kept.scroll = 0;
    if (!*text) { capk_text(c, tin.x, tin.y, s, p->empty, "(EMPTY)"); return; }
    capk_text_wrap(c, tin, s, p->ink, skip_lines(tin, s, text, kept.scroll), NULL, NULL);
    capk_access_list(c, t, (float)(kept.scroll * CAPK_LINE * s), (float)(max_scroll * CAPK_LINE * s));
    if (total_lines > visible_lines(a)) {          /* a scroll bar */
        int h = t.h * visible_lines(a) / total_lines, w = capk_dp(a, 3);
        if (h < capk_dp(a, 16)) h = capk_dp(a, 16);
        int y = t.y + (t.h - h) * kept.scroll / (max_scroll > 0 ? max_scroll : 1);
        capk_rect(c, t.x + t.w - w, y, w, h, p->thumb);
    }
}

void app_draw(capk_app *a, capk_canvas *c)
{
    draw(a, c);
    capk_edit_over(a, c, typing, RGB(220, 60, 60));
}

/* ------------------------------------------------------------------ input */

static void press(capk_app *a, int i)
{
    if (i == 0) go(a);
    else if (i == 1) { kept.show_headers = !kept.show_headers; kept.scroll = 0; lines_width = -1; }
    else if (capk_open_url(a, kept.url)) capk_toast(a, "No app opens that address");
    capk_redraw(a);
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (capk_edit_input(a, typing, e)) return 1;
    if (kept.post && AInputEvent_getType(e) == AINPUT_EVENT_TYPE_MOTION
        && (AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) == AMOTION_EVENT_ACTION_DOWN) {
        capk_edit *other = typing == &edit ? &data_edit : &edit;
        if (capk_inside(other->box(a), AMotionEvent_getX(e, 0), AMotionEvent_getY(e, 0))) {
            type_in(a, other);
            return capk_edit_input(a, typing, e);
        }
    }
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        int code = AKeyEvent_getKeyCode(e), action = AKeyEvent_getAction(e);
        if (code == AKEYCODE_BACK) {               /* back hides the keyboard first */
            if (!a->keyboard_up) return 0;
            if (action == AKEY_EVENT_ACTION_UP) { capk_keyboard(a, 0, NULL); capk_redraw(a); }
            return 1;
        }
        return 0;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    if (action == AMOTION_EVENT_ACTION_DOWN) {
        dragging = 0;
        if (capk_inside(theme_box(a), x, y)) { capk_set_theme(a, a->theme + 1); return 1; }
        if (capk_inside(method_box(a), x, y)) {
            kept.post = !kept.post;
            type_in(a, kept.post ? &data_edit : &edit);
            capk_redraw(a);
            return 1;
        }
        for (int i = 0; i < 3; i++)
            if (capk_inside(button(a, i), x, y)) { press(a, i); return 1; }
        if (capk_inside(text_box(a), x, y) && (kept.show_headers || !picture.px)) { dragging = 1; drag_y = y; drag_lines = kept.scroll; }
        return 1;
    }
    if (action == AMOTION_EVENT_ACTION_MOVE && dragging) {
        kept.scroll = drag_lines - (int)((y - drag_y) / (CAPK_LINE * scale(a)));
        capk_redraw(a);                            /* app_draw clamps it */
        return 1;
    }
    if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) dragging = 0;
    return 1;
}
