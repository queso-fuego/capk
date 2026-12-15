/* gltests' shapes: a torus, a cube or a trefoil knot, lit and turning. A drag turns it;
 * SHAPE picks the next one, STOP and SPIN stop and start its turning.
 *
 * The meshes are made once per context, positions and normals in one buffer with an index
 * buffer. The fragment shader lights each pixel (Blinn-Phong, with a rim light), and the
 * scene draws into a 4x multisampled framebuffer: its edges come out smooth. That is resolved
 * by glBlitFramebuffer into a texture, which a full-window triangle puts on the screen. */
#include "scenes.h"
#include <GLES3/gl3.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { TORUS, CUBE, KNOT, NSHAPES };
static const char *const shape_name[NSHAPES] = { "TORUS", "CUBE", "KNOT" };
static const float shape_color[NSHAPES][3] = {
    { 0.92f, 0.42f, 0.32f }, { 0.20f, 0.66f, 0.72f }, { 0.95f, 0.70f, 0.22f },
};
#define RADIUS 1.3f                   /* every shape fits in this sphere */
#define DIST 5.0f                     /* the camera's distance from its middle */

static GLuint prog, vao[NSHAPES], vbo[NSHAPES], ibo[NSHAPES];
static int nindex[NSHAPES];
static GLint u_mvp, u_turn, u_shift, u_color;
static GLuint copy_prog, copy_vao;    /* puts the resolved picture on the screen */
static GLint u_picture;
static GLuint ms_fbo, ms_color, ms_depth, res_fbo, res_tex;   /* multisampled, resolved */
static int fbo_w, fbo_h, samples;
static float last_t = -1;

static const char vs[] =
    "#version 300 es\n"
    "layout(location = 0) in vec3 pos;\n"
    "layout(location = 1) in vec3 normal;\n"
    "uniform mat4 mvp;\n"
    "uniform mat3 turn;\n"
    "uniform float shift;\n"         /* the camera's distance: eye space is turn * pos - z */
    "out vec3 n, eye;\n"
    "void main() {\n"
    "    n = turn * normal;\n"
    "    eye = turn * pos - vec3(0.0, 0.0, shift);\n"
    "    gl_Position = mvp * vec4(pos, 1.0);\n"
    "}\n";

static const char fs[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec3 n, eye;\n"
    "uniform vec3 color;\n"
    "out vec4 frag;\n"
    "void main() {\n"
    "    vec3 N = normalize(n), V = normalize(-eye);\n"
    "    if (dot(N, V) < 0.0) N = -N;\n"  /* the inside of an open mesh, if seen */
    "    vec3 L = normalize(vec3(-0.45, 0.7, 0.55)), H = normalize(L + V);\n"
    "    float diffuse = max(dot(N, L), 0.0);\n"
    "    float fill = max(dot(N, normalize(vec3(0.6, -0.3, 0.4))), 0.0) * 0.25;\n"
    "    float spec = pow(max(dot(N, H), 0.0), 60.0) * 0.6;\n"
    "    float rim = pow(1.0 - max(dot(N, V), 0.0), 3.0) * 0.35;\n"
    "    vec3 c = color * (0.12 + 0.85 * diffuse + fill) + vec3(spec) + vec3(rim);\n"
    "    frag = vec4(pow(c, vec3(1.0 / 1.1)), 1.0);\n"
    "}\n";

static const char copy_vs[] =
    "#version 300 es\n"
    "out highp vec2 uv;\n"
    "void main() {\n"
    "    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);\n"
    "    uv = (p + 1.0) * 0.5;\n"
    "    gl_Position = vec4(p, 0.0, 1.0);\n"
    "}\n";

static const char copy_fs[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 uv;\n"
    "uniform sampler2D picture;\n"
    "out vec4 color;\n"
    "void main() { color = texture(picture, uv); }\n";

/* ------------------------------------------------------------------ meshes */

typedef struct { float *v; unsigned *i; int nv, ni; } mesh;   /* v: x y z nx ny nz */

/* a grid of (nu + 1) x (nv + 1) vertices, as two triangles per square: the caller fills v */
static int grid(mesh *m, int nu, int nv)
{
    m->nv = (nu + 1) * (nv + 1);
    m->ni = nu * nv * 6;
    m->v = malloc(sizeof *m->v * 6 * m->nv);
    m->i = malloc(sizeof *m->i * m->ni);
    if (!m->v || !m->i) return -1;
    unsigned *p = m->i;
    for (int u = 0; u < nu; u++)
        for (int v = 0; v < nv; v++) {
            unsigned a = u * (nv + 1) + v, b = a + nv + 1;
            *p++ = a; *p++ = b; *p++ = a + 1;
            *p++ = a + 1; *p++ = b; *p++ = b + 1;
        }
    return 0;
}

static void put(float *v, float x, float y, float z, float nx, float ny, float nz)
{
    v[0] = x; v[1] = y; v[2] = z; v[3] = nx; v[4] = ny; v[5] = nz;
}

static void normalize(float *v)
{
    float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 0) { v[0] /= l; v[1] /= l; v[2] /= l; }
}

static void cross(const float *a, const float *b, float *c)
{
    c[0] = a[1] * b[2] - a[2] * b[1];
    c[1] = a[2] * b[0] - a[0] * b[2];
    c[2] = a[0] * b[1] - a[1] * b[0];
}

static int torus(mesh *m)
{
    const int nu = 96, nv = 48;
    const float R = 0.92f, r = 0.38f, tau = 6.2831853f;
    if (grid(m, nu, nv)) return -1;
    for (int u = 0; u <= nu; u++)
        for (int v = 0; v <= nv; v++) {
            float a = tau * u / nu, b = tau * v / nv;
            float cx = cosf(a), cy = sinf(a), k = R + r * cosf(b);
            put(m->v + 6 * (u * (nv + 1) + v), k * cx, k * cy, r * sinf(b),
                cosf(b) * cx, cosf(b) * cy, sinf(b));
        }
    return 0;
}

/* a tube around the trefoil (sin t + 2 sin 2t, cos t - 2 cos 2t, -sin 3t), whose curvature
   is never 0: the Frenet frame turns smoothly all the way round */
static int knot(mesh *m)
{
    const int nu = 320, nv = 24;
    const float s = 0.38f, r = 0.16f, tau = 6.2831853f;
    if (grid(m, nu, nv)) return -1;
    for (int u = 0; u <= nu; u++) {
        float t = tau * u / nu;
        float c[3] = { sinf(t) + 2 * sinf(2 * t), cosf(t) - 2 * cosf(2 * t), -sinf(3 * t) };
        float d1[3] = { cosf(t) + 4 * cosf(2 * t), -sinf(t) + 4 * sinf(2 * t), -3 * cosf(3 * t) };
        float d2[3] = { -sinf(t) - 8 * sinf(2 * t), -cosf(t) + 8 * cosf(2 * t), 9 * sinf(3 * t) };
        float B[3], N[3];
        cross(d1, d2, B);
        normalize(B);
        normalize(d1);
        cross(B, d1, N);
        for (int v = 0; v <= nv; v++) {
            float a = tau * v / nv, ca = cosf(a), sa = sinf(a);
            float n[3] = { ca * N[0] + sa * B[0], ca * N[1] + sa * B[1], ca * N[2] + sa * B[2] };
            put(m->v + 6 * (u * (nv + 1) + v), s * c[0] + r * n[0], s * c[1] + r * n[1],
                s * c[2] + r * n[2], n[0], n[1], n[2]);
        }
    }
    return 0;
}

/* six faces of four vertices each, so that each face has its own normal */
static int cube(mesh *m)
{
    const float h = 0.75f;
    m->nv = 24;
    m->ni = 36;
    m->v = malloc(sizeof *m->v * 6 * m->nv);
    m->i = malloc(sizeof *m->i * m->ni);
    if (!m->v || !m->i) return -1;
    for (int f = 0; f < 6; f++) {
        int axis = f / 2;
        float sign = f % 2 ? -1.0f : 1.0f;
        for (int k = 0; k < 4; k++) {
            float p[3], n[3] = { 0, 0, 0 };
            p[axis] = sign * h;
            p[(axis + 1) % 3] = (k & 1 ? h : -h);
            p[(axis + 2) % 3] = (k & 2 ? h : -h);
            n[axis] = sign;
            put(m->v + 6 * (4 * f + k), p[0], p[1], p[2], n[0], n[1], n[2]);
        }
        static const int quad[6] = { 0, 1, 2, 2, 1, 3 };
        for (int k = 0; k < 6; k++) m->i[6 * f + k] = 4 * f + quad[k];
    }
    return 0;
}

static void upload(int s, mesh *m)
{
    glGenVertexArrays(1, &vao[s]);
    glGenBuffers(1, &vbo[s]);
    glGenBuffers(1, &ibo[s]);
    glBindVertexArray(vao[s]);
    glBindBuffer(GL_ARRAY_BUFFER, vbo[s]);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof *m->v * 6 * m->nv), m->v, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo[s]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof *m->i * m->ni), m->i,
                 GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void *)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float),
                          (void *)(3 * sizeof(float)));
    glBindVertexArray(0);
    nindex[s] = m->ni;
}

/* ------------------------------------------------------------------ turning */

static void identity(float *r)
{
    memset(r, 0, 9 * sizeof *r);
    r[0] = r[4] = r[8] = 1;
}

/* r = rotation by angle around the unit axis (x, y, z), then r */
static void turn_by(float *r, float x, float y, float z, float angle)
{
    float c = cosf(angle), s = sinf(angle), k = 1 - c;
    float q[9] = { c + x * x * k, y * x * k + z * s, z * x * k - y * s,
                   x * y * k - z * s, c + y * y * k, z * y * k + x * s,
                   x * z * k + y * s, y * z * k - x * s, c + z * z * k };
    float o[9];
    for (int col = 0; col < 3; col++)
        for (int row = 0; row < 3; row++)
            o[col * 3 + row] = q[row] * r[col * 3] + q[3 + row] * r[col * 3 + 1]
                               + q[6 + row] * r[col * 3 + 2];
    /* keep it a rotation: the columns made unit length and square to each other again */
    normalize(o);
    float d = o[0] * o[3] + o[1] * o[4] + o[2] * o[5];
    for (int i = 0; i < 3; i++) o[3 + i] -= d * o[i];
    normalize(o + 3);
    cross(o, o + 3, o + 6);
    memcpy(r, o, sizeof o);
}

/* ------------------------------------------------------------------ the scene */

static void init(capk_app *a)
{
    (void)a;
    if (kept.shape < 0 || kept.shape >= NSHAPES) kept.shape = TORUS;
    float det = 0;
    for (int i = 0; i < 9; i++) det += kept.turn[i] * kept.turn[i];
    if (!(det > 2.9f && det < 3.1f)) {          /* not kept: tilted a little toward the eye */
        identity(kept.turn);
        turn_by(kept.turn, 1, 0, 0, -0.6f);
        kept.spin = 1;
    }
    last_t = -1;
}

static void fresh(capk_app *a)
{
    (void)a;
    prog = capk_gl_program(vs, fs);
    u_mvp = glGetUniformLocation(prog, "mvp");
    u_turn = glGetUniformLocation(prog, "turn");
    u_shift = glGetUniformLocation(prog, "shift");
    u_color = glGetUniformLocation(prog, "color");
    copy_prog = capk_gl_program(copy_vs, copy_fs);
    u_picture = glGetUniformLocation(copy_prog, "picture");
    glGenVertexArrays(1, &copy_vao);
    int (*make[NSHAPES])(mesh *) = { torus, cube, knot };
    for (int s = 0; s < NSHAPES; s++) {
        mesh m = { NULL, NULL, 0, 0 };
        if (make[s](&m) == 0) upload(s, &m);
        else LOGE("gltests: no memory for the %s", shape_name[s]);
        free(m.v);
        free(m.i);
    }
    GLint max = 0;
    glGetIntegerv(GL_MAX_SAMPLES, &max);
    samples = max < 4 ? max : 4;
    fbo_w = fbo_h = 0;                /* made at the first frame */
    ms_fbo = res_fbo = 0;
}

/* the multisampled framebuffer and the texture it is resolved into, at the window's size */
static int framebuffers(int w, int h)
{
    if (w == fbo_w && h == fbo_h && ms_fbo) return 0;
    if (ms_fbo) {
        glDeleteFramebuffers(1, &ms_fbo);
        glDeleteFramebuffers(1, &res_fbo);
        glDeleteRenderbuffers(1, &ms_color);
        glDeleteRenderbuffers(1, &ms_depth);
        glDeleteTextures(1, &res_tex);
    }
    glGenRenderbuffers(1, &ms_color);
    glBindRenderbuffer(GL_RENDERBUFFER, ms_color);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA8, w, h);
    glGenRenderbuffers(1, &ms_depth);
    glBindRenderbuffer(GL_RENDERBUFFER, ms_depth);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_DEPTH_COMPONENT24, w, h);
    glGenFramebuffers(1, &ms_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, ms_fbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, ms_color);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, ms_depth);
    GLenum ok1 = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glGenTextures(1, &res_tex);
    glBindTexture(GL_TEXTURE_2D, res_tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &res_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, res_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, res_tex, 0);
    GLenum ok2 = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (ok1 != GL_FRAMEBUFFER_COMPLETE || ok2 != GL_FRAMEBUFFER_COMPLETE) {
        LOGE("gltests: framebuffers not complete: 0x%x 0x%x", ok1, ok2);
        return -1;
    }
    fbo_w = w;
    fbo_h = h;
    LOGI("gltests: %dx%d with %d samples", w, h, samples);
    return 0;
}

static void draw(capk_app *a, float t)
{
    int s = kept.shape, w = a->width, h = a->height;
    if (!prog || !copy_prog || !vao[s] || framebuffers(w, h)) return;
    float dt = last_t < 0 || t < last_t ? 0 : t - last_t;
    last_t = t;
    if (dt > 0.1f) dt = 0.1f;
    if (kept.spin) turn_by(kept.turn, 0.28f, 0.94f, 0.2f, 0.7f * dt);

    /* the shape fills most of the room between the bars: pixels per unit at distance 1,
       then the middle of that room as an offset in clip space */
    capk_box top = gl_top(a), bar = gl_bottom_bar(a);
    float room_h = (float)(bar.y - top.y - top.h), room = room_h < w ? room_h : (float)w;
    float f = 0.42f * room * DIST / RADIUS;
    float oy = 1.0f - 2.0f * (top.y + top.h + room_h / 2) / h;
    const float n = DIST - 2 * RADIUS, fa = DIST + 2 * RADIUS;
    float m[16] = { 0 };              /* by columns: projection x (turn, then z - DIST) */
    float sx = 2 * f / w, sy = 2 * f / h, A = -(fa + n) / (fa - n), B = -2 * fa * n / (fa - n);
    const float *r = kept.turn;
    for (int col = 0; col < 3; col++) {
        float x = r[col * 3], y = r[col * 3 + 1], z = r[col * 3 + 2];
        m[col * 4 + 0] = sx * x;
        m[col * 4 + 1] = sy * y - oy * z;
        m[col * 4 + 2] = A * z;
        m[col * 4 + 3] = -z;
    }
    m[12] = 0;                        /* the position's column: z = -DIST */
    m[13] = oy * DIST;
    m[14] = A * -DIST + B;
    m[15] = DIST;

    const gl_palette *p = gl_colors(a);
    glBindFramebuffer(GL_FRAMEBUFFER, ms_fbo);
    glViewport(0, 0, w, h);
    glClearColor(p->bg[0], p->bg[1], p->bg[2], 1.0f);
    glClearDepthf(1.0f);
    glDepthMask(GL_TRUE);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glUseProgram(prog);
    glUniformMatrix4fv(u_mvp, 1, GL_FALSE, m);
    glUniformMatrix3fv(u_turn, 1, GL_FALSE, kept.turn);
    glUniform1f(u_shift, DIST);
    glUniform3fv(u_color, 1, shape_color[s]);
    glBindVertexArray(vao[s]);
    glDrawElements(GL_TRIANGLES, nindex[s], GL_UNSIGNED_INT, 0);
    glBindVertexArray(0);

    /* resolve the samples, then the picture onto the window */
    glBindFramebuffer(GL_READ_FRAMEBUFFER, ms_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, res_fbo);
    glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    static const GLenum depth = GL_DEPTH_ATTACHMENT;   /* not needed after: no store */
    glBindFramebuffer(GL_FRAMEBUFFER, ms_fbo);
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &depth);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_DEPTH_TEST);
    glUseProgram(copy_prog);
    glBindVertexArray(copy_vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, res_tex);
    glUniform1i(u_picture, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

/* ------------------------------------------------------------------ the bar and touch */

static void bar(capk_app *a, capk_canvas *c, capk_box b)
{
    const gl_palette *p = gl_colors(a);
    int s = gl_scale(a);
    const char *label[2] = { "SHAPE", kept.spin ? "STOP" : "SPIN" };
    for (int i = 0; i < 2; i++) {
        capk_box bb = gl_cell(b, i * 2);
        capk_button(c, bb, capk_text_fit(s, 1, bb.w - capk_dp(a, 8), label[i]), p->key,
                    p->key_ink, label[i]);
    }
    gl_label(a, c, gl_cell(b, 1), shape_name[kept.shape]);
}

static const char *info(void)
{
    static char s[48];
    snprintf(s, sizeof s, "%s, %d triangles, %s", shape_name[kept.shape],
             nindex[kept.shape] / 3, kept.spin ? "spinning" : "still");
    return s;
}

static int tap(capk_app *a, capk_box b, float x, float y, float t)
{
    (void)t;
    if (capk_inside(gl_cell(b, 0), x, y)) {
        kept.shape = (kept.shape + 1) % NSHAPES;
        LOGI("gltests: %s", info());
        capk_redraw(a);
        return 1;
    }
    if (capk_inside(gl_cell(b, 2), x, y)) {
        kept.spin = !kept.spin;
        LOGI("gltests: %s", info());
        capk_redraw(a);
        return 1;
    }
    return 1;                         /* the bar between them, or the shape: a drag turns it */
}

static void drag(capk_app *a, float dx, float dy)
{
    float k = 3.0f / (float)(a->width < a->height ? a->width : a->height);   /* radians a px */
    float l = sqrtf(dx * dx + dy * dy);
    if (l > 0) turn_by(kept.turn, dy / l, dx / l, 0, l * k);   /* around the axis across it */
}

const gl_scene shapes_scene = { "SHAPES", init, fresh, draw, bar, tap, drag, info };
