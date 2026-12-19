/* What a sound file says of itself: title, artist, album, its place in that, its cover and how
 * long it is, read from the file's own tags, without Android. */
#ifndef MUSIC_TAGS_H
#define MUSIC_TAGS_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    char *title, *artist, *album;       /* UTF-8, malloc'd; NULL if not said */
    int disc, track;                    /* 0: not said */
    int64_t ms;                         /* 0: not known */
    uint8_t *cover;                     /* a JPEG or PNG file, malloc'd, or NULL */
    size_t cover_size;
} tags;

/* Reads MP3 (ID3v2 and ID3v1), FLAC, Ogg (Vorbis and Opus), MP4 (M4A) and WAV files, told apart
   by what is in them; cover 0 leaves the cover out, which is quicker. 0, or -1 if fd is none
   of these, and *t is then empty. fd stays open. */
int  tags_read(int fd, int cover, tags *t);
void tags_free(tags *t);

#endif
