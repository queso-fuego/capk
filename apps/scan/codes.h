/* Finding QR codes and barcodes in a picture, and reading them. Nothing here knows of Android or
 * keeps state, so it runs on any thread, and on the host for tests/scan_test.c. */
#ifndef CODES_H
#define CODES_H
#include "capk.h"

enum { CODE_QR, CODE_EAN13, CODE_EAN8, CODE_UPCA, CODE_UPCE, CODE_128, CODE_39 };
#define CODE_TEXT 8900                  /* the longest, as UTF-8, with its 0 */
typedef struct { float x, y; } spot;
typedef struct {
    int kind;
    spot at[4];                         /* its corners in the picture, in order around it */
    char text[CODE_TEXT];
} code;

const char *code_name(int kind);
/* the codes in gray, w x h pixels of brightness: how many, at most max. negative: look for light
   ones on dark instead */
int codes_find(const uint8_t *gray, int w, int h, int negative, code *out, int max);

/* qrread.c: the modules of a QR code, size * size of them, row by row, 1 dark: its text's length,
   or -1 if it cannot be read */
int qr_read(const uint8_t *grid, int size, char text[CODE_TEXT]);
/* bars.c: only the barcodes */
int bars_find(const uint8_t *gray, int w, int h, code *out, int max);

#endif
