#include "json.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const json nothing = { NULL, NULL };

static const char *space(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
    return p;
}

/* past the string at p, or NULL */
static const char *past_string(const char *p, const char *end)
{
    for (p++; p < end && *p != '"'; p++) if (*p == '\\') p++;
    return p < end ? p + 1 : NULL;
}

/* past the value at p, or NULL. Brackets are only counted: what is in them is looked at when it is asked for */
static const char *past(const char *p, const char *end)
{
    if (p >= end) return NULL;
    if (*p == '"') return past_string(p, end);
    if (*p != '{' && *p != '[') {
        const char *s = p;
        while (p < end && !strchr(",]} \n\r\t", *p)) p++;
        return p > s ? p : NULL;
    }
    size_t deep = 0;
    while (p < end) {
        if (*p == '"') { if (!(p = past_string(p, end))) return NULL; continue; }
        if (*p == '{' || *p == '[') deep++;
        if ((*p == '}' || *p == ']') && !--deep) return p + 1;
        p++;
    }
    return NULL;
}

/* a value starts at p, somewhere before end, where what it is in ends */
static json value(const char *p, const char *end)
{
    p = space(p, end);
    return past(p, end) ? (json){ p, end } : nothing;
}

json json_open(const char *text, size_t size) { return value(text, text + size); }

json json_key(json o, const char *name)
{
    size_t n = strlen(name);
    if (!o.p || *o.p != '{') return nothing;
    const char *p = space(o.p + 1, o.end), *e;
    while (p < o.end && *p == '"' && (e = past_string(p, o.end))) {
        int is = (size_t)(e - p) == n + 2 && !memcmp(p + 1, name, n);
        p = space(e, o.end);
        if (p >= o.end || *p != ':') break;
        json v = value(p + 1, o.end);
        if (is || !v.p) return v;
        p = space(past(v.p, v.end), o.end);
        if (p >= o.end || *p != ',') break;
        p = space(p + 1, o.end);
    }
    return nothing;
}

json json_first(json a)
{
    if (!a.p || *a.p != '[') return nothing;
    const char *p = space(a.p + 1, a.end);
    return p < a.end && *p != ']' ? value(p, a.end) : nothing;
}
json json_next(json v)
{
    if (!v.p) return nothing;
    const char *p = space(past(v.p, v.end), v.end);
    return p < v.end && *p == ',' ? value(p + 1, v.end) : nothing;
}

double json_num(json v)
{
    char s[40];
    const char *e = v.p ? past(v.p, v.end) : NULL;
    size_t n = e ? (size_t)(e - v.p) : 0;
    if (!n || n >= sizeof s) return NAN;
    memcpy(s, v.p, n);
    s[n] = 0;
    if (!strcmp(s, "true")) return 1;
    if (!strcmp(s, "false")) return 0;
    if (*s != '-' && (*s < '0' || *s > '9')) return NAN;        /* null, or a string */
    char *stop;
    double d = strtod(s, &stop);
    return *stop || !isfinite(d) ? (double)NAN : d;
}

static int hex4(const char *p, const char *end, unsigned *u)
{
    *u = 0;
    if (end - p < 4) return 0;
    for (int i = 0; i < 4; i++) {
        int c = p[i], d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
        if (d < 0) return 0;
        *u = *u << 4 | (unsigned)d;
    }
    return 1;
}

static size_t utf8(unsigned u, char *d)
{
    if (u < 0x80) { d[0] = (char)u; return 1; }
    if (u < 0x800) { d[0] = (char)(0xc0 | u >> 6); d[1] = (char)(0x80 | (u & 63)); return 2; }
    if (u < 0x10000) { d[0] = (char)(0xe0 | u >> 12); d[1] = (char)(0x80 | (u >> 6 & 63)); d[2] = (char)(0x80 | (u & 63)); return 3; }
    d[0] = (char)(0xf0 | u >> 18); d[1] = (char)(0x80 | (u >> 12 & 63)); d[2] = (char)(0x80 | (u >> 6 & 63)); d[3] = (char)(0x80 | (u & 63));
    return 4;
}

int json_str(json v, char *s, size_t n)
{
    size_t k = 0;
    *s = 0;
    if (!v.p || *v.p != '"') return 0;
    const char *end = past_string(v.p, v.end) - 1;              /* its last quote */
    for (const char *p = v.p + 1; p < end; ) {
        char d[4];
        size_t m = 1;
        if (*p != '\\') {                                       /* one character, whole */
            d[0] = *p++;
            while (m < 4 && p < end && ((unsigned char)*p & 0xc0) == 0x80 && (unsigned char)d[0] >= 0xc0) d[m++] = *p++;
        } else {
            static const char from[] = "nrtbf", to[] = "\n\r\t\b\f";
            const char *at = strchr(from, p[1]);
            unsigned u, low;
            if (p[1] == 'u' && hex4(p + 2, end, &u)) {
                p += 6;
                if (u >= 0xd800 && u < 0xdc00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u' && hex4(p + 2, end, &low) && low >= 0xdc00 && low < 0xe000) {
                    u = 0x10000 + ((u & 0x3ff) << 10 | (low & 0x3ff));
                    p += 6;
                }
                if (!u || (u >= 0xd800 && u < 0xe000)) u = 0xfffd;
                m = utf8(u, d);
            } else {
                d[0] = at ? to[at - from] : p[1];
                p += 2;
            }
        }
        if (k + m >= n) break;
        memcpy(s + k, d, m);
        k += m;
    }
    s[k] = 0;
    return 1;
}
