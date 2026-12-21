/* The playlists: each a name and songs in an order of its own, in the app's playlists.txt. */
#ifndef MUSIC_PLAYLISTS_H
#define MUSIC_PLAYLISTS_H
#include "library.h"

typedef struct {
    char *path;
    song *s;                            /* NULL: the library has never seen it */
} entry;
typedef struct {
    int id;                             /* from 1 on, kept in the file */
    char name[64];
    entry *e;                           /* no song twice. One whose file is gone stays: it may come back */
    int n;
} playlist;

extern playlist *lists;                 /* the newest last */
extern int nlists;

void playlists_load(capk_app *a);       /* after library_load */
int  playlists_save(capk_app *a);       /* if anything changed: 0, or -1 if that failed */
void playlists_resolve(void);           /* the library has other songs now */

/* These change it in memory. A playlist moves when one is made or deleted: keep its id. */
int  playlist_new(void);                /* its id, with a name such as "Playlist 2"; 0 without memory */
void playlist_delete(int id);
playlist *playlist_of(int id);          /* or NULL */
void playlist_rename(playlist *p, const char *name);    /* a blank one changes nothing */
int  playlist_find(const playlist *p, const song *s);   /* its place in e, or -1 */
int  playlist_add(playlist *p, song *s);                /* at the end: 0 (also if it is there), or -1 */
void playlist_remove(playlist *p, int i);
void playlist_move(playlist *p, int from, int to);      /* e[from] becomes e[to], those between move up */
int  playlist_count(const playlist *p, int64_t *ms);    /* the songs that are here, and how long they are */

#endif
