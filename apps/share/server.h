/* share's web server: one thread, any number of browsers at once (poll). It knows nothing of
 * Android, so tests/share_test.c runs it on the host. */
#ifndef SERVER_H
#define SERVER_H
#include <stddef.h>
#include <stdint.h>

enum { SHARE_SIGNED_IN, SHARE_LOCKED, SHARE_STARTED, SHARE_MOVED, SHARE_DONE, SHARE_FAILED };
typedef struct {
    int what;
    char peer[16];              /* the browser's address */
    /* a file on its way, from STARTED to DONE or FAILED */
    int id;                     /* no two alike in a run of the server */
    int up;                     /* to the phone */
    char path[1024];            /* in the root; from DONE on the name an upload really got */
    int64_t done, total;        /* bytes */
} share_event;

typedef struct {
    int listener;               /* from share_listen; closed at the end */
    int stop;                   /* the server ends once this can be read */
    const char *root;           /* the directory it shows */
    char code[7];               /* six digits, which get a browser in */
    char key[33];               /* what it then has as a cookie: 32 random characters */
    const char *page;           /* the web page, all of it */
    size_t page_size;
    void (*tell)(void *user, const share_event *e);     /* on the server's thread */
    void *user;
} share_config;

/* a listening socket on addr (network byte order), at the first free port of ten from *port on,
   which *port then is; or -1 */
int  share_listen(uint32_t addr, int *port);
void share_serve(const share_config *cfg);
#endif
