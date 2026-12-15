#ifndef _CAPK_ANDROID_FONT_MATCHER_H
#define _CAPK_ANDROID_FONT_MATCHER_H
/* AFontMatcher (libandroid, API 29): the system font that draws some text in a family
   ("sans-serif", "serif", "monospace", ...), as the system's own text would. */
#include <stdint.h>
#include <stdbool.h>
#include <android/font.h>

enum {
    AFAMILY_VARIANT_DEFAULT = 0, AFAMILY_VARIANT_COMPACT = 1, AFAMILY_VARIANT_ELEGANT = 2
};

typedef struct AFontMatcher AFontMatcher;
AFontMatcher *AFontMatcher_create(void);
void AFontMatcher_destroy(AFontMatcher *matcher);
void AFontMatcher_setStyle(AFontMatcher *matcher, uint16_t weight, bool italic);
void AFontMatcher_setLocales(AFontMatcher *matcher, const char *language_tags);  /* "en-US" */
void AFontMatcher_setFamilyVariant(AFontMatcher *matcher, uint32_t variant);
/* the font for text (UTF-16, n code units, n > 0); *run (if not NULL) gets how many units
   from the start it can draw. Close the result with AFont_close. */
AFont *AFontMatcher_match(const AFontMatcher *matcher, const char *family, const uint16_t *text,
                          const uint32_t n, uint32_t *run);
#endif
