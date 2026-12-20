/* The playing of songs: a thread decodes ahead into a ring of sound that capk_audio_start's
 * callback plays from. Every function here is for the main thread. */
#ifndef MUSIC_PLAYER_H
#define MUSIC_PLAYER_H
#include "capk.h"

typedef struct {
    int id;                             /* the song being heard, or about to be; 0: none */
    int64_t ms;                         /* where in it */
    capk_decode_info about;             /* what it is; all 0 while it opens */
    int wants_next;                     /* that song is decoded to its end: player_next can go on without a gap */
    int next;                           /* the one that player_next asked for is heard now, said once; its id may be the same */
    int done;                           /* and heard to its end, with none after it */
    int failed;                         /* a song that does not play, said once; or 0 */
    int lost;                           /* the sound goes out at another rate now: play it again from ms */
} player_state;

/* play song id from ms on: at once if on is 1, as with player_run, which then need not come first
   (and would let the old song be heard), else when that is next on. Takes fd, and reads the file
   from its start whatever its offset is. A song asked for again is only moved in. */
void player_play(capk_app *a, int fd, int id, int64_t ms, int on);
void player_next(int fd, int id);       /* play it right after the last one */
void player_stop(void);                 /* none */
/* sound on (1) or held (0); a little after it is held, the phone's audio stream is closed. -1:
   there is no stream, and it is held. */
int  player_run(capk_app *a, int on);
void player_quiet(int on);              /* play more quietly, while something else is said */
void player_now(player_state *st);
/* the n samples that were heard last, at most PLAYER_HEARD, in mono, the oldest first: their
   rate, or 0 if there are none yet */
#define PLAYER_HEARD 4096
int  player_heard(float *out, int n);

#endif
