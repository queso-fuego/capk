/* capk sensors: events from ASensorManager, delivered on the main thread through its ALooper,
 * and only while the activity is resumed (a sensor left running drains the battery). */
#include "capk.h"
#include <android/looper.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#define LOOPER_ID_SENSOR 4
#define MAX_SENSORS 8

static ASensorManager *mgr;
static ASensorEventQueue *queue;
static struct {
    int type, period_us, enabled;
    ASensor const *sensor;
    capk_sensor_fn *fn;
} sens[MAX_SENSORS];
static int resumed;
static capk_app *app_ptr;

static void enable(int i)
{
    if (sens[i].enabled || !sens[i].fn) return;
    if (ASensorEventQueue_registerSensor(queue, sens[i].sensor, sens[i].period_us, 0) < 0) {
        LOGE("sensor %s: cannot enable", ASensor_getName(sens[i].sensor));
        return;
    }
    sens[i].enabled = 1;
}

static void disable(int i)
{
    if (!sens[i].enabled) return;
    ASensorEventQueue_disableSensor(queue, sens[i].sensor);
    sens[i].enabled = 0;
}

static void on_lifecycle(int is_resumed)
{
    resumed = is_resumed;
    for (int i = 0; i < MAX_SENSORS; i++) { if (resumed) enable(i); else disable(i); }
}

static int on_events(int fd, int events, void *data)
{
    (void)fd; (void)events; (void)data;
    ASensorEvent ev[16];
    ssize_t n;
    while ((n = ASensorEventQueue_getEvents(queue, ev, 16)) > 0)
        for (ssize_t k = 0; k < n; k++)
            for (int i = 0; i < MAX_SENSORS; i++)
                if (sens[i].enabled && sens[i].type == ev[k].type) sens[i].fn(app_ptr, &ev[k]);
    return 1;
}

/* the process name is the package name */
static const char *package_name(void)
{
    static char name[256];
    int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, name, sizeof name - 1) : -1;
    if (fd >= 0) close(fd);
    name[n > 0 ? n : 0] = 0;
    return name;
}

int capk_sensor_start(capk_app *a, int type, int period_us, capk_sensor_fn *fn)
{
    app_ptr = a;
    if (!mgr && !(mgr = ASensorManager_getInstanceForPackage(package_name()))) {
        LOGE("no sensor manager");
        return -1;
    }
    if (!queue) {
        queue = ASensorManager_createEventQueue(mgr, ALooper_forThread(), LOOPER_ID_SENSOR,
                                                on_events, NULL);
        if (!queue) { LOGE("cannot create a sensor event queue"); return -1; }
    }
    capk__on_lifecycle(on_lifecycle);
    resumed = a->resumed;
    ASensor const *s = ASensorManager_getDefaultSensor(mgr, type);
    if (!s) { LOGI("no sensor of type %d", type); return -1; }
    int slot = -1;
    for (int i = 0; i < MAX_SENSORS; i++) {
        if (sens[i].fn && sens[i].type == type) { slot = i; break; }
        if (!sens[i].fn && slot < 0) slot = i;
    }
    if (slot < 0) { LOGE("more than %d sensors", MAX_SENSORS); return -1; }
    disable(slot);
    sens[slot].type = type;
    sens[slot].period_us = period_us;
    sens[slot].sensor = s;
    sens[slot].fn = fn;
    LOGI("sensor: %s (%s), every %d us", ASensor_getName(s), ASensor_getVendor(s), period_us);
    if (resumed) enable(slot);
    return 0;
}

void capk_sensor_stop(capk_app *a, int type)
{
    (void)a;
    for (int i = 0; i < MAX_SENSORS; i++)
        if (sens[i].fn && sens[i].type == type) { disable(i); sens[i].fn = NULL; }
}
