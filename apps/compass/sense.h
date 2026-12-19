/* What the sensors' numbers mean: angles in degrees, pressures in hPa, heights in meters. */
#ifndef SENSE_H
#define SENSE_H

typedef struct { float x, y, z; } vec;

/* Where the screen points: the compass bearing, 0 to 360, of its top edge while it lies flat, and of
   what is behind it while it stands. q: a rotation vector's x, y, z, w. turned: capk_rotation. */
float heading(const float q[4], int turned);
/* b's bearing as seen from a: -180 to 180, above 0 to the right */
float turn_to(float a, float b);
const char *wind(float bearing);                    /* "N", "NE" ... */

/* How the phone is held. up is the accelerometer's reading, which at rest points up. */
typedef struct {
    int flat;                           /* it lies, rather than stands on an edge */
    float off;                          /* how far from level, at least 0 */
    float right, top;                   /* lying: how much higher these edges of the screen are */
    float roll;                         /* standing: how far the screen is turned to the left */
    float lean;                         /* the same from the nearest edge it can stand on */
} level;
/* what counts as level, if not the true one: where the phone was when the user said so */
typedef struct { float x, y, lean; } level_zero;
level level_of(vec up, level_zero zero, int turned, int was_flat);
/* the zero that makes up level; lying and standing have one each, and the other is left */
void zero_at(level_zero *zero, vec up, int flat);

/* the height at pressure p, where it is sea at sea level: the standard atmosphere's */
float height(float p, float sea);

/* A reading that jitters, smoothed: value follows what is put in within some `secs` seconds. After two
   without any it starts again. t: the event's time in ns. */
typedef struct { float value; long long t; } smooth;
float follow(smooth *s, float in, long long t, float secs);

#endif
