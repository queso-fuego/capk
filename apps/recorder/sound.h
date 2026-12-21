/* The recorder's sound, on threads of its own: a memo recorded, played, and looked through. All of these are
 * called on the main thread, and what they call back is on it too. */
#ifndef SOUND_H
#define SOUND_H
#include "capk.h"

/* Recording, one channel, into the stream file path (see capk_encode_open), which can be played whatever
   ends the app. rec_stop writes the rest; over() then says that the file is closed, bad if something could
   not be written. rec_failed: that is known already, as when the phone is full. */
int  rec_start(capk_app *a, const char *path, void (*over)(int bad));   /* 0 or -1 */
void rec_hold(int held);
void rec_stop(capk_app *a);
int  rec_failed(void);
int64_t rec_ms(void);
#define LEVELS_A_SECOND 20
int  rec_levels(uint8_t *d, int n);     /* how loud the last n were, the newest last, 0..255; how many there were */

/* Playing a file; it starts held, at its beginning. At the end it holds again, back there. */
int  play_open(const char *path);       /* 0 or -1 */
void play_close(capk_app *a);
void play_go(capk_app *a, int on);
int  play_on(capk_app *a);              /* it plays; to be asked now and then, as it holds itself at the end */
void play_seek(int64_t ms);
int64_t play_ms(void);

/* how loud a whole file is, in PEAKS parts of the same length: peaks[0..n), as they come */
#define PEAKS 240
extern uint8_t peaks[PEAKS];
int  peaks_done(void);
void peaks_of(const char *path);        /* NULL: none, and what is going on ends */

int64_t length_of(const char *path);    /* ms, or -1 if it is no sound; any thread */
#endif
