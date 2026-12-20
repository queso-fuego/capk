#include "track.h"
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RADIUS 6371008.8                /* the earth's mean one, m */
#define RAD 0.017453292519943295

double track_between(spot a, spot b)
{
    /* the haversine formula, which is exact for near places too */
    double y = sin((b.lat - a.lat) * RAD / 2), x = sin((b.lon - a.lon) * RAD / 2);
    double h = y * y + cos(a.lat * RAD) * cos(b.lat * RAD) * x * x;
    return 2 * RADIUS * asin(sqrt(h < 1 ? h : 1));
}

int track_moved(spot a, spot b, float accuracy)
{
    return track_between(a, b) >= (double)fmaxf(accuracy, 5);
}

int track_add(track *t, spot s)
{
    if (t->n == t->cap) {
        int cap = t->cap ? 2 * t->cap : 256;
        spot *p = realloc(t->p, (size_t)cap * sizeof *p);
        if (!p) return -1;
        t->p = p;
        t->cap = cap;
    }
    if (!t->n) t->low = t->high = NAN;
    else t->length += track_between(t->p[t->n - 1], s);
    t->low = fminf(t->low, s.alt);      /* these take the other one for a NAN */
    t->high = fmaxf(t->high, s.alt);
    t->p[t->n++] = s;
    return 0;
}

void track_clear(track *t)
{
    free(t->p);
    memset(t, 0, sizeof *t);
}

void track_flat(spot from, spot s, double *east, double *north)
{
    /* the short way round, also where the longitude goes from 180 to -180 */
    *east = (fmod(s.lon - from.lon + 540, 360) - 180) * RAD * RADIUS * cos(from.lat * RAD);
    *north = (s.lat - from.lat) * RAD * RADIUS;
}

/* ------------------------------------------------------------------ GPX 1.1 */

/* the start, with a sum in it that is always as long */
#define HEAD "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n" \
             "<gpx version=\"1.1\" creator=\"capk\" xmlns=\"http://www.topografix.com/GPX/1/1\">\n<trk>\n<desc>"
#define SUM "%9.3f km in %4d:%02d:%02d"
#define TAIL "</trkseg>\n</trk>\n</gpx>\n"

static int put(gpx *g, long at, const char *s, int n)
{
    return lseek(g->fd, at, SEEK_SET) == at && write(g->fd, s, (size_t)n) == n ? 0 : -1;
}

int gpx_begin(gpx *g, const char *path)
{
    char s[512];
    g->fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0664);
    if (g->fd < 0) return -1;
    int n = snprintf(s, sizeof s, HEAD SUM "</desc>\n<trkseg>\n" TAIL, 0.0, 0, 0, 0);
    g->end = n - (long)strlen(TAIL);
    return put(g, 0, s, n);
}

int gpx_add(gpx *g, spot s, int64_t ms)
{
    char text[256], ele[40] = "", when[32];
    struct tm tm;
    time_t t = (time_t)(ms / 1000);
    gmtime_r(&t, &tm);
    strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &tm);
    if (!isnan(s.alt)) snprintf(ele, sizeof ele, "<ele>%.1f</ele>", (double)s.alt);
    /* 7 digits are 1 cm. Over the old end, and in one go with the new one */
    int n = snprintf(text, sizeof text, "<trkpt lat=\"%.7f\" lon=\"%.7f\">%s<time>%s</time></trkpt>\n" TAIL,
                     s.lat, s.lon, ele, when);
    if (put(g, g->end, text, n)) return -1;
    g->end += n - (long)strlen(TAIL);
    return 0;
}

int gpx_sum(gpx *g, double length, int seconds)
{
    char s[64];
    int n = snprintf(s, sizeof s, SUM, length / 1000, seconds / 3600, seconds / 60 % 60, seconds % 60);
    return put(g, (long)strlen(HEAD), s, n);
}

int gpx_end(gpx *g)
{
    int r = close(g->fd);
    g->fd = -1;
    return r;
}

static int sum_in(const char *text, double *length, int *seconds)
{
    const char *s = strstr(text, "<desc>");
    int h, m, sec;
    if (!s || sscanf(s + 6, "%lf km in %d:%d:%d", length, &h, &m, &sec) != 4) return -1;
    *length *= 1000;
    *seconds = h * 3600 + m * 60 + sec;
    return 0;
}

int gpx_about(const char *path, double *length, int *seconds)
{
    char s[512];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, s, sizeof s - 1);
    close(fd);
    s[n > 0 ? n : 0] = 0;
    return sum_in(s, length, seconds);
}

/* the number in the attribute, as in lat="1.5", of the tag that ends at end */
static int number(const char *tag, const char *end, const char *name, double *v)
{
    const char *s = strstr(tag, name);
    if (!s || s >= end) return -1;
    char *stop;
    s += strlen(name);
    *v = strtod(s, &stop);
    return stop == s || !isfinite(*v) ? -1 : 0;
}

/* It reads what gpx_add wrote, not all that a GPX file may be */
int gpx_load(const char *path, track *t)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    long size = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    char *text = size >= 0 && size < 64 << 20 ? malloc((size_t)size + 1) : NULL;
    int ok = text && !fseek(f, 0, SEEK_SET) && fread(text, 1, (size_t)size, f) == (size_t)size;
    fclose(f);
    track new = { 0 };
    if (ok) {
        text[size] = 0;
        ok = strstr(text, "<gpx") != NULL;
    }
    for (char *s = text; ok && (s = strstr(s, "<trkpt")); ) {
        char *end = strchr(s, '>'), *over = end && end[-1] == '/' ? end : strstr(s, "</trkpt>");
        double lat, lon, alt;
        if (!end || !over) break;
        char was = *over;
        *over = 0;                      /* or a height that is not there is looked for in all the rest */
        if (!number(s, end, "lat=\"", &lat) && !number(s, end, "lon=\"", &lon) && fabs(lat) <= 90 && fabs(lon) <= 180)
            ok = !track_add(&new, (spot){ lat, lon, number(end, over, "<ele>", &alt) ? NAN : (float)alt });
        *over = was;
        s = over;
    }
    free(text);
    if (!ok) { track_clear(&new); return -1; }
    track_clear(t);
    *t = new;
    return 0;
}
