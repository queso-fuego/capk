#ifndef _CAPK_ZLIB_H
#define _CAPK_ZLIB_H
/* zlib (libz, part of the NDK since API 3): only unpacking, and the checksum. */
#include <stddef.h>
typedef unsigned char Byte, Bytef;
typedef unsigned int uInt;
typedef unsigned long uLong;
typedef struct z_stream_s {
    const Bytef *next_in;
    uInt avail_in;
    uLong total_in;
    Bytef *next_out;
    uInt avail_out;
    uLong total_out;
    const char *msg;
    struct internal_state *state;
    void *(*zalloc)(void *opaque, uInt items, uInt size);       /* NULL: malloc */
    void (*zfree)(void *opaque, void *address);
    void *opaque;
    int data_type;
    uLong adler, reserved;
} z_stream;
#define Z_NO_FLUSH 0
#define Z_OK 0
#define Z_STREAM_END 1
/* window_bits: 15 for zlib's format, -15 for raw deflate (as in zip files), 31 for gzip */
int inflateInit2_(z_stream *s, int window_bits, const char *version, int stream_size);
#define inflateInit2(s, window_bits) inflateInit2_(s, window_bits, "1.2.11", (int)sizeof(z_stream))
int inflate(z_stream *s, int flush);
int inflateEnd(z_stream *s);
uLong crc32(uLong crc, const Bytef *data, uInt n);      /* crc 0 to start */
#endif
