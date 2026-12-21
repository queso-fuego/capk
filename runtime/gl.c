/* GPU drawing: an EGL context on the activity's window, the app's GLES 3 scene, and app_draw's
 * canvas laid over it as a texture. See capk_gl in capk.h.
 *
 * capk.c calls in through capk__gl, which only capk_gl sets, so an app that never calls
 * capk_gl links none of this, nor libEGL and libGLESv3.
 *
 * The display and its config are set up once per process. The context is made at the first
 * frame and kept while windows come and go (home and back), until the activity is destroyed or
 * the context is lost. The canvas is premultiplied R,G,B,A bytes, which is what
 * GL_RGBA / GL_UNSIGNED_BYTE expects, so it uploads as it is. */
#include "capk.h"
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <stdlib.h>
#include <string.h>

static EGLDisplay dpy = EGL_NO_DISPLAY;
static EGLConfig config;
static EGLContext ctx = EGL_NO_CONTEXT;
static EGLSurface surf = EGL_NO_SURFACE;
static ANativeWindow *win;          /* the window surf is for, or will be */
static void (*scene)(capk_app *a, int fresh);
int capk__gl_context;               /* counts the contexts made: what was in an earlier one is gone */
static int fresh;                   /* the next scene call gets fresh = 1 */

/* app_draw's layer: the canvas, its texture, and the program that lays it over the scene */
static uint32_t *ui_px, *ui_old;     /* drawn into; what the texture holds */
static uint8_t *ui_rows, *ui_old_rows;  /* per row of each: not all 0 */
static int ui_w, ui_h;              /* their size, and the texture's */
static GLuint ui_tex, ui_prog, ui_vao;
static int ui_redraws, ui_uploaded; /* for the log */
static double ui_ms;

unsigned capk_gl_program(const char *vertex, const char *fragment)
{
    const char *src[2] = { vertex, fragment };
    static const GLenum type[2] = { GL_VERTEX_SHADER, GL_FRAGMENT_SHADER };
    GLuint sh[2] = { 0, 0 };
    char log[512];
    GLuint p = 0;
    for (int i = 0; i < 2; i++) {
        GLint ok = 0;
        sh[i] = glCreateShader(type[i]);
        glShaderSource(sh[i], 1, &src[i], NULL);
        glCompileShader(sh[i]);
        glGetShaderiv(sh[i], GL_COMPILE_STATUS, &ok);
        if (!ok) {
            glGetShaderInfoLog(sh[i], sizeof log, NULL, log);
            LOGE("gl: the %s shader does not compile: %s", i ? "fragment" : "vertex", log);
            goto done;
        }
    }
    p = glCreateProgram();
    glAttachShader(p, sh[0]);
    glAttachShader(p, sh[1]);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        LOGE("gl: the program does not link: %s", log);
        glDeleteProgram(p);
        p = 0;
    }
done:
    for (int i = 0; i < 2; i++) if (sh[i]) glDeleteShader(sh[i]);   /* the program keeps them */
    return p;
}

/* ------------------------------------------------------------------ context and surface */

static void drop_surface(void)
{
    if (surf == EGL_NO_SURFACE) return;
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, surf);
    surf = EGL_NO_SURFACE;
}

/* the context and all that lives in it: the next frame starts again, fresh */
static void drop_context(void)
{
    drop_surface();
    if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
    ctx = EGL_NO_CONTEXT;
    ui_tex = ui_prog = ui_vao = 0;
    fresh = 1;
}

/* a context, a surface on win, both current; 0 if not */
static int ready(void)
{
    if (!win) return 0;
    static int made;                /* the context is new: say what it is, once */
    if (ctx == EGL_NO_CONTEXT) {
        static const EGLint attr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
        ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, attr);
        if (ctx == EGL_NO_CONTEXT) {
            LOGE("gl: eglCreateContext failed: 0x%x", eglGetError());
            return 0;
        }
        fresh = made = 1;
        capk__gl_context++;
    }
    if (surf == EGL_NO_SURFACE) {
        surf = eglCreateWindowSurface(dpy, config, win, NULL);
        if (surf == EGL_NO_SURFACE) {
            LOGE("gl: eglCreateWindowSurface failed: 0x%x", eglGetError());
            return 0;
        }
        if (!eglMakeCurrent(dpy, surf, surf, ctx)) {
            EGLint e = eglGetError();
            LOGE("gl: eglMakeCurrent failed: 0x%x", e);
            if (e == EGL_CONTEXT_LOST) drop_context();
            else drop_surface();
            return 0;
        }
        LOGI("gl: surface on the window%s", made ? ", new context" : "");
        if (made)
            LOGI("gl: %s, %s", (const char *)glGetString(GL_VERSION),
                 (const char *)glGetString(GL_RENDERER));
        made = 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ app_draw's layer */

static const char ui_vs[] =
    "#version 300 es\n"
    "out highp vec2 uv;\n"
    "void main() {\n"                  /* one triangle over the whole window */
    "    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);\n"
    "    uv = vec2(p.x + 1.0, 1.0 - p.y) * 0.5;\n"   /* the canvas's first row is the top */
    "    gl_Position = vec4(p, 0.0, 1.0);\n"
    "}\n";
static const char ui_fs[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 uv;\n"
    "uniform sampler2D layer;\n"
    "out vec4 color;\n"
    "void main() { color = texture(layer, uv); }\n";

static int row_empty(const uint32_t *p, int w)
{
    uint32_t any = 0;
    for (int i = 0; i < w; i++) any |= p[i];
    return !any;
}

/* row y of the new layer differs from the texture's; sets ui_rows[y] */
static int row_changed(int y)
{
    const uint32_t *n = ui_px + (size_t)y * ui_w, *o = ui_old + (size_t)y * ui_w;
    if (!ui_old_rows[y]) return ui_rows[y] = !row_empty(n, ui_w);
    if (!memcmp(n, o, (size_t)ui_w * 4)) return !(ui_rows[y] = 1);
    ui_rows[y] = !row_empty(n, ui_w);
    return 1;
}

static void free_ui(void)
{
    free(ui_px); free(ui_old); free(ui_rows); free(ui_old_rows);
    ui_px = ui_old = NULL;
    ui_rows = ui_old_rows = NULL;
    ui_w = ui_h = 0;
}

/* app_draw on a cleared canvas, then into ui_tex: all of it the first time, else only the rows
   that changed. Uploading a whole 1080x2400 layer takes some 11 ms on a Pixel 8, most of a
   frame, while a label that changed is a few rows. */
static void draw_ui(capk_app *a)
{
    int64_t t0 = capk_now_ns();
    int w = a->width, h = a->height, full = 0, rows = 0;
    if (w != ui_w || h != ui_h || !ui_px) {
        free_ui();
        ui_px = calloc((size_t)w * h, 4);
        ui_old = calloc((size_t)w * h, 4);
        ui_rows = calloc((size_t)h, 1);
        ui_old_rows = calloc((size_t)h, 1);
        if (!ui_px || !ui_old || !ui_rows || !ui_old_rows) {
            LOGE("gl: no memory for a %dx%d layer", w, h);
            free_ui();
            return;
        }
        ui_w = w;
        ui_h = h;
        ui_redraws = 0;
        full = 1;
    }
    if (!ui_tex) {
        glGenTextures(1, &ui_tex);
        full = 1;
    }
    for (int y = 0; y < h; y++)         /* an older layer: clear the rows it drew on */
        if (ui_rows[y]) { memset(ui_px + (size_t)y * w, 0, (size_t)w * 4); ui_rows[y] = 0; }
    capk_canvas c = { ui_px, w, h, w };
    capk__ui_frame();
    if (capk__access) capk__access->begin(&c);
    app_draw(a, &c);
    if (capk__access) capk__access->end(a, &c);

    glBindTexture(GL_TEXTURE_2D, ui_tex);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    if (full) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, ui_px);
        for (int y = 0; y < h; y++) ui_rows[y] = !row_empty(ui_px + (size_t)y * w, w);
        rows = h;
    } else {
        for (int y = 0, y0 = -1; y <= h; y++) {   /* each run of changed rows */
            int changed = y < h && row_changed(y);
            if (changed && y0 < 0) y0 = y;
            if (!changed && y0 >= 0) {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y0, w, y - y0, GL_RGBA, GL_UNSIGNED_BYTE,
                                ui_px + (size_t)y0 * w);
                rows += y - y0;
                y0 = -1;
            }
        }
    }
    uint32_t *p = ui_px;                /* the texture holds the new layer now */
    ui_px = ui_old;
    ui_old = p;
    uint8_t *r = ui_rows;
    ui_rows = ui_old_rows;
    ui_old_rows = r;
    /* what it costs: the first time at a size, and the average of the next 20 */
    double ms = (double)(capk_now_ns() - t0) / 1e6;
    if (full) LOGI("gl: layer %dx%d drawn and uploaded in %.1f ms", w, h, ms);
    else if (ui_redraws < 20) {
        ui_ms += ms;
        ui_uploaded += rows;
        if (++ui_redraws == 20)
            LOGI("gl: layer redrawn in %.1f ms, %d rows uploaded, on average", ui_ms / 20,
                 ui_uploaded / 20);
    }
    if (full || ui_redraws == 0) ui_ms = 0, ui_uploaded = 0;
}

/* the layer over the scene: premultiplied, so ONE, ONE_MINUS_SRC_ALPHA */
static void lay_ui(capk_app *a)
{
    if (!ui_tex || ui_w != a->width || ui_h != a->height) return;
    if (!ui_prog) {
        static int failed;
        if (failed) return;
        ui_prog = capk_gl_program(ui_vs, ui_fs);
        if (!ui_prog) { failed = 1; return; }
        glGenVertexArrays(1, &ui_vao);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, a->width, a->height);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(ui_prog);
    glBindVertexArray(ui_vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, ui_tex);
    glBindSampler(0, 0);
    glUniform1i(glGetUniformLocation(ui_prog, "layer"), 0);
    /* a layer with nothing on it, as over a video, would still take the GPU the whole screen's pixels */
    if (memchr(ui_old_rows, 1, (size_t)ui_h)) glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* ------------------------------------------------------------------ hooks for capk.c */

static int frame(capk_app *a, int ui)
{
    if (!ready()) return 0;
    EGLint w = 0, h = 0;
    eglQuerySurface(dpy, surf, EGL_WIDTH, &w);
    eglQuerySurface(dpy, surf, EGL_HEIGHT, &h);
    if (w <= 0 || h <= 0) return 0;
    if (w != a->width || h != a->height || w != ui_w || h != ui_h || fresh || !ui_tex) ui = 1;
    a->width = w;
    a->height = h;
    if (ui) draw_ui(a);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w, h);
    int f = fresh;
    fresh = 0;
    scene(a, f);
    lay_ui(a);
    if (!eglSwapBuffers(dpy, surf)) {
        EGLint e = eglGetError();
        LOGE("gl: eglSwapBuffers failed: 0x%x", e);
        if (e == EGL_CONTEXT_LOST) drop_context();
        else drop_surface();
        capk_redraw(a);                 /* try again, with a new context or surface */
    }
    return 1;
}

static void window(capk_app *a, ANativeWindow *w)
{
    (void)a;
    drop_surface();                     /* the one on the old window, if any */
    win = w;
}

static void destroy(void)
{
    drop_context();
    win = NULL;
    free_ui();
}

static const capk__gl_hooks hooks = { frame, window, destroy };

int capk_gl(capk_app *a, void (*fn)(capk_app *a, int fresh))
{
    (void)a;
    if (dpy == EGL_NO_DISPLAY) {
        EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        EGLint major, minor;
        if (d == EGL_NO_DISPLAY || !eglInitialize(d, &major, &minor)) {
            LOGE("gl: no EGL display: 0x%x", eglGetError());
            return -1;
        }
        /* 8-bit red, green and blue, as little alpha as there is, depth and stencil; the
           first such in EGL's order, which puts the fewest bits first after the color */
        static const EGLint want[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE };
        EGLConfig cfg[64];
        EGLint n = 0, best = -1, best_alpha = 99;
        eglChooseConfig(d, want, cfg, 64, &n);
        for (EGLint i = 0; i < n; i++) {
            EGLint r, g, b, al;
            eglGetConfigAttrib(d, cfg[i], EGL_RED_SIZE, &r);
            eglGetConfigAttrib(d, cfg[i], EGL_GREEN_SIZE, &g);
            eglGetConfigAttrib(d, cfg[i], EGL_BLUE_SIZE, &b);
            eglGetConfigAttrib(d, cfg[i], EGL_ALPHA_SIZE, &al);
            if (r == 8 && g == 8 && b == 8 && al < best_alpha) { best = i; best_alpha = al; }
        }
        if (best < 0) {
            LOGE("gl: no GLES 3 config with 8-bit color (%d configs)", n);
            eglTerminate(d);
            return -1;
        }
        config = cfg[best];
        dpy = d;
        LOGI("gl: EGL %d.%d, %d configs, alpha %d bits", major, minor, n, best_alpha);
    }
    scene = fn;
    fresh = 1;
    capk__gl = &hooks;
    return 0;
}
