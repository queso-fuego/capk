#ifndef _CAPK_ANDROID_SENSOR_H
#define _CAPK_ANDROID_SENSOR_H
/* Sensors (libandroid). Values and the ASensorEvent layout as in the NDK's sensor.h, except
 * that C99 has no anonymous unions: where the NDK writes e->acceleration.x, capk writes
 * e->u.vector.x (same memory). tests/platform_abi.c pins the layout. */
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <android/looper.h>

enum {
    ASENSOR_TYPE_INVALID = -1,
    ASENSOR_TYPE_ACCELEROMETER = 1,         /* m/s^2, includes gravity */
    ASENSOR_TYPE_MAGNETIC_FIELD = 2,        /* uT */
    ASENSOR_TYPE_GYROSCOPE = 4,             /* rad/s */
    ASENSOR_TYPE_LIGHT = 5,                 /* lux, in u.data[0] */
    ASENSOR_TYPE_PRESSURE = 6,              /* hPa, in u.data[0] */
    ASENSOR_TYPE_PROXIMITY = 8,             /* cm, in u.data[0] */
    ASENSOR_TYPE_GRAVITY = 9,               /* m/s^2 */
    ASENSOR_TYPE_LINEAR_ACCELERATION = 10,  /* m/s^2, without gravity */
    ASENSOR_TYPE_ROTATION_VECTOR = 11,      /* a quaternion x, y, z, w in u.data: the device's axes to
                                               east, north, up; then the heading's error, rad, or -1 */
    ASENSOR_TYPE_RELATIVE_HUMIDITY = 12,
    ASENSOR_TYPE_AMBIENT_TEMPERATURE = 13,
    ASENSOR_TYPE_GAME_ROTATION_VECTOR = 15,
    ASENSOR_TYPE_STEP_COUNTER = 19,         /* in u.u64[0] */
    ASENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR = 20   /* the same without a gyroscope */
};
enum { ASENSOR_STATUS_NO_CONTACT = -1, ASENSOR_STATUS_UNRELIABLE = 0,
       ASENSOR_STATUS_ACCURACY_LOW = 1, ASENSOR_STATUS_ACCURACY_MEDIUM = 2,
       ASENSOR_STATUS_ACCURACY_HIGH = 3 };
#define ASENSOR_STANDARD_GRAVITY 9.80665f

typedef struct ASensorVector {
    float x, y, z;                          /* NDK: also v[3], or azimuth, pitch, roll */
    int8_t status;
    uint8_t reserved[3];
} ASensorVector;

typedef struct ASensorEvent {
    int32_t version;                        /* sizeof(ASensorEvent) */
    int32_t sensor;
    int32_t type;                           /* ASENSOR_TYPE_* */
    int32_t reserved0;
    int64_t timestamp;                      /* ns, CLOCK_BOOTTIME */
    union {
        float data[16];
        ASensorVector vector;               /* accelerometer, magnetic field, gyroscope, ... */
        uint64_t u64[8];
    } u;
    uint32_t flags;
    int32_t reserved1[3];
} ASensorEvent;

typedef struct ASensorManager ASensorManager;
typedef struct ASensorEventQueue ASensorEventQueue;
typedef struct ASensor ASensor;
typedef const ASensor *ASensorRef;
typedef ASensorRef const *ASensorList;

ASensorManager *ASensorManager_getInstanceForPackage(const char *packageName);   /* API 26 */
ASensor const *ASensorManager_getDefaultSensor(ASensorManager *m, int type);
int ASensorManager_getSensorList(ASensorManager *m, ASensorList *list);
ASensorEventQueue *ASensorManager_createEventQueue(ASensorManager *m, ALooper *looper, int ident,
                                                   ALooper_callbackFunc cb, void *data);
int ASensorManager_destroyEventQueue(ASensorManager *m, ASensorEventQueue *q);

/* API 26 */
int ASensorEventQueue_registerSensor(ASensorEventQueue *q, ASensor const *s,
                                     int32_t samplingPeriodUs, int64_t maxBatchReportLatencyUs);
int ASensorEventQueue_enableSensor(ASensorEventQueue *q, ASensor const *s);
int ASensorEventQueue_disableSensor(ASensorEventQueue *q, ASensor const *s);
int ASensorEventQueue_setEventRate(ASensorEventQueue *q, ASensor const *s, int32_t usec);
int ASensorEventQueue_hasEvents(ASensorEventQueue *q);
ssize_t ASensorEventQueue_getEvents(ASensorEventQueue *q, ASensorEvent *events, size_t count);

const char *ASensor_getName(ASensor const *s);
const char *ASensor_getVendor(ASensor const *s);
int ASensor_getType(ASensor const *s);
float ASensor_getResolution(ASensor const *s);
int ASensor_getMinDelay(ASensor const *s);
#endif
