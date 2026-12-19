#include "sense.h"
#include <math.h>

#define DEG 57.29578f                   /* degrees in a radian */

/* up, in the device's axes, as right and up on a screen that is turned */
static void on_screen(float x, float y, int turned, float *right, float *top)
{
    switch (turned) {
    case 90:  *right = -y; *top = x; break;
    case 180: *right = -x; *top = -y; break;
    case 270: *right = y; *top = -x; break;
    default:  *right = x; *top = y;
    }
}

float heading(const float q[4], int turned)
{
    float x = q[0], y = q[1], z = q[2], w = q[3];
    /* east and north of the device's three axes */
    float xe = 1 - 2 * (y * y + z * z), xn = 2 * (x * y + w * z);
    float ye = 2 * (x * y - w * z), yn = 1 - 2 * (x * x + z * z);
    float ze = 2 * (x * z + w * y), zn = 2 * (y * z - w * x);
    float right, te, tn;
    on_screen(xe, ye, turned, &right, &te);
    on_screen(xn, yn, turned, &right, &tn);
    /* The screen's top lies over the horizon's direction while the phone is flat, and its back (-z) does
       while it stands. In between both do in part, and their sum goes smoothly from one to the other. */
    float b = atan2f(te - ze, tn - zn) * DEG;
    return b < 0 ? b + 360 : b;
}

float turn_to(float a, float b)
{
    float d = fmodf(b - a, 360);
    return d > 180 ? d - 360 : d < -180 ? d + 360 : d;
}

const char *wind(float bearing)
{
    static const char *const names[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    return names[(int)floorf(bearing / 45 + 0.5f) & 7];
}

static float clamp1(float x) { return x < -1 ? -1 : x > 1 ? 1 : x; }
static float length(vec v) { return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z); }
static float from_edge(float roll) { return roll - 90 * roundf(roll / 90); }

level level_of(vec up, level_zero zero, int turned, int was_flat)
{
    level l = { .flat = 1 };
    float g = length(up);
    if (g < 1e-3f) return l;                        /* falling: no way is up */
    /* 45 degrees, but a phone held near that does not go to and fro */
    l.flat = fabsf(up.z) / g > (was_flat ? 0.64f : 0.77f);
    if (l.flat) {
        float x = asinf(clamp1(up.x / g)) * DEG - zero.x, y = asinf(clamp1(up.y / g)) * DEG - zero.y;
        on_screen(x, y, turned, &l.right, &l.top);
        l.off = asinf(clamp1(hypotf(sinf(x / DEG), sinf(y / DEG)))) * DEG;
    } else {
        float right, top;
        on_screen(up.x, up.y, turned, &right, &top);
        l.roll = atan2f(right, top) * DEG - zero.lean;
        l.lean = from_edge(l.roll);
        l.off = fabsf(l.lean);
    }
    return l;
}

void zero_at(level_zero *zero, vec up, int flat)
{
    float g = length(up);
    if (g < 1e-3f) return;
    if (flat) {
        zero->x = asinf(clamp1(up.x / g)) * DEG;
        zero->y = asinf(clamp1(up.y / g)) * DEG;
    } else zero->lean = from_edge(atan2f(up.x, up.y) * DEG);
}

float height(float p, float sea) { return 44330.77f * (1 - powf(p / sea, 0.1902632f)); }

float follow(smooth *s, float in, long long t, float secs)
{
    float dt = (float)(t - s->t) * 1e-9f;
    s->value += (!s->t || dt < 0 || dt > 2 ? 1 : 1 - expf(-dt / secs)) * (in - s->value);
    s->t = t;
    return s->value;
}
