/* What the weather looks like, drawn: sun, moon, clouds and what falls out of them */
#ifndef SKY_H
#define SKY_H
#include "capk.h"
/* in the square b, whose background is back; code as forecast_words; on is_day 0 the moon is out */
void sky_draw(capk_canvas *c, capk_box b, int code, int is_day, uint32_t back, int dark);
#endif
