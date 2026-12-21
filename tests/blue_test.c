/* Host-side test of apps/blue under ASan/UBSan: what ble.c makes of advertisements and values, whole and
 * damaged; and all of main.c, with Bluetooth, the touches and the clock faked.
 *   blue_test DIR SANS BOLD       its screens go to DIR/NAME.png */
#define TEST "blue"
#include "check.h"
#include "../apps/blue/main.c"
#include "phone.h"
#include <unistd.h>

static int64_t clock_ns = 5000000000000;

/* ---- the runtime */
static capk_ble_scan_fn *near;
static capk_ble_fn *on_event;
static capk_call *ticker;
static void (*life)(int);
static int no_radio, granted, radio_on, android_fails, linked, asked_on, refused, deaf;
static char linked_to[18];
static int queue[600], nqueue;                      /* what is to be read or listened to: number * 4 + 0, 1 or 2 */
static const capk_ble_value *have;
static int nhave;

int capk_ble_scan(capk_app *a, capk_ble_scan_fn *fn) { (void)a; near = fn; return no_radio ? -1 : 0; }
void capk_ble_scan_stop(capk_app *a) { (void)a; near = NULL; }
int capk_ble_status(void) { return !near || linked || !granted || no_radio ? -1 : !radio_on ? 0 : android_fails ? -2 : 1; }
int capk_ble_turn_on(capk_app *a) { (void)a; asked_on++; radio_on = 1; return 0; }
int capk_ble_connect(capk_app *a, const char *address, capk_ble_fn *fn)
{
    (void)a;
    if (refused) return -1;
    linked = 1; nqueue = nhave = 0;
    on_event = fn;
    strcpy(linked_to, address);
    return 0;
}
void capk_ble_disconnect(capk_app *a) { (void)a; linked = nqueue = nhave = 0; }
const capk_ble_value *capk_ble_value_at(int i) { return linked && i >= 0 && i < nhave ? &have[i] : NULL; }
int capk_ble_read(capk_app *a, int i) { (void)a; if (i >= nhave || deaf) return -1; queue[nqueue++] = i * 4; return 0; }
int capk_ble_listen(capk_app *a, int i, int on) { (void)a; if (i >= nhave || deaf) return -1; queue[nqueue++] = i * 4 + (on ? 1 : 2); return 0; }
int capk_permission(capk_app *a, const char *name, int ask) { (void)a; if (ask && !strcmp(name, MAY)) granted = 1; return granted; }
void capk_toast(capk_app *a, const char *text) { (void)a; (void)text; }
void capk_redraw(capk_app *a) { (void)a; }
void capk_animate(capk_app *a, int on) { (void)a; (void)on; }
void capk_on_lifecycle(void (*fn)(int)) { life = fn; }
int capk_timer_start(capk_timer *t, int ms, capk_call *fn, void *data) { (void)t; (void)ms; (void)data; ticker = fn; return 0; }
void capk_timer_stop(capk_timer *t) { (void)t; ticker = NULL; }
int64_t capk_now_ns(void) { return clock_ns; }
int32_t AInputEvent_getSource(const AInputEvent *e) { (void)e; return AINPUT_SOURCE_TOUCHSCREEN; }
float AMotionEvent_getAxisValue(const AInputEvent *e, int32_t axis, size_t i) { (void)e; (void)axis; (void)i; return 0; }
int64_t AMotionEvent_getEventTime(const AInputEvent *e) { (void)e; return clock_ns; }

static void motion(int action, int x, int y)
{
    AInputEvent e = { (float)x, (float)y, action, 0 };
    app_input(&fake, &e);
    clock_ns += 50000000;
}
static void touch(int x, int y) { motion(AMOTION_EVENT_ACTION_DOWN, x, y); motion(AMOTION_EVENT_ACTION_UP, x, y); }
static int press(const char *want)
{
    capk_box b;
    const char *label;
    draw();
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) if (!strcmp(label, want)) { touch(b.x + b.w / 2, b.y + b.h / 2); return 1; }
    return 0;
}
static int is_shown(const char *want)
{
    capk_box b;
    const char *label;
    draw();
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) if (!strcmp(label, want)) return 1;
    return 0;
}
static int go_back(void)
{
    AInputEvent e = { 0, 0, AKEY_EVENT_ACTION_UP, AKEYCODE_BACK };
    return app_input(&fake, &e);
}

/* ---- devices that are not there. Their addresses are made up */
typedef struct { const char *address, *name; int rssi, connectable; const char *data; int size; } thing;
#define D(s) s, sizeof s - 1
static const thing things[] = {
    { "C4:11:0A:52:7E:01", "Heart strap", -52, 1, D("\2\1\6\3\3\x0d\x18\x0c\x09Heart strap\3\x19\x41\3\2\x0a\xf4") },
    { "D0:2F:33:81:19:02", "Desk keyboard", -46, 1, D("\2\1\6\3\3\x12\x18\x0e\x09" "Desk keyboard\3\x19\xc1\3") },
    { "7A:90:13:C5:44:03", "", -67, 1, D("\2\1\x1a\7\xff\x4c\0\x10\2\x0b\0") },
    { "5E:07:B1:6C:D2:04", "", -81, 0, D("\6\xff\x4c\0\x12\2\0") },
    { "E1:52:7F:0C:98:05", "Kitchen", -73, 1, D("\2\1\6\x08\x09Kitchen\3\3\x1a\x18\7\x16\x6e\x2a\x52\x08\0\0") },
    { "48:3C:91:EE:05:06", "", -93, 0, D("\3\3\x9f\xfe\7\x16\x9f\xfe\1\2\3\4") },
    { "F3:66:20:4A:BB:07", "Buds", -58, 1, D("\3\3\x2c\xfe\5\x09" "Buds\3\x19\x41\x09\5\xff\x75\0\1\2") },
};
enum { THINGS = sizeof things / sizeof *things };

static void hear(const thing *t, int off)
{
    capk_ble_device d = { .rssi = t->rssi + off, .connectable = t->connectable, .data = (const uint8_t *)t->data, .size = t->size };
    strcpy(d.address, t->address);
    if (near && capk_ble_status() == 1) near(&fake, &d);
}
static void pass(double seconds, int hearing)
{
    for (int i = 0; i < seconds * 2; i++) {
        clock_ns += 500000000;
        for (int k = 0; k < hearing; k++) hear(&things[k], rand() % 7 - 3);
        if (ticker) ticker(NULL);
    }
}
static device *of(int i)
{
    for (int k = 0; k < nseen; k++) if (!strcmp(seen[k]->address, things[i].address)) return seen[k];
    return NULL;
}
static void touch_row(int i)
{
    layout L = lay(&fake);
    touch(L.rows.x + L.rows.w / 2, L.rows.y + i * row_h(&fake) - (int)list_y + row_h(&fake) / 2);
}

/* ---- the tests */
#define LONG(id) "0000" id "-0000-1000-8000-00805f9b34fb"

static void says(const char *id, const char *bytes, int n, const char *want)
{
    char s[SAID];
    ble_say(s, sizeof s, id, (const uint8_t *)bytes, n);
    CHECK(!strcmp(s, want), "%.8s says [%s], not [%s]", id, s, want);
}
#define SAYS(id, bytes, want) says(LONG(id), bytes, sizeof bytes - 1, want)

static void test_values(void)
{
    SAYS("2a19", "\x57", "87%");
    SAYS("2a00", "Desk keyboard", "Desk keyboard");
    SAYS("2a29", "Acme\0\0", "Acme");
    SAYS("2a01", "\xc1\3", "Keyboard");
    SAYS("2a01", "\x7f\3", "Heart Rate Sensor");                  /* a kind that is not known, of a category that is */
    SAYS("2a37", "\0\x48", "72 bpm");
    SAYS("2a37", "\1\x2c\1", "300 bpm");
    SAYS("2a37", "\4\x48", "72 bpm, no contact with the skin");
    SAYS("2a37", "\x16\x48\0\4\0\2", "72 bpm, beats of 1000 500 ms");
    SAYS("2a37", "\x1e\x48\x0a\0\0\4", "72 bpm, 10 kJ, beats of 1000 ms");
    SAYS("2a38", "\1", "Chest");
    SAYS("2a6e", "\x52\x08", "21.30 \302\260C");
    SAYS("2a6e", "\x0c\xfe", "-5.00 \302\260C");
    SAYS("2a6c", "\x9c\xff\xff", "-1.00 m");
    SAYS("2a6d", "\xcd\x75\x0f\0", "1013.2 hPa");
    SAYS("2a07", "\xf4", "-12 dBm");
    SAYS("2a1c", "\0\x6e\1\0\xff", "36.6 \302\260C");
    SAYS("2a1c", "\1\xda\3\0\xff", "98.6 \302\260F");
    SAYS("2a1c", "\0\xff\xff\x7f\0", "nan \302\260C");
    SAYS("2a35", "\4\x78\0\x50\0\x5d\0\x40\0", "120/80 mmHg, pulse 64");
    SAYS("2a35", "\2\x78\0\x50\0\x5d\0\xea\7\x0c\x15\x0e\5\7", "120/80 mmHg, 2026-12-21 14:05:07");
    SAYS("2a9d", "\0\x60\x3b", "76.00 kg");
    SAYS("2a2b", "\xea\7\x0c\x15\x0e\5\7\1\0\0", "2026-12-21 14:05:07");
    SAYS("2a50", "\1\xda\1\x42\xb3\x12\3", "Logitech, product b342, version 3.1.2");
    SAYS("2a50", "\2\x6d\4\x42\xb3\x12\3", "USB maker 046d, product b342, version 3.1.2");
    SAYS("2a5b", "\3\x10\0\0\0\0\0\x20\0\0\0", "16 turns of the wheel, 32 of the pedals");
    SAYS("2a5b", "\2\x20\0\0\0", "32 of the pedals");
    SAYS("2a53", "\0\0\3\xaa", "10.8 km/h, 170 steps/min");
    SAYS("2a63", "\0\0\xfa\0", "250 W");
    SAYS("2a04", "\6\0\x0c\0\0\0\x2c\1", "every 7.5 to 15 ms, may skip 0, gives up after 3000 ms");
    SAYS("2a37", "\1\x2c", "01 2c");                          /* cut short: just the bytes */
    SAYS("2a6d", "\1\2", "01 02");
    SAYS("ffff", "\1", "1");
    SAYS("ffff", "\x80\0\1", "80 00 01");
    says(LONG("2a19"), "", 0, "empty");
    says("6e400003-b5a3-f393-e0a9-e50e24dcca9e", "caf\303\251", 5, "caf\303\251");
    says("6e400003-b5a3-f393-e0a9-e50e24dcca9e", "caf\303", 4, "63 61 66 c3");

    CHECK(ble_short(LONG("180f")) == 0x180f, "a short UUID is not seen");
    CHECK(ble_short("6e400003-b5a3-f393-e0a9-e50e24dcca9e") == -1 && ble_short("") == -1 && ble_short("0001180f" "-0000-1000-8000-00805f9b34fb") == -1, "a long UUID passes for a short one");
    CHECK(!strcmp(ble_service(LONG("180f")), "Battery") && !strcmp(ble_value(LONG("2a19")), "Battery Level"), "the battery has no name");
    /* the tables are searched by halves: their first and last are found, and what is between them is not */
    CHECK(ble_service_name(0x1800) && ble_service_name(0xfff6) && !ble_service_name(0x17ff) && !ble_service_name(-1), "services");
    CHECK(ble_value_name(0x2a00) && !ble_value_name(0x29ff) && !ble_value_name(0xffff), "values");
    CHECK(!strcmp(ble_maker_name(0x4c), "Apple") && !strcmp(ble_maker_name(1), "Nokia") && !ble_maker_name(0xfffe), "makers");
}

static void test_adverts(void)
{
    advert a;
#define PARSE(s) ble_parse(&a, (const uint8_t *)s, sizeof s - 1)
    PARSE("\2\1\6\3\3\x0d\x18\x0c\x09Heart strap\3\x19\x41\3\2\x0a\xf4\0\0\0\0");
    CHECK(!strcmp(a.name, "Heart strap") && a.flags == 6 && a.power == -12 && a.look == 0x341 && a.nservices == 1 && a.maker == -1, "a heart strap");
    CHECK(ble_guess(&a) && !strcmp(ble_guess(&a), "Heart Rate Sensor"), "it is a [%s]", ble_guess(&a));
    PARSE("\5\x09Long\3\x08Sh");
    CHECK(!strcmp(a.name, "Long"), "the short name [%s] wins", a.name);
    PARSE("\3\x08Sh\5\x09Long");
    CHECK(!strcmp(a.name, "Long"), "the short name [%s] wins", a.name);
    PARSE("\x11\x07\x9e\xca\xdc\x24\x0e\xe5\xa9\xe0\x93\xf3\xa3\xb5\1\0\x40\x6e");
    CHECK(a.nservices == 1 && !strcmp(a.service[0], "6e400001-b5a3-f393-e0a9-e50e24dcca9e"), "a long service [%s]", a.service[0]);
    PARSE("\3\3\x0f\x18\4\x16\x0f\x18\x57\5\5\x0d\x18\0\0");
    CHECK(a.nservices == 2 && ble_short(a.service[1]) == 0x180d, "%d services", a.nservices);
    PARSE("\x1e\xff\6\0\1\x09\x20");                          /* longer than what there is */
    CHECK(a.maker == -1, "a damaged part is taken");
    PARSE("\6\xff\x4c\0\x12\2\0");
    CHECK(a.maker == 0x4c && a.nsaid == 3 && !strcmp(ble_guess(&a), "Find My tag or device"), "Apple's");
    PARSE("\6\xff\6\0\3\0\x80\3\3\x72\xfd");
    CHECK(ble_made_by(&a) && !strcmp(ble_made_by(&a), "Logitech"), "a Logitech mouse for Windows is by [%s]", ble_made_by(&a));
    CHECK(!strcmp(ble_service(LONG("fd01")), "Service fd01") && !strcmp(ble_value(LONG("2fff")), "Value 2fff"), "a number without a name");
    PARSE("\6\x09" "a\nb\x1b" "c");                           /* no control characters */
    CHECK(!strcmp(a.name, "abc"), "[%s]", a.name);

    /* noise, and real ones with bytes changed; each in a block of its own size, for ASan */
    for (int i = 0; i < 200000; i++) {
        const thing *t = &things[rand() % THINGS];
        int n = i % 2 ? t->size : rand() % 80;
        uint8_t *d = malloc((size_t)n + 1);
        for (int k = 0; k < n; k++) d[k] = i % 2 ? (uint8_t)t->data[k] : (uint8_t)rand();
        if (i % 2) for (int k = 0; k < 3; k++) d[rand() % n] = (uint8_t)rand();
        n -= i % 2 ? rand() % 4 : 0;
        uint8_t *e = malloc((size_t)n + !n);
        memcpy(e, d, (size_t)n);
        ble_parse(&a, e, n);
        ble_guess(&a);
        char id[UUID_TEXT], s[64 + 1];
        snprintf(id, sizeof id, LONG("%04x"), 0x2a00 + rand() % 0x1a0);
        size_t room = 1 + (size_t)rand() % 64;
        s[room] = 'x';
        ble_say(s, room, id, e, n);
        CHECK(memchr(s, 0, room) && s[room] == 'x', "a value runs over");
        free(d);
        free(e);
    }
}

static void test_list(void)
{
    app_init(&fake);
    life(1);
    draw();
    CHECK(is_shown("ALLOW") && !press("PAUSE"), "it does not ask to be allowed");
    shot("ask");
    press("ALLOW");
    life(0); life(1);
    CHECK(is_shown("TURN ON"), "it does not say that Bluetooth is off");
    press("TURN ON");
    CHECK(asked_on == 1 && is_shown("PAUSE"), "TURN ON does not");
    draw();                                                 /* nothing yet */
    capk_ble_device mine = { .paired = 1, .connectable = 1, .address = "D0:2F:33:81:19:02", .name = "My keyboard" };
    capk_ble_device quiet = { .paired = 1, .connectable = 1, .address = "AA:BB:CC:00:11:22", .name = "Watch" };
    near(&fake, &mine);
    near(&fake, &quiet);
    pass(70, THINGS);
    CHECK(nseen == THINGS + 1 && near_by == THINGS, "%d devices, %d near", nseen, near_by);
    CHECK(!strcmp(seen[0]->address, things[1].address) && !strcmp(seen[0]->name, "My keyboard"), "%s is the first", seen[0]->name);
    CHECK(!strcmp(seen[nseen - 1]->name, "Watch"), "a silent one is not the last");
    for (int i = 0; i < nseen; i++) CHECK(!i || seen[i]->rank <= seen[i - 1]->rank || !seen[i]->heard, "not in order");
    for (int i = 0; i < THINGS; i++) CHECK(of(i) && fabsf(of(i)->rssi - (float)things[i].rssi) < 3, "%d: %.1f dBm", i, (double)of(i)->rssi);
    shot("list");
    fake.dark = 1;
    shot("list-dark");
    fake.dark = 0;
    press("ALL");
    CHECK(rows() == 5, "%d have a name", rows());
    draw();
    press("NAMED");

    press("PAUSE");
    pass(200, THINGS);
    CHECK(nseen == THINGS + 1 && is_shown("SCAN"), "a pause forgets the devices");
    press("SCAN");
    life(0);
    clock_ns += 3600000000000;                              /* an hour away */
    life(1);
    pass(2, 0);
    CHECK(near_by == THINGS, "after an hour away only %d are near", near_by);
    pass(20, 3);
    draw();
    CHECK(near_by == 3, "%d are near, not 3", near_by);
    pass(60, 3);
    CHECK(nseen == 4, "%d are left, not 4", nseen);          /* and the paired one */

    /* more than it takes */
    for (int i = 0; i < 2 * MOST; i++) {
        thing t = things[i % THINGS];
        char address[18];
        snprintf(address, sizeof address, "00:00:00:00:%02X:%02X", i >> 8, i & 255);
        t.address = address;
        hear(&t, 0);
        if (i % 50 == 0) pass(1, 0);
    }
    CHECK(nseen == MOST, "%d devices", nseen);
    draw();
    /* and scrolled */
    layout L = lay(&fake);
    motion(AMOTION_EVENT_ACTION_DOWN, 500, L.rows.y + 1200);
    for (int i = 0; i < 10; i++) { motion(AMOTION_EVENT_ACTION_MOVE, 500, L.rows.y + 1200 - i * 100); draw(); }
    motion(AMOTION_EVENT_ACTION_UP, 500, L.rows.y + 300);
    CHECK(list_y > 500 && !one, "the list does not scroll: %.0f", (double)list_y);
    clock_ns += 5000000000;
    draw();
    list_y = 0;
    scroll = (capk_scroll){ 0 };
    pass(120, THINGS);
    CHECK(nseen == THINGS + 1, "%d devices", nseen);
}

static const capk_ble_value strap[] = {
    { LONG("1800"), LONG("2a00"), 2 }, { LONG("1800"), LONG("2a01"), 2 }, { LONG("1801"), LONG("2a05"), 32 },
    { LONG("180d"), LONG("2a37"), 16 }, { LONG("180d"), LONG("2a38"), 2 }, { LONG("180f"), LONG("2a19"), 2 | 16 },
    { LONG("180a"), LONG("2a29"), 2 }, { LONG("180a"), LONG("2a24"), 2 },
    { "6e400001-b5a3-f393-e0a9-e50e24dcca9e", "6e400002-b5a3-f393-e0a9-e50e24dcca9e", 8 | 4 },
    { "6e400001-b5a3-f393-e0a9-e50e24dcca9e", "6e400003-b5a3-f393-e0a9-e50e24dcca9e", 2 | 32 } };

static void tell(int what, int value, int status, const char *d, int n)
{
    capk_ble_event e = { .what = what, .value = value, .status = status, .data = (const uint8_t *)d, .size = n };
    on_event(&fake, &e);
}

/* the i-th button of that name that is in sight */
static int press_nth(const char *want, int nth)
{
    capk_box b;
    const char *label;
    draw();
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) if (!strcmp(label, want) && !nth--) { touch(b.x + b.w / 2, b.y + b.h / 2); return 1; }
    return 0;
}

static void test_one(void)
{
    int i = 0;
    pass(70, THINGS);
    while (i < nseen && seen[i] != of(0)) i++;
    touch_row(i);
    CHECK(one == of(0), "a tap does not open the row");
    shot("told");
    press("CONNECT");
    CHECK(linked && !strcmp(linked_to, things[0].address) && is_shown("CONNECTING..."), "CONNECT does not");
    press("CONNECTING...");
    CHECK(!linked && is_shown("CONNECT"), "it cannot be given up");
    press("CONNECT");
    linked = 0;
    tell(CAPK_BLE_CLOSED, 0, 133, NULL, 0);
    CHECK(is_shown("CONNECT") && !strcmp(conn.why, "It does not answer"), "why: [%s]", conn.why);
    shot("no-answer");
    refused = 1;
    press("CONNECT");
    CHECK(is_shown("CONNECT"), "it waits for what was refused");
    refused = 0;
    press("CONNECT");
    have = strap;
    nhave = sizeof strap / sizeof *strap;
    tell(CAPK_BLE_OPEN, 0, 0, NULL, 0);
    CHECK(nqueue == 4 && queue[0] == 0 && queue[1] == 4 && queue[2] == 24 && queue[3] == 28, "%d are read by themselves", nqueue);
    tell(CAPK_BLE_DATA, 0, 0, D("Heart strap"));
    tell(CAPK_BLE_DATA, 1, 0, D("\x41\3"));
    tell(CAPK_BLE_DATA, 6, 0, D("Acme"));
    tell(CAPK_BLE_DATA, 7, 0, D("HR-2"));
    nqueue = 0;
    CHECK(press_nth("LISTEN", 1) && nqueue == 1 && queue[0] == 3 * 4 + 1 && conn.value[3].listening, "LISTEN asks %d, %d", nqueue, queue[0]);
    tell(CAPK_BLE_DATA, 3, 0, D("\x10\x48\x40\3"));
    CHECK(!strcmp(conn.value[3].text, "72 bpm, beats of 812 ms"), "[%s]", conn.value[3].text);
    shot("values");
    fake.dark = 1;
    shot("values-dark");
    fake.dark = 0;
    CHECK(press("STOP") && queue[1] == 3 * 4 + 2 && !conn.value[3].listening, "STOP does not");
    nqueue = 0;
    press("READ ALL");
    CHECK(nqueue == 7, "READ ALL reads %d", nqueue);
    press("READ ALL");
    CHECK(nqueue == 7, "and again, though they were not there yet: %d", nqueue);
    pass(4, 0);
    shot("waiting");
    for (int k = 0; k < nhave; k++) tell(CAPK_BLE_FAILED, k, 5, NULL, 0);
    CHECK(!strcmp(conn.value[9].text, "Only for a paired phone") && conn.value[9].failed, "[%s]", conn.value[9].text);
    /* a long value, and down to it */
    char big[512];
    for (int k = 0; k < 512; k++) big[k] = (char)rand();
    tell(CAPK_BLE_DATA, 9, 0, big, 512);
    one_y = 1e6f;
    shot("values-end");
    CHECK(one_y < 1e5f && press_nth("READ", 0), "the end cannot be scrolled to");
    deaf = 1;
    press_nth("LISTEN", 0);
    CHECK(!conn.value[9].listening && !conn.value[5].listening, "it listens to what was refused");
    deaf = 0;

    int64_t before = listened;
    pass(100, THINGS);                                      /* no scan meanwhile: they are not lost */
    CHECK(listened - before < 1000000000 && nseen == THINGS + 1, "connected, it forgets the others: %d", nseen);
    CHECK(go_back() && !one && !linked, "BACK does not disconnect");
    CHECK(!go_back(), "BACK on the list is not Android's");
    pass(2, THINGS);

    /* one that cannot be connected to */
    for (i = 0; i < nseen && seen[i] != of(3); i++) {}
    touch_row(i);
    CHECK(one == of(3) && !is_shown("CONNECT"), "it offers to connect");
    pass(100, 3);
    CHECK(one && one == of(3), "the one that is shown is forgotten");
    draw();
    press("BACK");
    pass(3, 3);
    CHECK(!of(3), "and is not forgotten after that");
}

static void test_sizes(void)
{
    static const int sizes[][6] = { { 1080, 2400, 120, 60, 0, 0 }, { 2400, 1080, 60, 60, 120, 0 }, { 1080, 1200, 0, 0, 0, 0 },
                                    { 840, 1000, 0, 60, 0, 0 }, { 1600, 2560, 80, 60, 0, 0 }, { 2560, 1600, 80, 60, 0, 0 } };
    pass(70, THINGS);
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        const int *z = sizes[i];
        size(z[0], z[1], z[2], z[3], z[4], z[5]);
        list_y = 0;
        draw();
        if (i == 1) shot("list-wide");
        one = of(0);
        one_y = 0;
        draw();
        if (i == 1) shot("told-wide");
        press("CONNECT");
        have = strap;
        nhave = sizeof strap / sizeof *strap;
        tell(CAPK_BLE_OPEN, 0, 0, NULL, 0);
        for (int down = 0; down < 2000; down += 90) { one_y = (float)down; draw(); }
        one_y = 0;
        if (i == 1) shot("values-wide");
        go_back();
        granted = 0;
        life(0); life(1);
        draw();
        granted = 1;
        life(0); life(1);
    }
    upright();
    android_fails = 1;
    draw();
    android_fails = 0;
    near = NULL;
    no_radio = 1;
    app_init(&fake);
    CHECK(!is_shown("PAUSE") && !is_shown("ALLOW") && !is_shown("TURN ON"), "a button without Bluetooth");
}

int main(int argc, char **argv)
{
    if (argc < 4 || chdir(argv[1])) { fprintf(stderr, "usage: blue_test DIR SANS BOLD\n"); return 2; }
    font_path[0] = argv[2];
    font_path[1] = argv[3];
    fake.resumed = 1;
    upright();
    test_values();
    test_adverts();
    test_list();
    test_one();
    test_sizes();
    while (nseen) remove_at(0);
    free(screen.px);
    capk_font_free(sans);
    if (bold != sans) capk_font_free(bold);
    if (fails) { printf("blue: %d of %d checks failed\n", fails, checks); return 1; }
    printf("blue: all %d checks passed\n", checks);
    return 0;
}
