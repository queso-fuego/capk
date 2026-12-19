/* maze's picture, with OpenGL ES 3: see scene.c */
#ifndef SCENE_H
#define SCENE_H
#include "capk.h"
#include "world.h"

typedef struct {
    const maze *m;
    const marble *b;
    float lean_x, lean_y;       /* the board's, in radians, as marble_step's */
    float enter;                /* a new board coming: 0 not there yet, 1 in its place */
    float won;                  /* seconds since the goal was reached, or -1 */
    capk_box room;              /* where on the screen the board should be */
} view;

void scene_fresh(void);                             /* a new GL context */
int  scene_draw(const capk_app *a, const view *v);  /* 0, or -1 if this GPU cannot */

#endif
