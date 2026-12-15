/*
 * mkdex: write the classes.dex of an app that an alarm must be able to start (WAKE := 1).
 *
 *   mkdex classes.dex
 *
 * Android loads an app's native code by itself only for a NativeActivity. A process started
 * for a broadcast needs a class of the app's own to load it, so this writes the bytecode of
 * one class, always the same, with no Java compiler. In Java it would be:
 *
 *   package capk;
 *   public final class Wake extends android.content.BroadcastReceiver {
 *       static { System.loadLibrary("main"); }
 *       public Wake() { super(); }
 *       public native void onReceive(android.content.Context c, android.content.Intent i);
 *   }
 *
 * onReceive is Java_capk_Wake_onReceive in runtime/wake.c.
 * Format: https://source.android.com/docs/core/runtime/dex-format (version 035).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t dex[2048];              /* the file is under 1 KiB */
static uint32_t pos;

static void p8(uint32_t v) { dex[pos++] = (uint8_t)v; }
static void p16(uint32_t v) { p8(v); p8(v >> 8); }
static void p32(uint32_t v) { p16(v); p16(v >> 16); }
static void uleb(uint32_t v) { for (; v > 0x7f; v >>= 7) p8(v | 0x80); p8(v); }
static void align4(void) { while (pos & 3) p8(0); }
static void set32(uint32_t at, uint32_t v) { for (int i = 0; i < 4; i++) dex[at + (uint32_t)i] = (uint8_t)(v >> 8 * i); }

/* Every table is sorted, as the format asks: strings by their characters, types by string,
   prototypes by return type and parameters, methods by class, name and prototype. */
enum { S_CLINIT, S_INIT, S_RECEIVER, S_CONTEXT, S_INTENT, S_WAKE, S_STRING, S_SYSTEM, S_V, S_VL, S_VLL,
       S_LOADLIBRARY, S_MAIN, S_ONRECEIVE, NSTRINGS };
static const char *const strings[NSTRINGS] = {
    "<clinit>", "<init>", "Landroid/content/BroadcastReceiver;", "Landroid/content/Context;",
    "Landroid/content/Intent;", "Lcapk/Wake;", "Ljava/lang/String;", "Ljava/lang/System;", "V", "VL",
    "VLL", "loadLibrary", "main", "onReceive" };

enum { T_RECEIVER, T_CONTEXT, T_INTENT, T_WAKE, T_STRING, T_SYSTEM, T_VOID, NTYPES };
static const uint8_t types[NTYPES] = { S_RECEIVER, S_CONTEXT, S_INTENT, S_WAKE, S_STRING, S_SYSTEM, S_V };

enum { P_NONE, P_CONTEXT_INTENT, P_STRING, NPROTOS };                  /* all return void */
static const struct { uint8_t shorty, n, param[2]; } protos[NPROTOS] = {
    { S_V, 0, { 0, 0 } }, { S_VLL, 2, { T_CONTEXT, T_INTENT } }, { S_VL, 1, { T_STRING, 0 } } };

enum { M_SUPER_INIT, M_CLINIT, M_INIT, M_ONRECEIVE, M_LOADLIBRARY, NMETHODS };
static const struct { uint8_t type, proto, name; } methods[NMETHODS] = {
    { T_RECEIVER, P_NONE, S_INIT }, { T_WAKE, P_NONE, S_CLINIT }, { T_WAKE, P_NONE, S_INIT },
    { T_WAKE, P_CONTEXT_INTENT, S_ONRECEIVE }, { T_SYSTEM, P_STRING, S_LOADLIBRARY } };

enum { ACC_PUBLIC = 1, ACC_STATIC = 8, ACC_FINAL = 0x10, ACC_NATIVE = 0x100, ACC_CONSTRUCTOR = 0x10000 };
#define NO_INDEX 0xffffffffu

/* { const-string v0, "main"; invoke-static {v0}, System.loadLibrary; return-void } */
static const uint16_t clinit[] = { 0x001a, S_MAIN, 0x1071, M_LOADLIBRARY, 0x0000, 0x000e };
/* { invoke-direct {v0 = this}, BroadcastReceiver.<init>; return-void } */
static const uint16_t init[] = { 0x1070, M_SUPER_INIT, 0x0000, 0x000e };

/* a code item; its offset */
static uint32_t code(uint32_t ins, const uint16_t *insns, uint32_t n)
{
    align4();
    uint32_t at = pos;
    p16(1); p16(ins); p16(1); p16(0);       /* registers, of them arguments, outgoing, tries */
    p32(0); p32(n);                         /* no debug info */
    for (uint32_t i = 0; i < n; i++) p16(insns[i]);
    return at;
}

static uint32_t rol(uint32_t v, int n) { return v << n | v >> (32 - n); }

/* SHA-1 (FIPS 180-4), for the header's signature field */
static void sha1(const uint8_t *p, uint32_t n, uint8_t out[20])
{
    uint32_t h[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
    uint32_t total = (n + 9 + 63) / 64 * 64;
    for (uint32_t at = 0; at < total; at += 64) {
        uint32_t w[80] = { 0 };
        for (uint32_t i = 0; i < 64; i++) {
            uint32_t k = at + i, b = k < n ? p[k] : k == n ? 0x80 : 0;
            if (k >= total - 4) b = n * 8 >> 8 * (total - 1 - k) & 0xff;      /* the length, in bits */
            w[i / 4] = w[i / 4] << 8 | b;
        }
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f = i < 20 ? ((b & c) | (~b & d)) + 0x5a827999 : i < 40 ? (b ^ c ^ d) + 0x6ed9eba1
                       : i < 60 ? ((b & c) | (b & d) | (c & d)) + 0x8f1bbcdc : (b ^ c ^ d) + 0xca62c1d6;
            uint32_t t = rol(a, 5) + f + e + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    for (int i = 0; i < 20; i++) out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}

static uint32_t adler32(const uint8_t *p, uint32_t n)
{
    uint32_t a = 1, b = 0;
    while (n--) { a = (a + *p++) % 65521; b = (b + a) % 65521; }
    return b << 16 | a;
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: mkdex classes.dex\n"); return 2; }

    /* the header and the tables have fixed sizes; the data they point to follows them */
    const uint32_t string_ids = 0x70, type_ids = string_ids + 4 * NSTRINGS, proto_ids = type_ids + 4 * NTYPES,
                   method_ids = proto_ids + 12 * NPROTOS, class_defs = method_ids + 8 * NMETHODS,
                   data = class_defs + 32;
    pos = data;

    uint32_t clinit_at = code(0, clinit, sizeof clinit / sizeof *clinit);
    uint32_t init_at = code(1, init, sizeof init / sizeof *init);

    uint32_t params[NPROTOS] = { 0 }, first_params = 0, nparams = 0;
    for (int i = 0; i < NPROTOS; i++) {
        if (!protos[i].n) continue;
        align4();
        params[i] = pos;
        if (!nparams++) first_params = pos;
        p32(protos[i].n);
        for (int k = 0; k < protos[i].n; k++) p16(protos[i].param[k]);
    }

    uint32_t string_at[NSTRINGS];
    for (int i = 0; i < NSTRINGS; i++) {
        string_at[i] = pos;
        uleb((uint32_t)strlen(strings[i]));
        for (const char *s = strings[i]; ; s++) { p8((uint8_t)*s); if (!*s) break; }
    }

    /* the class: no fields, two direct methods, one virtual; a method's index is given as the
       difference from the one before it in its list */
    uint32_t class_data = pos;
    uleb(0); uleb(0); uleb(2); uleb(1);
    uleb(M_CLINIT); uleb(ACC_STATIC | ACC_CONSTRUCTOR); uleb(clinit_at);
    uleb(M_INIT - M_CLINIT); uleb(ACC_PUBLIC | ACC_CONSTRUCTOR); uleb(init_at);
    uleb(M_ONRECEIVE); uleb(ACC_PUBLIC | ACC_NATIVE); uleb(0);

    align4();
    uint32_t map = pos;
    const struct { uint32_t type, n, at; } items[] = {
        { 0x0000, 1, 0 }, { 0x0001, NSTRINGS, string_ids }, { 0x0002, NTYPES, type_ids },
        { 0x0003, NPROTOS, proto_ids }, { 0x0005, NMETHODS, method_ids }, { 0x0006, 1, class_defs },
        { 0x2001, 2, clinit_at }, { 0x1001, nparams, first_params }, { 0x2002, NSTRINGS, string_at[0] },
        { 0x2000, 1, class_data }, { 0x1000, 1, map } };
    p32(sizeof items / sizeof *items);
    for (size_t i = 0; i < sizeof items / sizeof *items; i++) {
        p16(items[i].type); p16(0); p32(items[i].n); p32(items[i].at);
    }
    uint32_t size = pos;

    /* the tables */
    pos = string_ids;
    for (int i = 0; i < NSTRINGS; i++) p32(string_at[i]);
    for (int i = 0; i < NTYPES; i++) p32(types[i]);
    for (int i = 0; i < NPROTOS; i++) { p32(protos[i].shorty); p32(T_VOID); p32(params[i]); }
    for (int i = 0; i < NMETHODS; i++) { p16(methods[i].type); p16(methods[i].proto); p32(methods[i].name); }
    p32(T_WAKE); p32(ACC_PUBLIC | ACC_FINAL); p32(T_RECEIVER);
    p32(0); p32(NO_INDEX); p32(0); p32(class_data); p32(0);   /* no interfaces, source, annotations, values */

    /* the header; its checksum and signature come last, each over what follows it */
    memcpy(dex, "dex\n035", 8);
    pos = 32;
    p32(size); p32(0x70); p32(0x12345678);
    p32(0); p32(0); p32(map);                                 /* no link section */
    p32(NSTRINGS); p32(string_ids); p32(NTYPES); p32(type_ids); p32(NPROTOS); p32(proto_ids);
    p32(0); p32(0);                                           /* no fields */
    p32(NMETHODS); p32(method_ids); p32(1); p32(class_defs); p32(size - data); p32(data);
    sha1(dex + 32, size - 32, dex + 12);
    set32(8, adler32(dex + 12, size - 12));

    FILE *f = fopen(argv[1], "wb");
    if (!f || fwrite(dex, 1, size, f) != size || fclose(f)) {
        fprintf(stderr, "mkdex: cannot write %s\n", argv[1]);
        return 1;
    }
    return 0;
}
