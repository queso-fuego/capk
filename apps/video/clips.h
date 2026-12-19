/* The videos in shared storage, and a small picture of each. */
#ifndef VIDEO_CLIPS_H
#define VIDEO_CLIPS_H
#include "capk.h"

#define STORAGE "/storage/emulated/0"
#define PATH 1024

typedef struct {
    char *path, *name;                  /* the name without its folder and ending */
    int64_t size, changed;              /* bytes; when, in seconds since 1970 */
    int here;                           /* it was there when last looked for */
    enum { UNKNOWN, ASKED, KNOWN, BAD } state;  /* of the rest */
    capk_canvas still;                  /* px NULL: none, or not now */
    capk_video_info about;
    unsigned drawn;                     /* when it was last shown, to let go of the others */
} clip;

enum { BY_DATE, BY_NAME };

/* A clip stays where it is in memory as long as the app runs, whether its file is there or not. */
extern clip **list;                     /* those that are here, in order */
extern int nlist;

void  clips_scan(capk_app *a, void (*changed)(capk_app *a));    /* look for them, on a thread */
int   clips_scanning(void);
void  clips_sort(int by);
clip *clips_path(const char *path);     /* the one there, or NULL */
/* c is on the screen: get its picture, at most max pixels big, on a thread, one after another;
   changed(app) is called when it is there */
void  clips_show(clip *c, int max);

#endif
