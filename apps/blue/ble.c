/* The formats: the Bluetooth Core Specification Supplement, part A (advertisements), and the GATT
 * Specification Supplement (values). The makers' own data is not in there; what is said of it here is
 * widely known. */
#include "ble.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t le(const uint8_t *d, int n)             /* n bytes, the lowest first */
{
    uint32_t v = 0;
    while (n--) v = v << 8 | d[n];
    return v;
}
static int32_t sle(const uint8_t *d, int n)
{
    uint32_t v = le(d, n);
    return n < 4 && d[n - 1] & 0x80 ? (int32_t)(v | ~0u << 8 * n) : (int32_t)v;
}

/* ------------------------------------------------------------------ UUIDs */

#define BASE "-0000-1000-8000-00805f9b34fb"

int ble_short(const char *uuid)
{
    if (strlen(uuid) != 36 || strcmp(uuid + 8, BASE) || strncmp(uuid, "0000", 4)) return -1;
    return (int)strtoul(uuid, NULL, 16);
}
/* a short number without a name; there until the next one */
static const char *unnamed(const char *what, const char *uuid)
{
    static char s[24];
    if (ble_short(uuid) < 0) return uuid;
    snprintf(s, sizeof s, "%s %.4s", what, uuid + 4);
    return s;
}
const char *ble_service(const char *uuid)
{
    const char *s = ble_service_name(ble_short(uuid));
    return s ? s : unnamed("Service", uuid);
}
const char *ble_value(const char *uuid)
{
    const char *s = ble_value_name(ble_short(uuid));
    return s ? s : unnamed("Value", uuid);
}

/* n: 2, 4 or 16 bytes, the lowest first */
static void uuid_text(char s[UUID_TEXT], const uint8_t *d, int n)
{
    if (n < 16) { snprintf(s, UUID_TEXT, "%08lx" BASE, (unsigned long)le(d, n)); return; }
    int k = 0;
    for (int i = 15; i >= 0; i--) {
        k += snprintf(s + k, (size_t)(UUID_TEXT - k), "%02x", d[i]);
        if (i == 12 || i == 10 || i == 8 || i == 6) s[k++] = '-';
    }
}

/* ------------------------------------------------------------------ text */

/* size bytes as text, without what cannot be shown; 0 if they are not text */
static int plain(char *s, size_t n, const uint8_t *d, int size)
{
    size_t k = 0;
    while (size && !d[size - 1]) size--;                /* some fill it up with zeros */
    int ok = size > 0;
    for (int i = 0; i < size; ) {
        int more = d[i] < 0x80 ? 0 : d[i] >> 5 == 6 ? 1 : d[i] >> 4 == 14 ? 2 : d[i] >> 3 == 30 ? 3 : -1;
        if (more < 0 || i + more >= size || d[i] < 32 || d[i] == 127) more = -1;
        for (int j = 1; j <= more; j++) if (d[i + j] >> 6 != 2) { more = -1; break; }
        if (more < 0) { ok = 0; i++; continue; }
        if (k + (size_t)more + 1 < n) { memcpy(s + k, d + i, (size_t)more + 1); k += (size_t)more + 1; }
        i += more + 1;
    }
    s[k] = 0;
    return ok;
}

void ble_hex(char *s, size_t n, const uint8_t *d, int size)
{
    size_t k = 0;
    *s = 0;
    for (int i = 0; i < size && k + 4 < n; i++) k += (size_t)snprintf(s + k, n - k, i ? " %02x" : "%02x", d[i]);
}

/* ------------------------------------------------------------------ advertisements */

static void add_service(advert *a, const uint8_t *d, int n)
{
    char s[UUID_TEXT];
    uuid_text(s, d, n);
    for (int i = 0; i < a->nservices; i++) if (!strcmp(a->service[i], s)) return;
    if (a->nservices < SERVICES) strcpy(a->service[a->nservices++], s);
}

void ble_parse(advert *a, const uint8_t *d, int size)
{
    *a = (advert){ .power = NO_POWER, .flags = -1, .maker = -1 };
    int whole = 0;                                      /* the name is not a shortened one */
    for (int at = 0; at < size && d[at] && at + 1 + d[at] <= size; at += 1 + d[at]) {
        int type = d[at + 1], n = d[at] - 1;
        const uint8_t *p = d + at + 2;
        int wide = type == 0x02 || type == 0x03 || type == 0x14 || type == 0x16 ? 2 : type == 0x04 || type == 0x05 || type == 0x1f || type == 0x20 ? 4
                   : type == 0x06 || type == 0x07 || type == 0x15 || type == 0x21 ? 16 : 0;
        if (type == 0x16 || type == 0x20 || type == 0x21) {     /* the data of one service */
            if (n >= wide) add_service(a, p, wide);
        } else if (wide) {
            for (; n >= wide; n -= wide, p += wide) add_service(a, p, wide);
        } else if ((type == 0x08 && !whole) || type == 0x09) {
            plain(a->name, sizeof a->name, p, n);
            whole = type == 0x09;
        } else if (type == 0x01 && n) a->flags = p[0];
        else if (type == 0x0a && n) a->power = (int8_t)p[0];
        else if (type == 0x19 && n >= 2) a->look = (int)le(p, 2);
        else if (type == 0xff && n >= 2) {
            a->maker = (int)le(p, 2);
            a->nsaid = n - 2 < MAKER_BYTES ? n - 2 : MAKER_BYTES;
            memcpy(a->said, p + 2, (size_t)a->nsaid);
        }
    }
}

static int serves(const advert *a, int id)
{
    for (int i = 0; i < a->nservices; i++) if (ble_short(a->service[i]) == id) return 1;
    return 0;
}

/* Swift Pair: Windows offers to pair what sends it, whoever made that */
#define SWIFT_PAIR(a) ((a)->maker == 0x06 && (a)->nsaid && (a)->said[0] == 3)

const char *ble_made_by(const advert *a)
{
    const char *s = a->maker >= 0 && !SWIFT_PAIR(a) ? ble_maker_name(a->maker) : NULL;
    for (int i = 0; !s && i < a->nservices; i++) {
        int id = ble_short(a->service[i]);
        /* a company's own service, and not one that is there for all to use */
        if (id >= 0xfc00 && id != 0xfe2c && id != 0xfff6 && id != 0xfeaa && id != 0xfd6f && id != 0xfe59) s = ble_service_name(id);
    }
    return s;
}

const char *ble_guess(const advert *a)
{
    const char *s = a->look ? ble_kind_name(a->look) : NULL;
    if (s) return s;
    if (a->maker == 0x4c && a->nsaid) {                 /* Apple's data says what it is for */
        switch (a->said[0]) {
        case 0x02: return "Beacon";
        case 0x07: return "Headphones";                 /* AirPods and Beats */
        case 0x09: case 0x0a: return "TV or speaker";   /* AirPlay */
        case 0x0c: case 0x0f: case 0x10: return "Phone, watch or computer";
        case 0x12: return "Find My tag or device";
        }
    }
    if (a->maker == 0x06 && a->nsaid && a->said[0] == 1) return "Windows computer";
    static const struct { int id; const char *what; } known[] = {
        { 0x180d, "Heart rate sensor" }, { 0x1812, "Keyboard, mouse or remote" }, { 0x1816, "Bicycle sensor" },
        { 0x1818, "Bicycle power meter" }, { 0x1826, "Fitness machine" }, { 0x181d, "Scales" }, { 0x1809, "Thermometer" },
        { 0x1810, "Blood pressure meter" }, { 0x181a, "Weather sensor" }, { 0x1814, "Running sensor" }, { 0x1808, "Glucose meter" },
        { 0xfeed, "Tile tag" }, { 0xfd84, "Tile tag" }, { 0xfd5a, "SmartTag" }, { 0xfe33, "Chipolo tag" }, { 0xfe65, "Chipolo tag" },
        { 0xfe0f, "Light" }, { 0xfeaa, "Beacon" }, { 0xfff6, "Smart home device" }, { 0xfd6f, "Phone" }, { 0xfe2c, "Headphones or the like" } };
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) if (serves(a, known[i].id)) return known[i].what;
    return NULL;
}

/* ------------------------------------------------------------------ values */

typedef struct { char *s; size_t n, k; } out;
__attribute__((format(printf, 2, 3))) static void put(out *o, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(o->s + o->k, o->n - o->k, fmt, ap);
    va_end(ap);
    if (k > 0) o->k += (size_t)k < o->n - o->k ? (size_t)k : o->n - o->k - 1;
}

/* the medical devices' numbers (IEEE 11073): 16 bits, 12 of them the digits, or 32, with 24; NAN is not one */
static double digits(int32_t m, int32_t most, int e) { return m >= most - 1 || m <= -most + 1 ? (double)NAN : m * pow(10, e); }
static double medical16(const uint8_t *d)
{
    int v = (int)le(d, 2), m = v & 0xfff, e = v >> 12;
    return digits(m > 0x7ff ? m - 0x1000 : m, 0x7ff, e > 7 ? e - 16 : e);
}
static double medical32(const uint8_t *d) { return digits(sle(d, 3), 0x7fffff, (int8_t)d[3]); }

static void put_time(out *o, const uint8_t *d)          /* 7 bytes */
{
    put(o, "%04d-%02d-%02d %02d:%02d:%02d", (int)le(d, 2), d[2], d[3], d[4], d[5], d[6]);
}

static int say_heart(out *o, const uint8_t *d, int n)
{
    int flags = d[0], at = flags & 1 ? 3 : 2;
    if (n < at) return 0;
    put(o, "%d bpm", (int)le(d + 1, at - 1));
    if ((flags & 6) == 4) put(o, ", no contact with the skin");
    if (flags & 8 && n >= at + 2) { put(o, ", %d kJ", (int)le(d + at, 2)); }
    if (flags & 8) at += 2;
    if (flags & 16 && n >= at + 2) {
        put(o, ", beats of");
        for (; n >= at + 2; at += 2) put(o, " %d", (int)(le(d + at, 2) * 1000 / 1024));
        put(o, " ms");
    }
    return 1;
}

static int say_pressure(out *o, const uint8_t *d, int n)
{
    if (n < 7) return 0;
    put(o, "%.0f/%.0f %s", medical16(d + 1), medical16(d + 3), d[0] & 1 ? "kPa" : "mmHg");
    int at = d[0] & 2 ? 14 : 7;
    if (d[0] & 4 && n >= at + 2) put(o, ", pulse %.0f", medical16(d + at));
    if (d[0] & 2 && n >= 14) { put(o, ", "); put_time(o, d + 7); }
    return 1;
}

static int say_weight(out *o, const uint8_t *d, int n)
{
    if (n < 3) return 0;
    double v = le(d + 1, 2);
    if (d[0] & 1) put(o, "%.2f lb", v * 0.01);
    else put(o, "%.2f kg", v * 0.005);
    if (d[0] & 2 && n >= 10) { put(o, ", "); put_time(o, d + 3); }
    return 1;
}

static int say_plug(out *o, const uint8_t *d, int n)            /* PnP ID */
{
    if (n < 7) return 0;
    const char *maker = d[0] == 1 ? ble_maker_name((int)le(d + 1, 2)) : NULL;
    if (maker) put(o, "%s", maker);
    else put(o, "%s maker %04x", d[0] == 2 ? "USB" : "Bluetooth", (unsigned)le(d + 1, 2));
    put(o, ", product %04x, version %x.%x.%x", (unsigned)le(d + 3, 2), d[6], d[5] >> 4, d[5] & 15);
    return 1;
}

/* what is just a number: so many bytes (below 0: with a sign), times scale */
static const struct { uint16_t id; int8_t bytes, places; double scale; const char *unit; } numbers[] = {
    { 0x2a07, -1, 0, 1, " dBm" }, { 0x2a19, 1, 0, 1, "%" }, { 0x2a2c, 2, 2, 0.01, "\302\260" },
    { 0x2a6c, -3, 2, 0.01, " m" }, { 0x2a6d, 4, 1, 0.001, " hPa" }, { 0x2a6e, -2, 2, 0.01, " \302\260C" },
    { 0x2a6f, 2, 2, 0.01, "%" }, { 0x2a70, 2, 2, 0.01, " m/s" }, { 0x2a71, 2, 1, 0.01, "\302\260" },
    { 0x2a72, 2, 2, 0.01, " m/s" }, { 0x2a73, 2, 1, 0.01, "\302\260" }, { 0x2a76, 1, 0, 1, "" },
    { 0x2a77, 2, 1, 0.1, " W/m\302\262" }, { 0x2a78, 2, 0, 1, " mm" }, { 0x2a79, -1, 0, 1, " \302\260C" },
    { 0x2a7a, -1, 0, 1, " \302\260C" }, { 0x2a7b, -1, 0, 1, " \302\260C" }, { 0x2a80, 1, 0, 1, " years" },
    { 0x2a8d, 1, 0, 1, " bpm" }, { 0x2a8e, 2, 2, 0.01, " m" }, { 0x2a92, 1, 0, 1, " bpm" },
    { 0x2a98, 2, 2, 0.005, " kg" }, { 0x2aee, 2, 2, 0.01, " A" }, { 0x2af2, 3, 0, 1, " kWh" },
    { 0x2afb, 3, 2, 0.01, " lx" }, { 0x2b05, 3, 1, 0.1, " W" }, { 0x2b18, 2, 2, 1 / 64.0, " V" },
    { 0x2b8c, 2, 0, 1, " ppm" } };

static int say_number(out *o, int id, const uint8_t *d, int n)
{
    for (size_t i = 0; i < sizeof numbers / sizeof *numbers; i++) {
        int bytes = numbers[i].bytes;
        if (numbers[i].id != id || abs(bytes) > n) continue;
        double v = bytes < 0 ? (double)sle(d, -bytes) : (double)le(d, bytes);
        put(o, "%.*f%s", numbers[i].places, v * numbers[i].scale, numbers[i].unit);
        return 1;
    }
    return 0;
}

/* 1 if it knew what it is */
static int say_known(out *o, int id, const uint8_t *d, int n)
{
    static const char *const places[] = { "Elsewhere", "Chest", "Wrist", "Finger", "Hand", "Ear lobe", "Foot" };
    if (say_number(o, id, d, n)) return 1;
    switch (id) {
    case 0x2a01:                                        /* appearance */
        if (n < 2) return 0;
        put(o, "%s", ble_kind_name((int)le(d, 2)) ? ble_kind_name((int)le(d, 2)) : "Unknown");
        return 1;
    case 0x2a04:                                        /* how often it would like to be asked */
        if (n < 8) return 0;
        put(o, "every %g to %g ms, may skip %d, gives up after %d ms", (int)le(d, 2) * 1.25, (int)le(d + 2, 2) * 1.25,
            (int)le(d + 4, 2), (int)le(d + 6, 2) * 10);
        return 1;
    case 0x2a08: case 0x2a2b:                           /* a date and time; the current one */
        if (n < 7) return 0;
        put_time(o, d);
        return 1;
    case 0x2a1c: case 0x2a1e:                           /* a thermometer's */
        if (n < 5) return 0;
        put(o, "%.1f \302\260%c", medical32(d + 1), d[0] & 1 ? 'F' : 'C');
        return 1;
    case 0x2a35: case 0x2a36: return say_pressure(o, d, n);
    case 0x2a37: return say_heart(o, d, n);
    case 0x2a38: put(o, "%s", d[0] < 7 ? places[d[0]] : "Unknown"); return 1;
    case 0x2a50: return say_plug(o, d, n);
    case 0x2a53:                                        /* running */
        if (n < 4) return 0;
        put(o, "%.1f km/h, %d steps/min", le(d + 1, 2) / 256.0 * 3.6, d[3]);
        return 1;
    case 0x2a5b:                                        /* cycling: what it has counted so far */
        if (n < (d[0] & 1 ? 7 : 5)) return 0;
        if (d[0] & 1) put(o, "%lu turns of the wheel", (unsigned long)le(d + 1, 4));
        if (d[0] & 2 && n >= (d[0] & 1 ? 9 : 3)) put(o, "%s%d of the pedals", d[0] & 1 ? ", " : "", (int)le(d + (d[0] & 1 ? 7 : 1), 2));
        return o->k > 0;
    case 0x2a5e: case 0x2a5f:                           /* a pulse oximeter */
        if (n < 5) return 0;
        put(o, "%.0f%% oxygen, pulse %.0f", medical16(d + 1), medical16(d + 3));
        return 1;
    case 0x2a63:
        if (n < 4) return 0;
        put(o, "%d W", (int)sle(d + 2, 2));
        return 1;
    case 0x2a9d: return say_weight(o, d, n);
    }
    return 0;
}

void ble_say(char *s, size_t n, const char *uuid, const uint8_t *d, int size)
{
    out o = { s, n, 0 };
    *s = 0;
    if (size <= 0) { put(&o, "empty"); return; }
    if (say_known(&o, ble_short(uuid), d, size) || plain(s, n, d, size)) return;
    o.k = 0;
    if (size > 1 || d[0] > 9) ble_hex(s, n, d, size);
    else put(&o, "%d", d[0]);                           /* a switch, or a small number */
}
