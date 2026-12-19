/* Shapes with smooth edges, at places between pixels: capk_line and capk_circle have neither, which
 * shows on a dial that turns slowly. */
#ifndef SHAPES_H
#define SHAPES_H
#include "capk.h"

typedef struct { float x, y; } point;

/* a convex shape of n corners (at most 8), in either order */
void shape_fill(capk_canvas *c, const point *p, int n, uint32_t color);
void shape_line(capk_canvas *c, point a, point b, float thick, uint32_t color);
void shape_disc(capk_canvas *c, point at, float r, uint32_t color);
/* the part of that disc on the side of the line through `on` that (nx, ny), a unit vector, points to */
void shape_part(capk_canvas *c, point at, float r, point on, float nx, float ny, uint32_t color);

#endif
