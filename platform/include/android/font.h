#ifndef _CAPK_ANDROID_FONT_H
#define _CAPK_ANDROID_FONT_H
/* AFont (libandroid, API 29): a system font that AFontMatcher_match found, as a file. A
   variable font's file comes with the axis values (weight, for one) the match asks for. */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

enum {
    AFONT_WEIGHT_MIN = 0, AFONT_WEIGHT_THIN = 100, AFONT_WEIGHT_EXTRA_LIGHT = 200,
    AFONT_WEIGHT_LIGHT = 300, AFONT_WEIGHT_NORMAL = 400, AFONT_WEIGHT_MEDIUM = 500,
    AFONT_WEIGHT_SEMI_BOLD = 600, AFONT_WEIGHT_BOLD = 700, AFONT_WEIGHT_EXTRA_BOLD = 800,
    AFONT_WEIGHT_BLACK = 900, AFONT_WEIGHT_MAX = 1000
};

typedef struct AFont AFont;
void AFont_close(AFont *font);
const char *AFont_getFontFilePath(const AFont *font);      /* valid until AFont_close */
uint16_t AFont_getWeight(const AFont *font);
bool AFont_isItalic(const AFont *font);
const char *AFont_getLocale(const AFont *font);            /* NULL if it has none */
size_t AFont_getCollectionIndex(const AFont *font);        /* the font's index in a .ttc */
size_t AFont_getAxisCount(const AFont *font);
uint32_t AFont_getAxisTag(const AFont *font, uint32_t axis);
float AFont_getAxisValue(const AFont *font, uint32_t axis);
#endif
