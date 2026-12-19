/* The songs: the sound files in shared storage, with what their tags say. */
#ifndef MUSIC_LIBRARY_H
#define MUSIC_LIBRARY_H
#include "capk.h"

#ifndef STORAGE                         /* tests/music_test.c has its own */
#define STORAGE "/storage/emulated/0"
#endif
#define PATH 1024

typedef struct {
    int id;                             /* from 1 on; not kept in the file */
    char *path;                         /* NULL: a file that another app had opened here */
    char *title, *artist, *album;       /* never NULL; the title is the file's name if it has none */
    int disc, track;
    int64_t ms;                         /* 0: not known */
    int64_t size, changed;              /* to see that a file is not the one read before */
    int here;                           /* it was there when last looked for */
    int bad;                            /* it did not play */
} song;

enum { BY_TITLE, BY_ARTIST, BY_ALBUM };

/* A song stays where it is in memory as long as the app runs, whether its file is there or not. */
extern song **songs;                    /* all ever seen, in no order */
extern int nsongs;

void  library_load(capk_app *a);        /* those known from last time */
/* look for songs on a thread, reading the tags of new files; changed(app, news) is called when they
   are in, news 1 if any came, went or changed. Finds what the app has the permission to read. */
void  library_scan(capk_app *a, void (*changed)(capk_app *a, int news));
int   library_scanning(int *done, int *of);     /* 1 while it does; files read so far, and how many there are */
song *library_path(const char *path);   /* the one there, or NULL */
song *library_given(int fd, const char *name);  /* a song for a file without a path; fd stays open */
int   library_list(song ***list, int by);       /* those that are here, in that order; *list is realloc'd */
int   is_song(const char *name);        /* by its ending */

#endif
