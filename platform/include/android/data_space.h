#ifndef _CAPK_ANDROID_DATA_SPACE_H
#define _CAPK_ANDROID_DATA_SPACE_H
/* A few color spaces: a standard, a transfer function and a range, or'ed together. */
enum ADataSpace {
    ADATASPACE_UNKNOWN = 0,
    ADATASPACE_SRGB = 142671872,            /* BT709 primaries, sRGB transfer, full range */
    ADATASPACE_SCRGB_LINEAR = 406913024,    /* BT709 primaries, linear, extended range */
    ADATASPACE_DISPLAY_P3 = 143261696       /* DCI-P3 primaries, sRGB transfer, full range */
};
#endif
