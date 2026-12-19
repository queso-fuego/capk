/* maze's picture: a wooden board with walls and holes in it and a glass marble on it, on a table.
 *
 * By day (the light theme) a low sun lights it. In the dark the marble itself is the lamp: its light
 * goes along the ways and stops at the walls. Neither uses shadow maps. The walls are all of one
 * height, so a texture with the distance from each place to the nearest wall says it all: a ray goes
 * on by that distance at each step without passing a wall, and how closely it passed one is how soft
 * the shadow is there. The same texture rounds the walls' edges and darkens the floor beside them.
 *
 * All of it is worked out in the board's own coordinates (world.h's): the light and the eye are
 * turned into those, instead of the board out of them. */
#include "scene.h"
#include <GLES3/gl3.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PER_CELL 32                     /* the distance texture's texels */
#define PAD 0.5f                        /* it reaches this far out of the cells */
#define TABLE (-2.4f)
#define UNDER (-0.5f)                   /* the bottom of the frame */

static GLuint floor_prog, wall_prog, ball_prog, table_prog, copy_prog, grain_prog;
static GLuint board_vao, board_vbo, ball_vao, ball_vbo, ball_ibo, none_vao, distances, holes, grain, grain_fbo;
static int wall_first, wall_count, ball_count, shown_level;
static GLuint ms_fbo, ms_color, ms_depth, res_fbo, res_tex;
static int fbo_w, fbo_h, samples, broken;

/* ------------------------------------------------------------------ shaders */

#define HEAD "#version 300 es\nprecision highp float;\nprecision highp sampler2D;\n"

/* the light, for the board and the marble */
static const char light_glsl[] =
    "uniform sampler2D distances, holes, grain;\n"
    "uniform vec2 size;\n"              /* of the board, in cells */
    "uniform vec3 sun, eye, ball;\n"    /* toward the sun; the places of the eye and the marble */
    "uniform vec4 day;\n"               /* how bright the sun and the sky are, the marble, the board's entry */
    "uniform vec4 goal;\n"              /* x, y, the time since it was reached (or -1) */
    "const float TOP = 0.34, R = 0.2, PAD = 0.5;\n"
    "const vec3 SUN = vec3(1.0, 0.90, 0.74), SKY = vec3(0.62, 0.74, 0.95), LAMP = vec3(1.0, 0.66, 0.30);\n"
    "float far(vec2 q) { return texture(distances, (q + PAD) / (size + 2.0 * PAD)).r; }\n"
    /* how much of the sun reaches q past the walls: 0..1 */
    "float sunlit(vec3 q) {\n"
    "    vec2 way = sun.xy / sun.z;\n"
    "    float len = max(length(way), 0.05), up = 0.015, s = 1.0;\n"
    "    for (int i = 0; i < 16 && q.z + up < TOP; i++) {\n"
    "        float d = far(q.xy + way * up);\n"
    "        s = min(s, 0.5 + 5.0 * d / (up * len + 0.03));\n"
    "        if (s < 0.02) return 0.0;\n"
    "        up += clamp(abs(d) / len, 0.015, 0.11);\n"
    "    }\n"
    "    return smoothstep(0.0, 1.0, s);\n"
    "}\n"
    /* and how much of the lamp in the marble: between q and it no wall may be */
    "float lamplit(vec2 q) {\n"
    "    vec2 way = ball.xy - q;\n"
    "    float len = length(way), t = 0.02, s = 1.0;\n"
    "    if (len < R) return 1.0;\n"
    "    way /= len;\n"
    "    for (int i = 0; i < 28 && t < len - R * 0.6; i++) {\n"
    "        float d = far(q + way * t);\n"
    "        s = min(s, 0.5 + 2.2 * d / (t / len + 0.02));\n"  /* the lamp is as wide as the marble */
    "        if (s < 0.02) return 0.0;\n"
    "        t += clamp(abs(d), 0.02, 0.6);\n"
    "    }\n"
    "    return smoothstep(0.0, 1.0, s);\n"
    "}\n"
    /* light to a screen's color: the brightest parts flatten out instead of being cut off */
    "vec4 screen(vec3 c) { return vec4(pow(1.0 - exp(-1.5 * c), vec3(1.0 / 2.2)), 1.0); }\n";

static const char board_vs[] = HEAD
    "layout(location = 0) in vec3 pos;\n"
    "layout(location = 1) in vec3 normal;\n"
    "uniform mat4 mvp;\n"
    "out vec3 p, n;\n"
    "void main() { p = pos; n = normal; gl_Position = mvp * vec4(pos, 1.0); }\n";

/* the light on a place p of the board with the normal N, whose own color is c */
static const char board_glsl[] =
    "in vec3 p, n;\n"
    "uniform mat4 mvp;\n"
    "out vec4 frag;\n"
    "vec3 lit(vec3 c, vec3 N, float open, float shine) {\n"
    "    vec3 V = normalize(eye - p), b = ball - p;\n"
    "    float near = length(b);\n"
    /* the sky: less of it beside walls and under the marble */
    "    open *= 1.0 - 0.75 * clamp(dot(N, b) / near, 0.0, 1.0) * min(R * R / (near * near), 1.0);\n"
    "    vec3 light = SKY * day.y * open * (0.65 + 0.35 * N.z);\n"
    "    vec3 gloss = vec3(0.0);\n"
    "    float s = max(dot(N, sun), 0.0);\n"
    "    if (s > 0.0) {\n"
    "        s *= sunlit(p + n * 0.02);\n"
    "        float along = dot(b, sun), beside = sqrt(max(dot(b, b) - along * along, 0.0)), soft = 0.03 + 0.10 * max(along, 0.0);\n"
    "        if (along > 0.0) s *= smoothstep(R - soft, R + soft, beside);\n"
    "        light += SUN * day.x * s;\n"
    "        gloss += SUN * day.x * s * pow(max(dot(N, normalize(sun + V)), 0.0), 70.0) * shine;\n"
    "    }\n"
    "    if (day.z > 0.0) {\n"
    "        vec3 L = b / near;\n"
    "        float on = day.z * max(1.0 / (0.35 + 1.6 * near + 1.1 * near * near) - 0.022, 0.0), e = 0.0;\n"
    "        if (p.z < TOP - 0.004 && on > 0.0 && dot(N, L) > 0.0) e = dot(N, L) * lamplit(p.xy + n.xy * 0.02);\n"
    "        light += LAMP * on * (2.6 * e + 0.05);\n"                     /* a little goes round corners */
    "        gloss += LAMP * on * e * pow(max(dot(N, normalize(L + V)), 0.0), 40.0) * shine * 2.0;\n"
    "    }\n"
    /* reached: a ring of green light goes out from the goal */
    "    if (goal.z >= 0.0) {\n"
    "        float w = length(p.xy - goal.xy) - goal.z * 9.0;\n"
    "        light += vec3(0.15, 1.0, 0.45) * exp(-w * w * (w > 0.0 ? 9.0 : 0.8)) * 1.6 * exp(-goal.z * 1.6);\n"
    "    }\n"
    "    return (c * light + gloss) * day.w;\n"
    "}\n";

/* The wood's grain, 0 pale to 1 deep: red the floor's, green that of the walls and the frame above it.
   It is drawn once for each level, into a texture. */
static const char grain_fs[] = HEAD
    "uniform vec2 size, texels;\n"
    "out vec4 frag;\n"
    "float hash(vec2 p) { p = fract(p * vec2(0.1031, 0.1130)); p += dot(p, p.yx + 33.33); return fract((p.x + p.y) * p.x * 7.3); }\n"
    "float noise(vec2 p) {\n"
    "    vec2 i = floor(p), f = fract(p);\n"
    "    f = f * f * (3.0 - 2.0 * f);\n"
    "    return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);\n"
    "}\n"
    "float wood(vec2 q) {\n"
    "    float bend = noise(q * vec2(1.3, 0.35)) * 3.0;\n"
    "    float rings = 0.5 + 0.5 * sin((q.x * 3.1 + bend) * 6.28);\n"
    "    float fiber = noise(q * vec2(46.0, 2.2)) * 0.6 + noise(q * vec2(110.0, 5.0)) * 0.4;\n"
    "    return clamp(rings * 0.45 + fiber * 0.65 - 0.1, 0.0, 1.0);\n"
    "}\n"
    "void main() {\n"
    "    vec2 p = gl_FragCoord.xy / texels * (size + 1.0) - 0.5;\n"
    "    const float E = 0.09;\n"
    "    bool level = p.y < E || p.y > size.y - E, frame = level || p.x < E || p.x > size.x - E;\n"
    "    float over = frame ? wood((level ? p.yx : p) * 1.3) : wood(p * vec2(1.6, 1.0) + 7.0);\n"
    "    frag = vec4(wood(p), over, 0.0, 1.0);\n"
    "}\n";

static const char floor_fs[] =
    "const vec3 PALE = vec3(0.50, 0.27, 0.11), DEEP = vec3(0.27, 0.125, 0.045);\n"
    "float depth(vec3 q) { vec4 c = mvp * vec4(q, 1.0); return clamp(c.z / c.w * 0.5 + 0.5, 0.0, 1.0); }\n"
    "void main() {\n"
    "    float d = far(p.xy);\n"
    "    if (d < -0.03) discard;\n"                                        /* under a wall */
    "    gl_FragDepth = gl_FragCoord.z;\n"
    "    vec3 N = vec3(0.0, 0.0, 1.0);\n"
    "    vec4 hole = texelFetch(holes, ivec2(clamp(floor(p.xy), vec2(0.0), size - 1.0)), 0);\n"
    "    vec2 q = p.xy - hole.xy;\n"
    "    float from = length(q), edge = from - hole.z, aa = fwidth(from) * 0.75;\n"
    "    if (hole.w < 0.5) edge = 9.0;\n"
    "    vec3 c = mix(PALE, DEEP, texture(grain, (p.xy + PAD) / (size + 2.0 * PAD)).r);\n"
    "    float open = mix(0.35, 1.0, smoothstep(-0.05, 0.42, d));\n"
    "    if (hole.w > 1.5 && hole.w < 2.5) {\n"                            /* the goal: a cup of green enamel */
    "        float in_cup = smoothstep(aa, -aa, edge), k = from / hole.z;\n"
    "        float rim = smoothstep(0.035, 0.02, abs(edge - 0.01));\n"
    "        N = normalize(mix(N, vec3(-q / hole.z * 0.75, 1.0), in_cup));\n"
    "        c = mix(c, vec3(0.03, 0.42, 0.20), in_cup);\n"
    "        c = mix(c, vec3(0.80, 0.56, 0.20), rim);\n"
    "        vec3 o = lit(c, N, open, 0.25 + in_cup * 0.6 + rim);\n"
    "        float rings = 0.5 + 0.5 * cos(k * 15.7);\n"
    "        o += in_cup * vec3(0.05, 0.85, 0.38) * (0.10 + 0.22 * rings * (1.0 - 0.5 * k));\n"
    "        if (edge < 0.0) gl_FragDepth = depth(vec3(p.xy, 0.12 * (k * k - 1.0) - 0.02));\n"
    "        frag = screen(o);\n"
    "        return;\n"
    "    }\n"
    "    if (hole.w > 2.5) {\n"                                            /* the start: a ring let into the floor */
    "        c = mix(c, vec3(0.72, 0.50, 0.26), smoothstep(aa, -aa, abs(edge) - 0.018));\n"
    "        edge = 9.0;\n"
    "    }\n"
    /* a hole's edge is worn round; inside it the ray from the eye goes on to its side */
    "    float worn = smoothstep(0.035, 0.0, edge);\n"
    "    if (worn > 0.0 && edge < 9.0) N = normalize(vec3(-q / max(from, 0.001) * worn * 0.8, 1.0));\n"
    "    vec3 o = vec3(0.0);\n"
    "    if (edge > -aa) o = lit(c, N, open, 0.22);\n"
    "    if (edge < aa) {\n"
    "        vec3 ray = normalize(p - eye);\n"
    "        float a = dot(ray.xy, ray.xy) + 1e-5, b = dot(q, ray.xy), r = hole.z;\n"
    "        float t = (-b + sqrt(max(b * b - a * (min(from * from, r * r) - r * r), 0.0))) / a;\n"
    "        t = min(t, -1.1 / ray.z);\n"
    "        vec3 s = vec3(q, 0.0) + ray * t;\n"                           /* where that is, from the hole's middle */
    "        vec3 inner = mix(PALE, DEEP, texture(grain, vec2(atan(s.y, s.x) * 0.1 + 0.5, s.z * 0.1 + 0.5)).r) * 0.8;\n"
    "        vec2 leaves = s.xy - sun.xy * s.z / sun.z;\n"                 /* where the sun's ray to it came in */
    "        float sunny = smoothstep(r + 0.02, r - 0.03, length(leaves)) * max(dot(-s.xy / r, sun.xy), 0.0);\n"
    "        if (sunny > 0.0) sunny *= sunlit(vec3(hole.xy + leaves, 0.02));\n"
    "        vec3 light = SUN * day.x * sunny + SKY * day.y * 0.9 * exp(s.z * 2.6);\n"
    "        float near = length(ball.xy - hole.xy);\n"
    "        if (day.z > 0.0) light += LAMP * day.z * exp(s.z * 4.0) * 0.5 * lamplit(hole.xy) / (0.4 + near * near * 2.0);\n"
    "        o = mix(inner * light * exp(s.z * 1.2) * day.w, o, smoothstep(-aa, aa, edge));\n"
    "        if (edge < 0.0) gl_FragDepth = depth(vec3(hole.xy, 0.0) + s);\n"
    "    }\n"
    "    frag = screen(o);\n"
    "}\n";

static const char wall_fs[] =
    "void main() {\n"
    "    const float E = 0.09;\n"
    "    bool frame = p.x < E || p.y < E || p.x > size.x - E || p.y > size.y - E;\n"
    "    float g = texture(grain, (p.xy + PAD) / (size + 2.0 * PAD)).g;\n"
    "    vec3 c = frame ? mix(vec3(0.22, 0.095, 0.042), vec3(0.085, 0.033, 0.016), g)\n"
    "                   : mix(vec3(0.70, 0.47, 0.24), vec3(0.52, 0.31, 0.13), g);\n"
    "    vec3 N = normalize(n);\n"
    "    float open = 1.0;\n"
    "    if (N.z > 0.5) {\n"                                               /* the top: round at its edges */
    "        float d = far(p.xy), e = 1.0 / 32.0;\n"
    "        vec2 out_ = vec2(far(p.xy + vec2(e, 0)) - far(p.xy - vec2(e, 0)), far(p.xy + vec2(0, e)) - far(p.xy - vec2(0, e)));\n"
    "        float at = smoothstep(-0.045, 0.0, d);\n"
    "        if (frame) {\n"                                               /* the frame's outer edge is not in the texture */
    "            vec2 o = max(-p.xy, p.xy - size);\n"
    "            float past = max(o.x, o.y);\n"
    "            float outer = smoothstep(0.31, 0.36, past);\n"
    "            if (outer > 0.0) { out_ = (o.x > o.y ? vec2(p.x < 0.0 ? -1.0 : 1.0, 0.0) : vec2(0.0, p.y < 0.0 ? -1.0 : 1.0)) * 0.06; at = outer; }\n"
    "        }\n"
    "        out_ *= 16.0;\n"
    "        N = normalize(vec3(out_ / max(length(out_), 1.0) * at * 0.9, 1.0));\n"
    "    } else open = mix(0.4, 0.9, clamp(p.z / TOP, 0.0, 1.0));\n"
    "    frag = screen(lit(c, N, open, frame ? 0.3 : 0.35));\n"
    "}\n";

static const char ball_vs[] = HEAD
    "layout(location = 0) in vec3 pos;\n"
    "uniform mat4 mvp;\n"
    "uniform vec3 ball;\n"
    "out vec3 p, n;\n"
    "void main() { n = pos; p = ball + pos * 0.2; gl_Position = mvp * vec4(p, 1.0); }\n";

/* glass with a twisted band in it: what shows that it rolls */
static const char ball_fs[] =
    "in vec3 p, n;\n"
    "uniform mat3 turn;\n"
    "out vec4 frag;\n"
    "void main() {\n"
    "    vec3 N = normalize(n), V = normalize(eye - p), o = N * turn;\n"   /* o: on the marble itself */
    "    float twist = atan(o.y, o.x) * 2.0 + o.z * 3.4 + 0.5 * sin(o.z * 7.0);\n"
    "    float band = smoothstep(0.15, 0.45, sin(twist)), thin = smoothstep(0.86, 0.97, sin(twist + 2.4));\n"
    "    vec3 c = mix(vec3(0.015, 0.10, 0.42), vec3(0.92, 0.93, 0.95), band);\n"
    "    c = mix(c, vec3(0.95, 0.30, 0.04), thin);\n"
    "    float deep = p.z < 0.0 ? exp(p.z * 3.0) : 1.0;\n"                 /* going down a hole */
    "    float s = ball.z > 0.0 ? sunlit(vec3(ball.xy + N.xy * 0.19, max(p.z, 0.02))) : 0.0;\n"
    "    vec3 light = SKY * day.y * (0.55 + 0.45 * N.z) + SUN * day.x * s * max(dot(N, sun), 0.0);\n"
    "    light += vec3(0.45, 0.24, 0.10) * (day.x * 0.25 + day.y * 0.5) * max(-N.z + 0.3, 0.0);\n"   /* from the floor */
    "    vec3 r = reflect(-V, N);\n"
    "    float f = 0.05 + 0.95 * pow(1.0 - max(dot(N, V), 0.0), 5.0);\n"
    /* what it mirrors: a sky with a window in it, above a wooden horizon */
    "    vec3 room = mix(vec3(0.16, 0.08, 0.035), SKY * 0.9, smoothstep(-0.05, 0.35, r.z));\n"
    "    vec2 w = r.xy / max(r.z, 0.05) - vec2(-0.55, 0.75);\n"
    "    float pane = smoothstep(0.34, 0.30, abs(w.x)) * smoothstep(0.44, 0.40, abs(w.y)) * step(0.05, r.z);\n"
    "    pane *= smoothstep(0.02, 0.04, abs(w.x)) * smoothstep(0.02, 0.04, abs(w.y));\n"
    "    vec3 out_ = c * light + room * f * (day.y * 1.4) + SUN * pane * (0.25 + day.x * 0.35) * 0.9 * (day.x > 0.5 ? 1.0 : 0.35);\n"
    "    out_ += SUN * day.x * s * pow(max(dot(N, normalize(sun + V)), 0.0), 350.0) * 2.5;\n"
    /* the lamp in it: brightest where one looks through its middle */
    "    float heart = pow(max(dot(N, V), 0.0), 1.5);\n"
    "    out_ += day.z * (LAMP * mix(0.35, 1.5, heart) * mix(vec3(0.75, 0.45, 0.25), vec3(1.2, 1.1, 0.9), band) + vec3(1.0, 0.25, 0.02) * thin);\n"
    "    frag = screen(out_ * deep * day.w);\n"
    "}\n";

/* the table, far below, with the board's shadow on it */
static const char table_vs[] = HEAD
    "uniform mat4 mvp;\n"
    "uniform vec3 reach;\n"
    "out vec2 p;\n"
    "void main() {\n"
    "    p = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0 - 1.0;\n"
    "    p *= reach.xy;\n"
    "    gl_Position = mvp * vec4(p, reach.z, 1.0);\n"
    "}\n";
static const char table_fs[] = HEAD
    "in vec2 p;\n"
    "uniform vec3 color;\n"
    "uniform vec4 board;\n"             /* half its size, and how far its shadow is shifted */
    "out vec4 frag;\n"
    "float hash(vec2 q) { return fract(sin(dot(q, vec2(12.9898, 78.233))) * 43758.5453); }\n"
    "void main() {\n"
    "    vec2 q = abs(p - board.zw) - board.xy + 0.6;\n"
    "    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - 0.6;\n"
    "    float shadow = smoothstep(1.5, -1.1, d);\n"
    "    vec3 c = color * (1.0 - 0.62 * shadow) * (1.0 - 0.006 * dot(p, p) / board.y);\n"
    "    frag = vec4(c + (hash(gl_FragCoord.xy) - 0.5) / 160.0, 1.0);\n"   /* so that no steps show */
    "}\n";

static const char copy_vs[] = HEAD
    "void main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n";
static const char copy_fs[] = HEAD
    "uniform sampler2D picture;\n"
    "out vec4 frag;\n"
    "void main() { frag = texelFetch(picture, ivec2(gl_FragCoord.xy), 0); }\n";

/* ------------------------------------------------------------------ the board's shape */

typedef struct { float *v; int n, room; } mesh;             /* x y z nx ny nz */

static void corner(mesh *m, float x, float y, float z, int side)
{
    static const float normal[5][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { -1, 0, 0 }, { 0, -1, 0 }, { 0, 0, 1 } };
    if (m->n >= m->room) return;
    float *v = m->v + 6 * m->n++;
    v[0] = x; v[1] = y; v[2] = z;
    memcpy(v + 3, normal[side], sizeof normal[side]);
}

static void top_face(mesh *m, const wall *w, float z)
{
    corner(m, w->x0, w->y0, z, 4); corner(m, w->x1, w->y0, z, 4); corner(m, w->x1, w->y1, z, 4);
    corner(m, w->x0, w->y0, z, 4); corner(m, w->x1, w->y1, z, 4); corner(m, w->x0, w->y1, z, 4);
}

static void box_faces(mesh *m, const wall *w, float bottom)
{
    top_face(m, w, TOP);
    const float x[5] = { w->x1, w->x1, w->x0, w->x0, w->x1 }, y[5] = { w->y0, w->y1, w->y1, w->y0, w->y0 };
    for (int s = 0; s < 4; s++) {                           /* RIGHT, UP, LEFT, DOWN */
        corner(m, x[s], y[s], bottom, s); corner(m, x[s + 1], y[s + 1], bottom, s); corner(m, x[s + 1], y[s + 1], TOP, s);
        corner(m, x[s], y[s], bottom, s); corner(m, x[s + 1], y[s + 1], TOP, s); corner(m, x[s], y[s], TOP, s);
    }
}

static void upload_board(const maze *m)
{
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    shown_level = m->level;
    mesh b = { malloc(sizeof(float) * 6 * 30 * (size_t)(m->nwalls + 1)), 0, 30 * (m->nwalls + 1) };
    int w = (int)(((float)m->w + 2 * PAD) * PER_CELL), h = (int)(((float)m->h + 2 * PAD) * PER_CELL);
    float *d = malloc(sizeof *d * (size_t)w * (size_t)h), (*at)[MAX_W][4] = calloc(MAX_H, sizeof *at);
    if (b.v && d && at) {
        wall all = { -RIM, -RIM, (float)m->w + RIM, (float)m->h + RIM };
        top_face(&b, &all, 0);
        wall_first = b.n;
        for (int i = 0; i < m->nwalls; i++) box_faces(&b, &m->walls[i], i < 4 ? UNDER : 0);
        wall_count = b.n - wall_first;
        glBindVertexArray(board_vao);
        glBindBuffer(GL_ARRAY_BUFFER, board_vbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(float) * 6 * b.n, b.v, GL_STATIC_DRAW);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 24, (void *)0);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 24, (void *)12);
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);

        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                d[y * w + x] = maze_distance(m, ((float)x + 0.5f) / PER_CELL - PAD, ((float)y + 0.5f) / PER_CELL - PAD);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glBindTexture(GL_TEXTURE_2D, distances);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, w, h, 0, GL_RED, GL_FLOAT, d);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        /* a texel for each cell: the hole's middle, its radius, and 1 for a hole, 2 the goal, 3 the start */
        for (int y = 0; y < m->h; y++)
            for (int x = 0; x < m->w; x++) {
                const hole *o = &m->hole[y][x];
                float is = o->r > 0 ? 1 : x == m->gx && y == m->gy ? 2 : x == m->sx && y == m->sy ? 3 : 0;
                float t[4] = { is == 1 ? o->x : (float)x + 0.5f, is == 1 ? o->y : (float)y + 0.5f,
                               is == 1 ? o->r : is == 2 ? CUP : 0.29f, is };
                memcpy(at[y][x], t, sizeof t);
            }
        glBindTexture(GL_TEXTURE_2D, holes);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, MAX_W);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, m->w, m->h, 0, GL_RGBA, GL_FLOAT, at);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

        const int across = 1100, along = across * h / w;
        glBindTexture(GL_TEXTURE_2D, grain);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RG8, across, along, 0, GL_RG, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glBindFramebuffer(GL_FRAMEBUFFER, grain_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, grain, 0);
        glViewport(0, 0, across, along);
        glDisable(GL_DEPTH_TEST);
        glUseProgram(grain_prog);
        glUniform2f(glGetUniformLocation(grain_prog, "size"), (float)m->w, (float)m->h);
        glUniform2f(glGetUniformLocation(grain_prog, "texels"), (float)across, (float)along);
        glBindVertexArray(none_vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glGenerateMipmap(GL_TEXTURE_2D);
    } else wall_count = 0;
    free(b.v);
    free(d);
    free(at);
}

static void upload_ball(void)
{
    enum { U = 48, V = 24 };
    static float v[(U + 1) * (V + 1) * 3];
    static unsigned short at[U * V * 6];
    int n = 0;
    for (int j = 0; j <= V; j++)
        for (int i = 0; i <= U; i++, n++) {
            float a = 6.2831853f * (float)i / U, b = 3.1415927f * (float)j / V;
            v[3 * n] = cosf(a) * sinf(b); v[3 * n + 1] = sinf(a) * sinf(b); v[3 * n + 2] = cosf(b);
        }
    ball_count = 0;
    for (int j = 0; j < V; j++)
        for (int i = 0; i < U; i++) {
            int k = j * (U + 1) + i, quad[6] = { k, k + U + 1, k + 1, k + 1, k + U + 1, k + U + 2 };
            for (int q = 0; q < 6; q++) at[ball_count++] = (unsigned short)quad[q];
        }
    glGenVertexArrays(1, &ball_vao);
    glBindVertexArray(ball_vao);
    glGenBuffers(1, &ball_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, ball_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STATIC_DRAW);
    glGenBuffers(1, &ball_ibo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ball_ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof at, at, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 12, (void *)0);
    glEnableVertexAttribArray(0);
}

/* the fragment shader in its parts: C99 compilers need not take strings as long as all of it */
static GLuint lit_program(const char *vertex, const char *more, const char *last)
{
    static char all[12000];
    int n = snprintf(all, sizeof all, "%s%s%s%s", HEAD, light_glsl, more, last);
    return n < (int)sizeof all ? capk_gl_program(vertex, all) : 0;
}

void scene_fresh(void)
{
    floor_prog = lit_program(board_vs, board_glsl, floor_fs);
    wall_prog = lit_program(board_vs, board_glsl, wall_fs);
    ball_prog = lit_program(ball_vs, "", ball_fs);
    table_prog = capk_gl_program(table_vs, table_fs);
    copy_prog = capk_gl_program(copy_vs, copy_fs);
    grain_prog = capk_gl_program(copy_vs, grain_fs);
    glGenVertexArrays(1, &board_vao);
    glGenVertexArrays(1, &none_vao);
    glGenBuffers(1, &board_vbo);
    glGenTextures(1, &distances);
    glGenTextures(1, &holes);
    glGenTextures(1, &grain);
    glGenFramebuffers(1, &grain_fbo);
    upload_ball();
    GLint max = 0;
    glGetIntegerv(GL_MAX_SAMPLES, &max);
    samples = max < 4 ? max : 4;
    shown_level = fbo_w = fbo_h = 0;
    ms_fbo = 0;
    broken = !floor_prog || !wall_prog || !ball_prog || !table_prog || !copy_prog || !grain_prog;
}

/* multisampled, so that edges are smooth, and the texture that it is resolved into (as in gltests) */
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
    int ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glGenTextures(1, &res_tex);
    glBindTexture(GL_TEXTURE_2D, res_tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &res_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, res_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, res_tex, 0);
    ok &= glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!ok) { LOGE("maze: framebuffers not complete"); broken = 1; return -1; }
    fbo_w = w;
    fbo_h = h;
    return 0;
}

/* ------------------------------------------------------------------ the camera */

/* matrices have their columns in turn, as GL's */
static void multiply(const float *a, const float *b, float *d)
{
    float r[16];
    for (int c = 0; c < 4; c++)
        for (int i = 0; i < 4; i++)
            r[4 * c + i] = a[i] * b[4 * c] + a[4 + i] * b[4 * c + 1] + a[8 + i] * b[4 * c + 2] + a[12 + i] * b[4 * c + 3];
    memcpy(d, r, sizeof r);
}

/* around x, then around y */
static void turn_xy(float x, float y, float *r)
{
    float sx = sinf(x), cx = cosf(x), sy = sinf(y), cy = cosf(y);
    const float m[16] = { cy, 0, -sy, 0,  sx * sy, cx, sx * cy, 0,  cx * sy, -sx, cx * cy, 0,  0, 0, 0, 1 };
    memcpy(r, m, sizeof m);
}

/* v, a direction in the room, as one on the board that m turns: by the matrix's transpose */
static void onto(const float *m, const float *v, float *d)
{
    for (int i = 0; i < 3; i++) d[i] = m[4 * i] * v[0] + m[4 * i + 1] * v[1] + m[4 * i + 2] * v[2];
}

int scene_draw(const capk_app *a, const view *v)
{
    int w = a->width, h = a->height;
    if (broken || framebuffers(w, h)) return -1;
    const maze *m = v->m;
    if (shown_level != m->level) upload_board(m);

    /* The eye is above the board, a little toward the player, so that the walls' near sides show. The
       board in its place fills the room it has: how long the lens is and where its middle is follow
       from where the frame's eight corners are seen. */
    const float tilt = -0.17f, away = 2.6f * (float)m->h, near = away * 0.3f, beyond = away * 4;
    float half_w = (float)m->w / 2 + RIM, half_h = (float)m->h / 2 + RIM;
    float look[16], lo[2] = { 9, 9 }, hi[2] = { -9, -9 };
    turn_xy(tilt, 0, look);
    for (int i = 0; i < 8; i++) {
        float x = i & 1 ? half_w : -half_w, y = i & 2 ? half_h : -half_h, z = i & 4 ? TOP : 0;
        float Y = look[5] * y + look[9] * z, Z = away - (look[6] * y + look[10] * z), at[2] = { x / Z, Y / Z };
        for (int k = 0; k < 2; k++) { lo[k] = fminf(lo[k], at[k]); hi[k] = fmaxf(hi[k], at[k]); }
    }
    float lens = 0.955f * fminf((float)v->room.w / (hi[0] - lo[0]), (float)v->room.h / (hi[1] - lo[1]));
    float mid_x = (float)v->room.x + (float)v->room.w / 2 - lens * (hi[0] + lo[0]) / 2;
    float mid_y = (float)v->room.y + (float)v->room.h / 2 + lens * (hi[1] + lo[1]) / 2;
    float project[16] = {
        [0] = 2 * lens / (float)w, [5] = 2 * lens / (float)h,
        [8] = 1 - 2 * mid_x / (float)w, [9] = 2 * mid_y / (float)h - 1,
        [10] = -(beyond + near) / (beyond - near), [11] = -1, [14] = -2 * beyond * near / (beyond - near),
    };
    look[14] = -away;
    float seen[16];
    multiply(project, look, seen);

    /* the board: it comes in from below, upside down */
    float e = v->enter < 0 ? 0 : v->enter > 1 ? 1 : v->enter, gone = (1 - e) * (1 - e) * (1 - e);
    float place[16], mvp[16], shift[16] = { [0] = 1, [5] = 1, [10] = 1, [15] = 1 };
    turn_xy(-v->lean_y - 1.5f * gone, v->lean_x, place);
    place[14] = -(float)m->h * 0.55f * gone;
    place[13] = -(float)m->h * 0.5f * gone;
    shift[12] = -(float)m->w / 2;
    shift[13] = -(float)m->h / 2;
    multiply(seen, place, mvp);
    multiply(mvp, shift, mvp);

    /* the sun and the eye, seen from the board */
    const float sun_at[3] = { -0.50f, 0.58f, 0.645f };
    float sun[3], from[3], eye[3], at_eye[3] = { 0, sinf(tilt) * away, cosf(tilt) * away };
    onto(place, sun_at, sun);
    for (int i = 0; i < 3; i++) from[i] = at_eye[i] - place[12 + i];
    onto(place, from, eye);
    eye[0] += (float)m->w / 2;
    eye[1] += (float)m->h / 2;
    float light[4] = { a->dark ? 0.10f : 1.75f, a->dark ? 0.10f : 0.55f, a->dark ? 1 : 0, 1 - gone };

    glBindFramebuffer(GL_FRAMEBUFFER, ms_fbo);
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glActiveTexture(GL_TEXTURE2);
    glBindSampler(2, 0);
    glBindTexture(GL_TEXTURE_2D, grain);
    glActiveTexture(GL_TEXTURE1);
    glBindSampler(1, 0);
    glBindTexture(GL_TEXTURE_2D, holes);
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
    glBindTexture(GL_TEXTURE_2D, distances);
    const GLuint progs[3] = { wall_prog, ball_prog, floor_prog };
    const marble *b = v->b;
    for (int i = 0; i < 3 && wall_count; i++) {             /* the nearest first: what they hide is not drawn */
        GLuint p = progs[i];
        glUseProgram(p);
        glUniformMatrix4fv(glGetUniformLocation(p, "mvp"), 1, GL_FALSE, mvp);
        glUniform1i(glGetUniformLocation(p, "distances"), 0);
        glUniform1i(glGetUniformLocation(p, "holes"), 1);
        glUniform1i(glGetUniformLocation(p, "grain"), 2);
        glUniform2f(glGetUniformLocation(p, "size"), (float)m->w, (float)m->h);
        glUniform3fv(glGetUniformLocation(p, "sun"), 1, sun);
        glUniform3fv(glGetUniformLocation(p, "eye"), 1, eye);
        glUniform3f(glGetUniformLocation(p, "ball"), b->x, b->y, b->z);
        /* the lamp goes out as it falls: what is left of its light comes up through the hole */
        float lamp = light[2] * (b->z < 0 ? expf(4 * b->z) : 1);
        glUniform4f(glGetUniformLocation(p, "day"), light[0], light[1], lamp, light[3]);
        glUniform4f(glGetUniformLocation(p, "goal"), (float)m->gx + 0.5f, (float)m->gy + 0.5f, v->won, 0);
        if (p == ball_prog) {
            glUniformMatrix3fv(glGetUniformLocation(p, "turn"), 1, GL_FALSE, b->turn);
            glBindVertexArray(ball_vao);
            glDrawElements(GL_TRIANGLES, ball_count, GL_UNSIGNED_SHORT, (void *)0);
        } else {
            glBindVertexArray(board_vao);
            if (p == floor_prog) glDrawArrays(GL_TRIANGLES, 0, wall_first);
            else glDrawArrays(GL_TRIANGLES, wall_first, wall_count);
        }
    }

    glUseProgram(table_prog);
    glBindVertexArray(none_vao);
    glUniformMatrix4fv(glGetUniformLocation(table_prog, "mvp"), 1, GL_FALSE, seen);
    glUniform3f(glGetUniformLocation(table_prog, "reach"), 3 * half_h, 3 * half_h, TABLE);
    if (a->dark) glUniform3f(glGetUniformLocation(table_prog, "color"), 0.085f, 0.095f, 0.12f);
    else glUniform3f(glGetUniformLocation(table_prog, "color"), 0.86f, 0.87f, 0.86f);
    glUniform4f(glGetUniformLocation(table_prog, "board"), half_w, half_h + 6 * gone * gone, 0.9f, -1.0f - 12 * gone);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, ms_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, res_fbo);
    glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    static const GLenum done[2] = { GL_COLOR_ATTACHMENT0, GL_DEPTH_ATTACHMENT };
    glInvalidateFramebuffer(GL_READ_FRAMEBUFFER, 2, done);  /* no need to write them to memory */
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_DEPTH_TEST);
    glUseProgram(copy_prog);
    glUniform1i(glGetUniformLocation(copy_prog, "picture"), 0);
    glBindTexture(GL_TEXTURE_2D, res_tex);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    return 0;
}
