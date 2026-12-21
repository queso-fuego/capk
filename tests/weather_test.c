/* Host-side test of apps/weather under ASan/UBSan: the JSON reader and the forecast, whole and damaged; and all
 * of main.c, with the network, the place, Android's jobs, the widget and the clock faked.
 *   weather_test DIR SANS BOLD    its screens go to DIR/NAME.png */
#define TEST "weather"
#include "check.h"
#include "../apps/weather/json.h"
#include <time.h>
static time_t clock_s = 1797877980;                 /* 2026-12-21 18:33 UTC */
static time_t fake_time(time_t *t) { if (t) *t = clock_s; return clock_s; }
#define time fake_time
#include "../apps/weather/main.c"
#include "phone.h"
#include <unistd.h>

/* ---- the runtime */
static struct { char url[700]; capk_http_fn *fn; void *user; } asked[64];
static int nasked, granted, place_off, asked_may, locates, home = 0, drawn_again, jobs = -1, job_ends, pins, keyboards;
static capk_location_fn *on_where;
static void (*life)(int);
static void (*job_fn)(capk_app *);
static void (*widget_draw)(capk_app *, capk_canvas *);
static char opened[128];

int capk_http_get(capk_app *a, const char *url, capk_http_fn *fn, void *user)
{
    (void)a;
    if (nasked == 64) return -1;
    snprintf(asked[nasked].url, sizeof asked->url, "%s", url);
    asked[nasked].fn = fn;
    asked[nasked++].user = user;
    return 0;
}
static void answer(int i, int status, const char *body, const char *error)
{
    capk_http_response r = { .url = asked[i].url, .status = status, .error = error, .headers = "", .body = body, .size = strlen(body) };
    asked[i].fn(&fake, asked[i].user, &r);
}
int capk_location_once(capk_app *a, capk_location_fn *fn) { (void)a; if (!granted || place_off) return -1; locates++; on_where = fn; return 0; }
int capk_permission(capk_app *a, const char *name, int ask) { (void)a; (void)name; asked_may += ask && !granted; return granted; }
int capk_job(capk_app *a, int minutes, void (*fn)(capk_app *)) { (void)a; jobs = minutes; job_fn = fn; return 0; }
void capk_job_done(capk_app *a) { (void)a; job_ends++; }
void capk_widget(capk_app *a, void (*d)(capk_app *, capk_canvas *), void (*tap)(capk_app *, int)) { (void)a; (void)tap; widget_draw = d; }
void capk_widget_update(capk_app *a) { (void)a; drawn_again++; }
int capk_widget_count(capk_app *a) { (void)a; return home; }
int capk_widget_pin(capk_app *a) { (void)a; pins++; return 0; }
void capk_toast(capk_app *a, const char *text) { (void)a; (void)text; }
void capk_redraw(capk_app *a) { (void)a; }
void capk_animate(capk_app *a, int on) { (void)a; (void)on; }
void capk_on_lifecycle(void (*fn)(int)) { life = fn; }
int capk_timer_start(capk_timer *t, int ms, capk_call *fn, void *data) { (void)t; (void)ms; (void)fn; (void)data; return 0; }
void capk_timer_stop(capk_timer *t) { (void)t; }
int64_t capk_now_ns(void) { return (int64_t)clock_s * 1000000000; }
int capk_open_url(capk_app *a, const char *url) { (void)a; snprintf(opened, sizeof opened, "%s", url); return 0; }
void AConfiguration_getCountry(AConfiguration *c, char *out) { (void)c; memcpy(out, "GB", 2); }
/* the files */
static struct { char name[16]; size_t n; char d[sizeof last + sizeof mine]; } disk[2];
int capk_save(capk_app *a, const char *name, const void *d, size_t n)
{
    int i = !strcmp(name, "places");
    (void)a;
    snprintf(disk[i].name, sizeof disk->name, "%s", name);
    memcpy(disk[i].d, d, disk[i].n = n);
    return 0;
}
int capk_load_into(capk_app *a, const char *name, void *d, size_t n)
{
    int i = !strcmp(name, "places");
    (void)a;
    if (disk[i].n != n) return 0;
    memcpy(d, disk[i].d, n);
    return 1;
}
/* the text field: only what main.c needs of it */
int capk_edit_input(capk_app *a, capk_edit *e, const AInputEvent *ev) { (void)a; (void)e; (void)ev; return 0; }
void capk_edit_draw(capk_app *a, capk_canvas *c, capk_edit *e, uint32_t ink, uint32_t accent, int cursor)
{
    (void)accent; (void)cursor;
    capk_box b = e->box(a);
    capk_font_text(c, e->font, b.x, b.y, e->px, ink, e->text);
}
void capk_edit_over(capk_app *a, capk_canvas *c, const capk_edit *e, uint32_t accent) { (void)a; (void)c; (void)e; (void)accent; }
void capk_keyboard(capk_app *a, int on, capk_edit *e) { (void)e; keyboards++; a->keyboard_up = on; }

int32_t AInputEvent_getSource(const AInputEvent *e) { (void)e; return AINPUT_SOURCE_TOUCHSCREEN; }
float AMotionEvent_getAxisValue(const AInputEvent *e, int32_t axis, size_t i) { (void)e; (void)axis; (void)i; return 0; }
static int64_t event_ns;
int64_t AMotionEvent_getEventTime(const AInputEvent *e) { (void)e; return event_ns += 50000000; }

static void touch(int x, int y)
{
    AInputEvent e = { (float)x, (float)y, AMOTION_EVENT_ACTION_DOWN, 0 };
    app_input(&fake, &e);
    e.action = AMOTION_EVENT_ACTION_UP;
    app_input(&fake, &e);
}
static int shown(const char *want, int nth, capk_box *b)
{
    const char *label;
    draw();
    for (int i = 0; capk__ui_drawn(i, b, &label); i++) if (!strcmp(label, want) && !nth--) return 1;
    return 0;
}
static int press_nth(const char *want, int nth)
{
    capk_box b;
    if (!shown(want, nth, &b)) return 0;
    touch(b.x + b.w / 2, b.y + b.h / 2);
    return 1;
}
static int press(const char *want) { return press_nth(want, 0); }
static int go_back(void)
{
    AInputEvent e = { 0, 0, AKEY_EVENT_ACTION_UP, AKEYCODE_BACK };
    return app_input(&fake, &e);
}
static void tap_place(int i)
{
    layout L = lay(&fake);
    touch(L.rows.x + 100, L.rows.y + i * row_h(&fake) + row_h(&fake) / 2);
}

/* ---- a week as Open-Meteo tells it */
static const int week[] = { 3, 61, 80, 0, 95, 73, 45, 2 };
static float warm(int h) { return 6 - 4 * cosf((float)(h % 24 - 14) * 0.2618f + 3.1416f) + (float)(h / 24) - 3; }
static char *made(int64_t now, int offset)
{
    static char s[40000];
    int64_t day0 = (now + offset) / 86400 * 86400 - offset;
    size_t k = 0;
#define P(...) k += (size_t)snprintf(s + k, sizeof s - k, __VA_ARGS__)
#define ALL(n, name, ...) P(",\"%s\":[", name); for (int i = 0; i < n; i++) { P("%s", i ? "," : ""); P(__VA_ARGS__); } P("]")
    P("{\"latitude\":51.51147,\"utc_offset_seconds\":%d,\"timezone\":\"Europe/London\",\"elevation\":29.0", offset);
    P(",\"current_units\":{\"time\":\"unixtime\",\"temperature_2m\":\"\302\260C\"},\"current\":{\"time\":%lld,\"temperature_2m\":%.1f,\"relative_humidity_2m\":81,"
      "\"apparent_temperature\":-1.6,\"is_day\":1,\"precipitation\":0.00,\"weather_code\":2,\"wind_speed_10m\":18.4,\"wind_direction_10m\":305}", (long long)(now / 900 * 900), 8.8);
    P(",\"hourly\":{\"x\":0");
    ALL(HOURS, "time", "%lld", (long long)(day0 + i * 3600));
    ALL(HOURS, "temperature_2m", "%.1f", (double)warm(i));
    ALL(HOURS, "precipitation_probability", "%d", week[i / 24] >= 51 ? 40 + i % 12 * 4 : i % 24 > 18 ? i : 2);
    ALL(HOURS, "precipitation", "%.2f", 0.1);
    ALL(HOURS, "weather_code", "%d", week[(i + 4) / 24 % 8]);
    ALL(HOURS, "is_day", "%d", i % 24 > 7 && i % 24 < 17);
    P("},\"daily\":{\"x\":[{\"a\":\"]}\"}]");
    ALL(DAYS, "time", "%lld", (long long)(day0 + i * 86400));
    ALL(DAYS, "weather_code", "%d", week[i]);
    ALL(DAYS, "temperature_2m_max", "%.1f", (double)warm(i * 24 + 14));
    ALL(DAYS, "temperature_2m_min", "%.1f", (double)warm(i * 24 + 2));
    ALL(DAYS, "sunrise", "%lld", (long long)(day0 + i * 86400 + 29040));
    ALL(DAYS, "sunset", "%lld", (long long)(day0 + i * 86400 + 57180));
    ALL(DAYS, "precipitation_probability_max", "%d", week[i] >= 51 ? 85 : i == 3 ? 0 : 20);
    ALL(DAYS, "uv_index_max", "%.2f", 0.8);
    P("}}");
    return s;
}
static const char towns[] = "{\"results\":[{\"id\":1,\"name\":\"London\",\"latitude\":51.50853,\"longitude\":-0.12574,\"country\":\"United Kingdom\",\"admin1\":\"England\"},"
    "{\"id\":2,\"name\":\"London\",\"latitude\":42.98339,\"longitude\":-81.23304,\"country\":\"Canada\",\"admin1\":\"Ontario\"},"
    "{\"id\":3,\"name\":\"nowhere\",\"latitude\":\"x\",\"longitude\":0},"
    "{\"id\":4,\"name\":\"Z\\u00fcrich\",\"latitude\":47.36667,\"longitude\":8.55,\"country\":\"Switzerland\",\"admin1\":\"Z\303\274rich\",\"postcodes\":[\"8000\",\"8001\"]}],"
    "\"generationtime_ms\":0.7}";

/* ---- the tests */
static void test_json(void)
{
    char s[40];
#define OPEN(t) json_open(t, sizeof t - 1)
    json v = OPEN(" { \"a\" : [ 1, -2.5e1 ,true, null,\"x\\\"]\" ] , \"b\":{\"a\":7}, \"\\u00e9\":1, \"c\":\"\\ud83c\\udf27 \\n\\t\\/ \\u00e9\\ud800!\"} ");
    json a = json_first(json_key(v, "a"));
    CHECK(json_num(a) == 1 && json_num(json_next(a)) == -25 && json_num(json_next(json_next(a))) == 1, "numbers");
    a = json_next(json_next(json_next(a)));
    CHECK(isnan(json_num(a)) && a.p, "null");
    a = json_next(a);
    CHECK(json_str(a, s, sizeof s) && !strcmp(s, "x\"]") && !json_next(a).p && isnan(json_num(a)), "a string with a bracket: [%s]", s);
    CHECK(json_num(json_key(json_key(v, "b"), "a")) == 7 && !json_key(v, "d").p && !json_key(json_key(v, "d"), "e").p, "members");
    CHECK(json_str(json_key(v, "c"), s, sizeof s) && !strcmp(s, "\360\237\214\247 \n\t/ \303\251\357\277\275!"), "escapes: [%s]", s);
    CHECK(json_str(json_key(v, "c"), s, 4) && !*s && !json_str(json_key(v, "b"), s, 4), "a character cut in half");
    static const char *const bad[] = { "", " ", "{", "{\"a\"", "{\"a\":", "{\"a\":}", "[", "[1", "[,]", "\"a", "\"\\", "]", "{\"a\" 1}", "[[[[", "{\"a\":[1,2}" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        size_t n = strlen(bad[i]);
        char *d = malloc(n + 1);                    /* its last byte is not to be read */
        d[n] = '1';
        memcpy(d, bad[i], n);
        v = json_open(d, n);
        json_num(json_first(json_key(v, "a")));
        json_num(json_next(json_first(v)));
        CHECK(!json_str(v, s, sizeof s), "[%s] is a string", bad[i]);
        free(d);
    }
}

static void test_forecast(void)
{
    forecast f = { .lat = 51.51, .lon = -0.13, .fetched = 5 };
    char url[640], s[40];
    const char *body = made(clock_s, 3600);
    CHECK(!forecast_read(&f, body, strlen(body)), "a whole forecast is refused");
    CHECK(f.nhours == HOURS && f.ndays == DAYS && f.lat == 51.51 && f.fetched == 5 && f.offset == 3600, "%d hours, %d days", f.nhours, f.ndays);
    CHECK(f.temp == 8.8f && f.feels == -1.6f && f.humid == 81 && f.code == 2 && f.is_day && !strcmp(wind_name(f.from), "NW"), "now");
    CHECK(f.hours[30].code == week[1] && fabsf(f.hours[30].temp - warm(30)) < 0.06f && f.days[4].code == 95 && f.days[1].rise > f.days[1].t, "later");
    int h = forecast_hour(&f, clock_s);
    CHECK(h == 19 && forecast_day(&f, clock_s) == 0 && forecast_day(&f, clock_s + 5 * 3600) == 1, "at 19:33 it is hour %d", h);
    CHECK(forecast_hour(&f, clock_s - 90000) < 0 && forecast_day(&f, clock_s + 9 * 86400) < 0, "it knows more than it was told");
    float t; int code, up;
    CHECK(forecast_at(&f, clock_s, &t, &code, &up) && t == 8.8f && forecast_at(&f, clock_s + 7200, &t, &code, &up) && t == f.hours[21].temp
          && !forecast_at(&f, clock_s + 9 * 86400, &t, &code, &up), "now, and later");
    say_clock(s, sizeof s, &f, clock_s, "%A %H:%M");
    CHECK(!strcmp(s, "Monday 19:33"), "it is [%s] there", s);
    forecast_url(url, sizeof url, 51.50853, -0.12574);
    CHECK(strstr(url, "latitude=51.51&longitude=-0.13&") && strlen(url) < sizeof url - 1, "more is told of the place than about where: %s", url);
    places_url(url, sizeof url, "Z\303\274rich & 1");
    CHECK(strstr(url, "name=Z%C3%BCrich%20%26%201"), "%s", url);
    for (int i = 0; i < 100; i++) CHECK(forecast_words(i)[0], "%d", i);
    CHECK(!strcmp(wind_name(359), "N") && !strcmp(wind_name(NAN), "") && !strcmp(wind_name(90), "E"), "winds");

    place p[4];
    CHECK(places_read(p, 4, towns, sizeof towns - 1) == 3 && !strcmp(p[0].region, "England, United Kingdom") && !strcmp(p[2].name, "Z\303\274rich")
          && !strcmp(p[2].region, "Switzerland"), "towns: [%s] [%s]", p[0].region, p[2].region);
    CHECK(places_read(p, 2, towns, sizeof towns - 1) == 2 && !places_read(p, 4, "{\"x\":1}", 7) && places_read(p, 4, "<html>", 6) == -1, "no towns");

    /* cut off anywhere it is refused, and what was there stays; and with bytes changed nothing worse happens */
    size_t n = strlen(body);
    for (size_t i = 0; i < 6000; i++) {
        size_t k = i < 3000 ? (size_t)rand() % n : n;
        char *d = malloc(k + 1);
        memcpy(d, body, k);
        forecast g = { .fetched = 77 };
        if (i >= 3000) for (int j = rand() % 20; j >= 0; j--) d[(size_t)rand() % k] = "\"\\{}[],:-9e\0x"[rand() % 13];
        int r = forecast_read(&g, d, k);
        if (i < 3000) CHECK(r && g.fetched == 77 && !g.nhours, "cut off at %zu it is taken", k);
        CHECK(g.nhours >= 0 && g.nhours <= HOURS && g.ndays >= 0 && g.ndays <= DAYS, "%d hours", g.nhours);
        free(d);
        if (i < 3000 || i % 60) continue;
        last.f = r ? f : g;                         /* and it can be drawn */
        last.f.lat = last.f.lon = 1;
        last.version = VERSION;
        mine.n = 1;
        mine.p[0] = (place){ .name = "Damaged", .lat = 1, .lon = 1 };
        places = 0;
        draw();
    }
    memset(&mine, 0, sizeof mine);
    memset(&last, 0, sizeof last);
    places = 1;
}

static void test_app(void)
{
    capk_box b;
    life(1);
    CHECK(places && !nasked && !go_back(), "a new user is not asked for a place");
    CHECK(!shown("BACK", 0, &b), "BACK, but to where?");
    shot("first");
    press("SEARCH");
    CHECK(!nasked && said[0], "nothing is searched for");
    strcpy(typed, "London ");
    CHECK(press("SEARCH") && nasked == 1 && strstr(asked[0].url, "name=London") && !strstr(asked[0].url, "%20"), "SEARCH asks [%s]", asked[0].url);
    draw();
    answer(0, 0, "", "no route");
    CHECK(!strcmp(said, "No connection"), "[%s]", said);
    draw();
    press("SEARCH");
    edit.enter(&fake);                                          /* and enter, before the answer */
    answer(1, 200, "{}", NULL);                                 /* the one before: too late */
    CHECK(nfound < 0, "an old answer is taken");
    answer(2, 200, towns, NULL);
    CHECK(nfound == 3, "%d found", nfound);
    shot("found");
    tap_place(1);
    CHECK(!places && mine.n == 1 && nasked == 4 && strstr(asked[3].url, "latitude=42.98&longitude=-81.23&"), "a tap picks [%s]", asked[3].url);
    draw();
    answer(3, 500, "", NULL);
    CHECK(!known() && trouble[0], "a failure is no trouble");
    shot("trouble");
    press("PLACES");
    CHECK(places && go_back() && !places, "BACK does not lead back");
    press("PLACES");
    strcpy(typed, "Lon");
    press("SEARCH");
    answer(nasked - 1, 200, towns, NULL);
    tap_place(0);
    int first = nasked - 1;
    press("REFRESH");
    CHECK(nasked == first + 1, "it is fetched twice at once");
    answer(first, 200, made(clock_s, 0), NULL);
    CHECK(known() && !trouble[0] && disk[0].n && mine.n == 2, "the forecast does not come");
    shot("now");
    now_y = 1e6f;
    shot("now-end");
    now_y = 0;
    fake.dark = 1;
    shot("now-dark");
    fake.dark = 0;
    press("C, KM/H");
    CHECK(mine.fahrenheit && degrees(-40) == -40 && degrees(100) == 212, "Fahrenheit");
    shot("now-f");
    press("F, MPH");

    /* its age */
    life(0);
    clock_s += 600;
    life(1);
    CHECK(nasked == first + 1, "after ten minutes it is fetched again");
    clock_s += 600;
    on_tick(NULL);
    CHECK(nasked == first + 2, "after twenty it is not");
    answer(nasked - 1, 0, "", "down");
    CHECK(known() && trouble[0], "without a connection the old one is lost");
    shot("older");
    clock_s += 6 * 3600;
    draw();                                                     /* the hours that were foreseen */
    clock_s += 20 * 86400;
    shot("ancient");
    clock_s -= 20 * 86400 + 6 * 3600 + 1200;
    /* a clock that was put back */
    trouble[0] = 0;
    clock_s -= 7200;
    on_tick(NULL);
    CHECK(asking, "a forecast from the future is new for ever");
    answer(nasked - 1, 200, made(clock_s, 0), NULL);
    clock_s += 7200;
    press("REFRESH");
    answer(nasked - 1, 200, made(clock_s, 0), NULL);

    /* the one who made it is named, and a tap leads there */
    now_y = 1e6f;
    draw();
    parts q = parts_of(&fake, &(layout){ .view = lay(&fake).view });
    touch(300, lay(&fake).view.y + q.by.y - (int)now_y + 40);
    CHECK(strstr(opened, "open-meteo.com"), "the tap on Open-Meteo opens [%s]", opened);
    now_y = 0;

    /* HERE: not allowed, off, and then a place */
    press("PLACES");
    shot("places");
    press("HERE");
    life(0); life(1);
    CHECK(asked_may == 1 && said[0] && !locating, "without the permission: [%s]", said);
    press("HERE");
    granted = place_off = 1;
    life(0); life(1);
    CHECK(strstr(said, "off") && !locating, "with the location off: [%s]", said);
    place_off = 0;
    press("HERE");
    CHECK(locates == 1 && locating == 2, "HERE does not look");
    draw();
    on_where(&fake, NULL);
    CHECK(said[0] && !locating, "found nowhere, it says nothing");
    press("HERE");
    on_where(&fake, &(capk_place){ .lat = 48.858222, .lon = 2.2945 });
    CHECK(!places && here()->here && mine.p[mine.at].lat == 48.86 && mine.p[mine.at].lon == 2.29 && strstr(asked[nasked - 1].url, "latitude=48.86&longitude=2.29&"), "HERE is %.6f", here()->lat);
    CHECK(!known(), "another place's forecast is shown");
    draw();
    answer(nasked - 1, 200, made(clock_s, 3600), NULL);
    draw();
    press("PLACES");
    tap_place(2);
    CHECK(locates == 3 && locating == 2, "a tap on HERE's row does not look again");
    on_where(&fake, &(capk_place){ .lat = 40.7, .lon = -74 });
    CHECK(mine.n == 3 && here()->lat == 40.7, "HERE is there twice: %d", mine.n);
    answer(nasked - 1, 200, made(clock_s, -18000), NULL);
    press("PLACES");
    shot("places-3");
    CHECK(press_nth("X", 2) && mine.n == 2 && mine.at == 1 && asking, "X on the one that is shown");
    CHECK(press_nth("X", 0) && mine.n == 1 && mine.at == 0 && !strcmp(here()->name, "London") && here()->lon > -1, "X on another: %s", here()->name);
    answer(nasked - 1, 200, made(clock_s, 0), NULL);
    CHECK(known() != NULL, "after X the forecast is another's");
    CHECK(press("X") && !mine.n && !here() && !go_back(), "the last one stays");
    draw();
    for (int i = 0; i < MOST + 3; i++) {
        place p = { .name = "Town", .lat = i, .lon = i };
        pick(&fake, &p);
    }
    CHECK(mine.n == MOST && mine.at == MOST - 1 && here()->lat == MOST + 2, "%d places", mine.n);
    CHECK(shown("ADD WIDGET", 0, &b) && press("ADD WIDGET") && pins == 1, "no widget is offered");
    home = 1;
    life(0); life(1);
    CHECK(!shown("ADD WIDGET", 0, &b), "one is, though there is one");
}

static void widget_shot(int w, int h, int is_dark, const char *name)
{
    static uint32_t px[1400 * 800];
    capk_canvas c = { px, w, h, w };
    int was = fake.dark;
    fake.dark = is_dark;
    memset(px, 0, sizeof px);
    capk__ui_frame();
    widget_draw(&fake, &c);
    fake.dark = was;
    char path[64];
    snprintf(path, sizeof path, "%s.png", name);
    if (*name && png_write(path, px, w, h, w, 0)) perror(path);
    CHECK(px[0] && px[w * h - 1] && !px[w * h], "the widget's edges at %dx%d", w, h);
}

static void test_widget(void)
{
    place london = { .name = "London", .region = "England", .lat = 51.50853, .lon = -0.12574 };
    memset(&mine, 0, sizeof mine);
    widget_shot(720, 420, 0, "widget-none");
    pick(&fake, &london);
    widget_shot(720, 420, 0, "");
    answer(nasked - 1, 200, made(clock_s, 0), NULL);
    CHECK(drawn_again > 1, "the widget is not drawn again");
    jobs = -1;
    widget_shot(720, 420, 0, "widget");
    CHECK(jobs == EVERY, "the widget has no news");
    widget_shot(1040, 440, 1, "widget-dark");
    widget_shot(726, 552, 1, "widget-tall");
    widget_shot(420, 420, 0, "widget-small");
    widget_shot(720, 190, 0, "widget-flat");
    for (int w = 290; w < 1300; w += 83) for (int h = 105; h < 780; h += 61) widget_shot(w, h, w & 1, "");

    /* the job, with the app closed */
    ANativeActivity *was = fake.activity;
    fake.activity = NULL;
    app_init(&fake);
    int n = nasked, ends = job_ends, again = drawn_again;
    clock_s += 3600;
    job_fn(&fake);
    CHECK(nasked == n + 1 && job_ends == ends, "the job asks for nothing");
    answer(n, 200, made(clock_s, 0), NULL);
    CHECK(job_ends == ends + 1 && drawn_again == again + 1 && known()->fetched == clock_s, "the job does not end");
    job_fn(&fake);
    answer(n + 1, 0, "", "down");
    CHECK(job_ends == ends + 2, "a failed one does not end");
    /* another place is picked while one runs, and its forecast is there: the job ends all the same */
    job_fn(&fake);
    pick(&fake, &london);
    asking = 0;
    answer(n + 2, 200, made(clock_s, 0), NULL);
    CHECK(job_ends == ends + 3, "a job whose place is gone does not end");
    home = 0;
    job_fn(&fake);
    CHECK(job_ends == ends + 4 && jobs == 0 && nasked == n + 3, "without a widget it goes on");
    fake.activity = was;
}

static void test_sizes(void)
{
    static const int sizes[][6] = { { 1080, 2400, 120, 60, 0, 0 }, { 2400, 1080, 60, 60, 120, 0 }, { 1080, 1200, 0, 0, 0, 0 },
                                    { 840, 1000, 0, 60, 0, 0 }, { 1600, 2560, 80, 60, 0, 0 }, { 2560, 1600, 80, 60, 0, 0 } };
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        const int *z = sizes[i];
        size(z[0], z[1], z[2], z[3], z[4], z[5]);
        for (int y = 0; y < 2400; y += 170) { now_y = (float)y; draw(); }
        now_y = 0;
        if (i == 1) shot("now-wide");
        show(&fake, 1);
        draw();
        fake.keyboard_up = 1;
        draw();
        fake.keyboard_up = 0;
        show(&fake, 0);
    }
    upright();
}

int main(int argc, char **argv)
{
    if (argc < 4 || chdir(argv[1])) { fprintf(stderr, "usage: weather_test DIR SANS BOLD\n"); return 2; }
    font_path[0] = argv[2];
    font_path[1] = argv[3];
    fake.resumed = 1;
    upright();
    app_init(&fake);
    test_json();
    test_forecast();
    test_app();
    test_widget();
    test_sizes();
    /* every picture there is, by day and by night */
    static const int codes[] = { 0, 1, 2, 3, 45, 51, 55, 56, 61, 63, 65, 66, 71, 73, 75, 80, 82, 85, 95, 99 };
    size(1500, 640, 0, 0, 0, 0);
    for (int k = 0; k < 80; k++) {
        capk_box b = { k % 20 * 75, k / 20 * 160, 75, 160 };
        uint32_t back = k < 40 ? light.face : dark.face;
        capk_rect(&screen, b.x, b.y, b.w, b.h, back);
        sky_draw(&screen, b, codes[k % 20], !(k / 20 % 2), back, k >= 40);
    }
    if (png_write("skies.png", screen.px, screen.w, screen.h, screen.stride, 0)) perror("skies.png");
    free(screen.px);
    capk_font_free(sans);
    if (bold != sans) capk_font_free(bold);
    if (fails) { printf("weather: %d of %d checks failed\n", fails, checks); return 1; }
    printf("weather: all %d checks passed\n", checks);
    return 0;
}
