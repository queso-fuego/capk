#include "forecast.h"
#include "json.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

/* 51.507 is asked for as 51.51 */
void forecast_url(char *s, size_t n, double lat, double lon)
{
    snprintf(s, n, "https://api.open-meteo.com/v1/forecast?latitude=%.2f&longitude=%.2f"
             "&current=temperature_2m,relative_humidity_2m,apparent_temperature,is_day,precipitation,weather_code,wind_speed_10m,wind_direction_10m"
             "&hourly=temperature_2m,precipitation_probability,precipitation,weather_code,is_day"
             "&daily=weather_code,temperature_2m_max,temperature_2m_min,sunrise,sunset,precipitation_probability_max,uv_index_max"
             "&timeformat=unixtime&timezone=auto&forecast_days=%d", lat, lon, DAYS);
}

void places_url(char *s, size_t n, const char *name)
{
    size_t k = (size_t)snprintf(s, n, "https://geocoding-api.open-meteo.com/v1/search?count=20&language=en&format=json&name=");
    for (; *name && k + 4 < n; name++) {
        unsigned char c = (unsigned char)*name;
        if ((c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || c == '-') s[k++] = (char)c;
        else k += (size_t)snprintf(s + k, n - k, "%%%02X", c);
    }
    s[k] = 0;
}

static float num(json v) { return (float)json_num(v); }
static int code_of(json v)
{
    double d = json_num(v);
    return d >= 0 && d < 100 ? (int)d : -1;
}
static int64_t time_of(json v)
{
    double d = json_num(v);
    return d > 0 && d < 1e11 ? (int64_t)d : 0;
}

int forecast_read(forecast *to, const char *body, size_t size)
{
    json all = json_open(body, size), now = json_key(all, "current"), h = json_key(all, "hourly"), d = json_key(all, "daily");
    static forecast f;
    memset(&f, 0, sizeof f);
    f.lat = to->lat;
    f.lon = to->lon;
    f.fetched = to->fetched;
    double offset = json_num(json_key(all, "utc_offset_seconds"));
    f.offset = fabs(offset) < 100000 ? (int)offset : 0;
    f.t = time_of(json_key(now, "time"));
    f.temp = num(json_key(now, "temperature_2m"));
    f.feels = num(json_key(now, "apparent_temperature"));
    f.humid = num(json_key(now, "relative_humidity_2m"));
    f.wet = num(json_key(now, "precipitation"));
    f.wind = num(json_key(now, "wind_speed_10m"));
    f.from = num(json_key(now, "wind_direction_10m"));
    f.code = code_of(json_key(now, "weather_code"));
    f.is_day = json_num(json_key(now, "is_day")) > 0;

    json t = json_first(json_key(h, "time")), a = json_first(json_key(h, "temperature_2m")), b = json_first(json_key(h, "precipitation_probability")),
         c = json_first(json_key(h, "precipitation")), e = json_first(json_key(h, "weather_code")), g = json_first(json_key(h, "is_day"));
    for (; t.p && f.nhours < HOURS; f.nhours++) {
        int64_t at = time_of(t);
        if (!at || (f.nhours && at <= f.hours[f.nhours - 1].t)) break;
        f.hours[f.nhours] = (hour){ at, num(a), num(c), num(b), (int16_t)code_of(e), json_num(g) > 0 };
        t = json_next(t); a = json_next(a); b = json_next(b); c = json_next(c); e = json_next(e); g = json_next(g);
    }
    t = json_first(json_key(d, "time")); a = json_first(json_key(d, "temperature_2m_min")); b = json_first(json_key(d, "temperature_2m_max"));
    c = json_first(json_key(d, "precipitation_probability_max")); e = json_first(json_key(d, "weather_code")); g = json_first(json_key(d, "uv_index_max"));
    json rise = json_first(json_key(d, "sunrise")), set = json_first(json_key(d, "sunset"));
    for (; t.p && f.ndays < DAYS; f.ndays++) {
        int64_t at = time_of(t);
        if (!at || (f.ndays && at <= f.days[f.ndays - 1].t)) break;
        f.days[f.ndays] = (day){ at, time_of(rise), time_of(set), num(a), num(b), num(c), num(g), code_of(e) };
        t = json_next(t); a = json_next(a); b = json_next(b); c = json_next(c); e = json_next(e); g = json_next(g);
        rise = json_next(rise); set = json_next(set);
    }
    if (!f.t || isnan(f.temp) || !f.nhours || !f.ndays) return -1;
    *to = f;
    return 0;
}

int places_read(place *p, int max, const char *body, size_t size)
{
    json all = json_open(body, size);
    if (!all.p || *all.p != '{') return -1;
    int n = 0;
    for (json r = json_first(json_key(all, "results")); r.p && n < max; r = json_next(r)) {
        place q = { .lat = json_num(json_key(r, "latitude")), .lon = json_num(json_key(r, "longitude")) };
        char part[48], land[48];
        if (!(fabs(q.lat) <= 90) || !(fabs(q.lon) <= 180) || !json_str(json_key(r, "name"), q.name, sizeof q.name)) continue;
        json_str(json_key(r, "admin1"), part, sizeof part);
        json_str(json_key(r, "country"), land, sizeof land);
        snprintf(q.region, sizeof q.region, "%s%s%s", strcmp(part, q.name) ? part : "", *part && *land && strcmp(part, q.name) ? ", " : "", land);
        p[n++] = q;
    }
    return n;
}

int forecast_hour(const forecast *f, int64_t t)
{
    for (int i = 0; i < f->nhours; i++) if (t >= f->hours[i].t && t < f->hours[i].t + 3600) return i;
    return -1;
}
int forecast_day(const forecast *f, int64_t t)
{
    for (int i = 0; i < f->ndays; i++)
        if (t >= f->days[i].t && t < (i + 1 < f->ndays ? f->days[i + 1].t : f->days[i].t + 86400)) return i;
    return -1;
}

int forecast_at(const forecast *f, int64_t t, float *temp, int *code, int *is_day)
{
    if (f->t && t - f->t < 5400) { *temp = f->temp; *code = f->code; *is_day = f->is_day; return 1; }
    int i = forecast_hour(f, t);
    if (i < 0 || isnan(f->hours[i].temp)) return 0;
    *temp = f->hours[i].temp;
    *code = f->hours[i].code;
    *is_day = f->hours[i].day;
    return 1;
}

/* the World Meteorological Organization's numbers, those of them that Open-Meteo uses */
const char *forecast_words(int code)
{
    static const struct { int code; const char *words; } known[] = {
        { 0, "Clear" }, { 1, "Mostly clear" }, { 2, "Partly cloudy" }, { 3, "Cloudy" }, { 45, "Fog" }, { 48, "Freezing fog" },
        { 51, "Light drizzle" }, { 53, "Drizzle" }, { 55, "Heavy drizzle" }, { 56, "Freezing drizzle" }, { 57, "Freezing drizzle" },
        { 61, "Light rain" }, { 63, "Rain" }, { 65, "Heavy rain" }, { 66, "Freezing rain" }, { 67, "Freezing rain" },
        { 71, "Light snow" }, { 73, "Snow" }, { 75, "Heavy snow" }, { 77, "Snow grains" }, { 80, "Light showers" }, { 81, "Showers" },
        { 82, "Heavy showers" }, { 85, "Snow showers" }, { 86, "Heavy snow showers" }, { 95, "Thunderstorm" },
        { 96, "Thunderstorm, hail" }, { 99, "Thunderstorm, hail" } };
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) if (known[i].code == code) return known[i].words;
    return "Unknown";
}

const char *wind_name(float from)
{
    static const char *const names[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    return from >= 0 && from <= 360 ? names[(int)(from / 45 + 0.5f) % 8] : "";
}
