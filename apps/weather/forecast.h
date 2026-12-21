/* The weather of a place, from Open-Meteo (https://open-meteo.com): the addresses to ask at, what comes back,
 * and what it is called. Nothing here knows the network or the screen. */
#ifndef FORECAST_H
#define FORECAST_H
#include <stddef.h>
#include <stdint.h>

enum { HOURS = 192, DAYS = 8 };

typedef struct { char name[64], region[96]; double lat, lon; int here; } place;      /* here: where the phone is */

/* numbers that did not come are NAN, codes -1; metric, times in s since 1970 */
typedef struct {
    int64_t t;
    float temp, wet, chance;            /* C; mm; % */
    int16_t code, day;                  /* what it is like (forecast_words); day: the sun is up */
} hour;
typedef struct {
    int64_t t, rise, set;               /* t: where it begins, by the clocks there; rise 0: no sunrise */
    float low, high, chance, uv;
    int code;
} day;
typedef struct {
    double lat, lon;                    /* what was asked for */
    int64_t fetched;
    int offset;                         /* s that the clocks there are ahead of UTC */
    int64_t t;                          /* what it is like now */
    float temp, feels, humid, wet, wind, from;     /* %; mm; km/h; degrees it blows from */
    int code, is_day, nhours, ndays;
    hour hours[HOURS];
    day days[DAYS];
} forecast;

/* where to ask. A place is given on two decimals: about a km, and no more is told of it */
void forecast_url(char *s, size_t n, double lat, double lon);
void places_url(char *s, size_t n, const char *name);
/* what came. 0, or -1 if it is not a forecast: f is as it was then */
int  forecast_read(forecast *f, const char *body, size_t size);
/* the places of that name, the best known first; how many, or -1 if it is no answer */
int  places_read(place *p, int max, const char *body, size_t size);

/* the hour that t is in, or -1; and the day */
int  forecast_hour(const forecast *f, int64_t t);
int  forecast_day(const forecast *f, int64_t t);
/* what it is like at t, now or later: from `now` if that is not old, else as it was forecast. 0 if unknown */
int  forecast_at(const forecast *f, int64_t t, float *temp, int *code, int *is_day);

const char *forecast_words(int code);
const char *wind_name(float from);      /* "NW" */
#endif
