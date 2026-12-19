/* maze's levels and the marble that rolls through them: no Android and no GL in here.
 *
 * Lengths are in cells, x to the right and y up the screen; the cell (x, y) reaches from x, y to
 * x + 1, y + 1. z is up out of the board, 0 on its floor. */
#ifndef WORLD_H
#define WORLD_H
#include <stdint.h>

#define LEVELS 99
#define MAX_W 9
#define MAX_H 15
#define WALL 0.08f                      /* half as thick as a wall is */
#define TOP 0.34f                       /* how high the walls are */
#define RIM 0.36f                       /* the frame reaches this far out of the cells */
#define RADIUS 0.2f                     /* the marble's */
#define CUP 0.32f                       /* the goal's radius, and how deep it is */
#define CUP_DEEP 0.12f
#define STEP (1 / 240.0f)               /* seconds that marble_step takes the marble on */
#define PULL 50.0f                      /* how fast a marble on a board that stood upright would get faster */

enum { RIGHT, UP, LEFT, DOWN };
extern const int side_x[4], side_y[4];  /* from a cell to the one on that side */

typedef struct { float x0, y0, x1, y1; } wall;
typedef struct { float x, y, r; } hole;                     /* r 0: none */
typedef struct {
    int level, w, h, holes;
    int sx, sy, gx, gy;                                     /* the cells of the start and the goal */
    uint8_t open[MAX_H][MAX_W];                             /* bit 1 << RIGHT...: no wall on that side */
    hole hole[MAX_H][MAX_W];                                /* each lies within its cell */
    wall walls[4 + (MAX_W + MAX_H) * MAX_H];                /* the frame's four, then those inside */
    int nwalls;
} maze;

void  maze_make(maze *m, int level);                        /* 1..LEVELS, the same each time */
float maze_distance(const maze *m, float x, float y);       /* to the nearest wall; below 0 inside one */
/* the sides to leave each cell by, from the start to the goal: how many, at most MAX_W * MAX_H */
int   maze_way(const maze *m, uint8_t *sides);

enum { ROLLING, FALLING, HOME };
typedef struct {
    int state;
    float x, y, z, vx, vy, vz;                              /* of its middle: RADIUS up when it rolls */
    float turn[9];                                          /* a rotation matrix, its columns in turn */
    float since;                                            /* seconds in this state */
    float hit;                                              /* the hardest knock against a wall, until it is set to 0 */
    int cx, cy;                                             /* the cell of the hole that it falls into */
} marble;

void marble_start(const maze *m, marble *b);
/* on by STEP, on a board that leans by lean_x to the right and lean_y up the screen, in radians */
void marble_step(const maze *m, marble *b, float lean_x, float lean_y);

#endif
