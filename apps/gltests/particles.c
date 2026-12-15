/* gltests' particles: a fountain of up to 200000 points, and a burst where the scene is tapped.
 * The CPU does no work per particle and uploads nothing: the vertex shader works out where each
 * point is from its index (gl_VertexID) and the time, as a hash gives each one its own launch
 * time, angle and speed and the path is a parabola. One glDrawArrays(GL_POINTS) draws them all. */
#include "scenes.h"
#include <GLES3/gl3.h>
#include <math.h>
#include <stdio.h>

static const int steps[] = { 1000, 2000, 5000, 10000, 20000, 50000, 100000, 200000 };
#define NSTEPS (int)(sizeof steps / sizeof *steps)
#define NBURSTS 8
#define BURST_S 1.5f

static GLuint prog, vao;
static GLint u_t, u_size, u_origin, u_height, u_point, u_dark, u_glow, u_burst;
static float burst[NBURSTS][3];       /* x, y, the time it started */
static int next_burst;

static const char vs[] =
    "#version 300 es\n"
    "uniform float t;\n"              /* seconds */
    "uniform vec2 size, origin;\n"    /* pixels, y down */
    "uniform float height, point, dark, glow;\n"
    "uniform vec3 burst[8];\n"
    "out vec4 tint;\n"
    "uint hash(uint x) {\n"
    "    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;\n"
    "    return x;\n"
    "}\n"
    "float rnd(uint k) {\n"           /* 0 to 1, the k-th number of this particle */
    "    return float(hash(uint(gl_VertexID) * 8u + k) >> 8) * (1.0 / 16777216.0);\n"
    "}\n"
    "void main() {\n"
    "    float g = 2.0 * height;\n"   /* reaches height in 1 s */
    "    vec2 p;\n"
    "    float f;\n"                  /* 0 to 1 through its life */
    "    vec3 b = burst[gl_VertexID % 8];\n"
    "    float ba = t - b.z;\n"
    "    if (ba >= 0.0 && ba < 1.5) {\n"   /* an eighth of them fly from a burst */
    "        float a = rnd(0u) * 6.2831853, v = (0.15 + 0.85 * sqrt(rnd(1u))) * 0.45 * height;\n"
    "        p = b.xy + vec2(cos(a), sin(a)) * v * ba + vec2(0.0, 0.25 * g * ba * ba);\n"
    "        f = ba / 1.5;\n"
    "        vec3 c = dark > 0.5 ? mix(vec3(1.0, 0.9, 0.5), vec3(1.0, 0.25, 0.1), f)\n"
    "                            : mix(vec3(0.95, 0.5, 0.0), vec3(0.75, 0.05, 0.1), f);\n"
    "        tint = vec4(c, (1.0 - f * f) * glow);\n"
    "    } else {\n"
    "        float life = 2.2 + 0.8 * rnd(2u);\n"
    "        float age = mod(t + rnd(3u) * life, life);\n"
    "        float a = (rnd(4u) - 0.5) * 0.6;\n"
    "        float v = sqrt(2.0 * g * height) * (0.85 + 0.15 * rnd(5u));\n"
    "        p = origin + vec2(sin(a), -cos(a)) * v * age + vec2(0.0, 0.5 * g * age * age);\n"
    "        f = age / life;\n"
    "        vec3 c = dark > 0.5 ? mix(vec3(0.6, 0.9, 1.0), vec3(0.45, 0.25, 1.0), f)\n"
    "                            : mix(vec3(0.0, 0.45, 0.8), vec3(0.4, 0.1, 0.7), f);\n"
    "        tint = vec4(c, (1.0 - smoothstep(0.75, 1.0, f)) * glow);\n"
    "    }\n"
    "    gl_Position = vec4(p.x / size.x * 2.0 - 1.0, 1.0 - p.y / size.y * 2.0, 0.0, 1.0);\n"
    "    gl_PointSize = point * (1.0 - 0.5 * f);\n"
    "}\n";

static const char fs[] =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec4 tint;\n"
    "out vec4 color;\n"
    "void main() {\n"                 /* round, with a soft edge; premultiplied */
    "    float d = length(gl_PointCoord - 0.5) * 2.0;\n"
    "    float a = tint.a * (1.0 - smoothstep(0.4, 1.0, d));\n"
    "    color = vec4(tint.rgb * a, a);\n"
    "}\n";

static int step_of(int n)
{
    for (int i = 0; i < NSTEPS; i++) if (steps[i] == n) return i;
    return -1;
}

static void init(capk_app *a)
{
    (void)a;
    if (step_of(kept.particles) < 0) kept.particles = 20000;
    for (int i = 0; i < NBURSTS; i++) burst[i][2] = -1000;
    next_burst = 0;
}

static void fresh(capk_app *a)
{
    (void)a;
    prog = capk_gl_program(vs, fs);
    glGenVertexArrays(1, &vao);       /* no attributes: gl_VertexID is all it needs */
    u_t = glGetUniformLocation(prog, "t");
    u_size = glGetUniformLocation(prog, "size");
    u_origin = glGetUniformLocation(prog, "origin");
    u_height = glGetUniformLocation(prog, "height");
    u_point = glGetUniformLocation(prog, "point");
    u_dark = glGetUniformLocation(prog, "dark");
    u_glow = glGetUniformLocation(prog, "glow");
    u_burst = glGetUniformLocation(prog, "burst");
}

static void draw(capk_app *a, float t)
{
    if (!prog) return;
    capk_box bar = gl_bottom_bar(a);
    float top = (float)(a->safe_top + capk_dp(a, 120));   /* below the bars and tabs */
    float oy = (float)bar.y;
    glUseProgram(prog);
    glBindVertexArray(vao);
    glUniform1f(u_t, t);
    glUniform2f(u_size, (float)a->width, (float)a->height);
    glUniform2f(u_origin, (float)a->width / 2, oy);
    glUniform1f(u_height, (oy - top) * 0.85f);
    glUniform1f(u_point, (float)capk_dp(a, 4));
    glUniform1f(u_dark, a->dark ? 1.0f : 0.0f);
    /* fainter as there are more of them, so that thousands together do not all go white */
    glUniform1f(u_glow, kept.particles > 20000 ? sqrtf(20000.0f / kept.particles) : 1.0f);
    glUniform3fv(u_burst, NBURSTS, &burst[0][0]);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    if (a->dark) glBlendFunc(GL_ONE, GL_ONE);                 /* light adds up: a glow */
    else glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDrawArrays(GL_POINTS, 0, kept.particles);
}

/* LESS, the count and frame rate, MORE */
static capk_box cell(capk_box bar, int i) { return capk_cell(bar, i, 3, bar.h / 4); }

static void bar(capk_app *a, capk_canvas *c, capk_box b)
{
    const gl_palette *p = gl_colors(a);
    int s = gl_scale(a), k = step_of(kept.particles);
    static const char *const label[2] = { "LESS", "MORE" };
    for (int i = 0; i < 2; i++) {
        capk_box bb = cell(b, i * 2);
        int can = i ? k < NSTEPS - 1 : k > 0;
        capk_button(c, bb, capk_text_fit(s, 1, bb.w - capk_dp(a, 8), label[i]), p->key,
                    can ? p->key_ink : p->bar, label[i]);
    }
    capk_box mid = cell(b, 1);
    char n[16], fps[16];
    snprintf(n, sizeof n, "%d", kept.particles);
    if (gl_fps > 0) snprintf(fps, sizeof fps, "%.0f FPS", (double)gl_fps);
    else snprintf(fps, sizeof fps, "- FPS");
    int s1 = capk_text_fit(s, 1, mid.w, n), s2 = capk_text_fit(s * 2 / 3, 1, mid.w, fps);
    int h = 7 * s1 + 4 * s2 + 7 * s2, y = mid.y + (mid.h - h) / 2;
    capk_box l1 = { mid.x, y, mid.w, 7 * s1 }, l2 = { mid.x, y + 7 * s1 + 4 * s2, mid.w, 7 * s2 };
    capk_text_center(c, l1, s1, p->ink, n);
    capk_text_center(c, l2, s2, p->ink, fps);
}

static int tap(capk_app *a, capk_box b, float x, float y, float t)
{
    int k = step_of(kept.particles);
    for (int i = 0; i < 2; i++)
        if (capk_inside(cell(b, i * 2), x, y)) {
            int to = k + (i ? 1 : -1);
            if (to >= 0 && to < NSTEPS) {
                kept.particles = steps[to];
                LOGI("gltests: %d particles", kept.particles);
                capk_redraw(a);
            }
            return 1;
        }
    if (y >= gl_bottom_bar(a).y) return 1;          /* the bar, between its buttons */
    float *p = burst[next_burst++ % NBURSTS];
    p[0] = x;
    p[1] = y;
    p[2] = t;
    LOGI("gltests: burst at %d %d", (int)x, (int)y);
    return 1;
}

static const char *info(void)
{
    static char s[32];
    snprintf(s, sizeof s, "%d particles", kept.particles);
    return s;
}

const gl_scene particles_scene = { "PARTICLES", init, fresh, draw, bar, tap, info };
