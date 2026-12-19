/* A track: the places that someone came by, and the GPX file it is kept in, which other apps and web
 * pages read too. */
#ifndef TRACK_H
#define TRACK_H
#include <stdint.h>

typedef struct { double lat, lon; float alt; } spot;        /* degrees; m, or NAN */
typedef struct {
    spot *p;
    int n, cap;
    double length;                      /* m */
    float low, high;                    /* the altitudes, or NAN */
} track;

double track_between(spot a, spot b);               /* m */
/* Is b, right to within `accuracy` m, a place to go on to from a? A phone that lies still seems to walk
   about by as much as it is inaccurate, and that must not count. */
int  track_moved(spot a, spot b, float accuracy);
int  track_add(track *t, spot s);                   /* 0, or -1: no memory */
void track_clear(track *t);

/* m east and north of `from`: near it, the earth is flat */
void track_flat(spot from, spot s, double *east, double *north);

/* A file being written. It is a whole GPX file after every point, so that nothing is lost when the
   phone goes out. */
typedef struct { int fd; long end; } gpx;           /* end: where the next point goes */
int  gpx_begin(gpx *g, const char *path);           /* 0, or -1: it exists already, or cannot be made */
int  gpx_add(gpx *g, spot s, int64_t ms);           /* ms since 1970, UTC */
/* how long it is, and how many seconds it took: kept at the file's start, for a list of many */
int  gpx_sum(gpx *g, double length, int seconds);
int  gpx_end(gpx *g);

int  gpx_about(const char *path, double *length, int *seconds);     /* what gpx_sum put there: 0 or -1 */
int  gpx_load(const char *path, track *t);          /* t as it was before if it returns -1 */

#endif
