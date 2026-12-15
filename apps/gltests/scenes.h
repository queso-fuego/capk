/* gltests' scenes: each draws with GLES 3 behind the 5x7 bars (see main.c). A new scene is a
 * file with one of these, and a line in main.c's table. */
#include "capk.h"

typedef struct {
    const char *name;                 /* its tab in the top bar */
    void (*init)(capk_app *a);        /* at app_init: check its settings in kept */
    void (*fresh)(capk_app *a);       /* make its programs and buffers: a new GL context */
    void (*draw)(capk_app *a, float t);   /* each frame, after the clear; t in seconds */
    /* its controls and label in the bottom bar (the 5x7 canvas), and a tap on them or on the
       scene: 1 if it was taken */
    void (*bar)(capk_app *a, capk_canvas *c, capk_box bar);
    int  (*tap)(capk_app *a, capk_box bar, float x, float y, float t);
    const char *(*info)(void);        /* its setting in words, for the log: "20000 particles" */
} gl_scene;

/* kept across restarts (capk_keep): the scene and each scene's settings */
#define KEPT_MAGIC 0x676c7431u        /* "glt1": change with the layout */
typedef struct {
    uint32_t magic;
    int scene;
    int particles;                    /* the particles scene's count */
} gl_kept;
extern gl_kept kept;

extern const gl_scene particles_scene;

/* main.c: the frame rate, measured over the last half second (0 until known); the colors of
   the bars and buttons */
extern float gl_fps;
typedef struct { uint32_t bar, key, key_ink, key_on, ink; float bg[3]; } gl_palette;
const gl_palette *gl_colors(const capk_app *a);
int gl_scale(const capk_app *a);
capk_box gl_bottom_bar(const capk_app *a);   /* where the scene's controls go, in full */
