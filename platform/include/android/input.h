#ifndef _CAPK_ANDROID_INPUT_H
#define _CAPK_ANDROID_INPUT_H
#include <stddef.h>
#include <stdint.h>
#include <android/keycodes.h>
#include <android/looper.h>
#include <jni.h>
typedef struct AInputEvent AInputEvent;
typedef struct AInputQueue AInputQueue;
enum { AINPUT_EVENT_TYPE_KEY = 1, AINPUT_EVENT_TYPE_MOTION = 2 };
enum { AKEY_EVENT_ACTION_DOWN = 0, AKEY_EVENT_ACTION_UP = 1, AKEY_EVENT_ACTION_MULTIPLE = 2 };
enum { AMOTION_EVENT_ACTION_MASK = 0xff, AMOTION_EVENT_ACTION_POINTER_INDEX_MASK = 0xff00,
       AMOTION_EVENT_ACTION_DOWN = 0, AMOTION_EVENT_ACTION_UP = 1, AMOTION_EVENT_ACTION_MOVE = 2,
       AMOTION_EVENT_ACTION_CANCEL = 3, AMOTION_EVENT_ACTION_OUTSIDE = 4,
       AMOTION_EVENT_ACTION_POINTER_DOWN = 5, AMOTION_EVENT_ACTION_POINTER_UP = 6,
       AMOTION_EVENT_ACTION_HOVER_MOVE = 7, AMOTION_EVENT_ACTION_SCROLL = 8,
       AMOTION_EVENT_ACTION_HOVER_ENTER = 9, AMOTION_EVENT_ACTION_HOVER_EXIT = 10 };
#define AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT 8
/* AMotionEvent_getAxisValue: a mouse wheel (ACTION_SCROLL) gives VSCROLL, +1 a notch away
   from the user */
enum { AMOTION_EVENT_AXIS_X = 0, AMOTION_EVENT_AXIS_Y = 1, AMOTION_EVENT_AXIS_VSCROLL = 9,
       AMOTION_EVENT_AXIS_HSCROLL = 10 };
/* AKeyEvent_getMetaState: the modifier keys held */
enum { AMETA_NONE = 0, AMETA_SHIFT_ON = 0x01, AMETA_ALT_ON = 0x02, AMETA_CTRL_ON = 0x1000,
       AMETA_META_ON = 0x10000 };
enum { AINPUT_SOURCE_KEYBOARD = 0x101, AINPUT_SOURCE_TOUCHSCREEN = 0x1002,
       AINPUT_SOURCE_MOUSE = 0x2002, AINPUT_SOURCE_STYLUS = 0x4002 };
int32_t AInputEvent_getType(const AInputEvent *e);
int32_t AInputEvent_getDeviceId(const AInputEvent *e);
int32_t AInputEvent_getSource(const AInputEvent *e);
/* the event of a Java MotionEvent, for AInputEvent_release (both API 31) */
const AInputEvent *AMotionEvent_fromJava(JNIEnv *env, jobject event);
void AInputEvent_release(const AInputEvent *e);
int32_t AKeyEvent_getAction(const AInputEvent *e);
int32_t AKeyEvent_getKeyCode(const AInputEvent *e);
int32_t AKeyEvent_getRepeatCount(const AInputEvent *e);
int32_t AKeyEvent_getMetaState(const AInputEvent *e);
int32_t AMotionEvent_getAction(const AInputEvent *e);
int64_t AMotionEvent_getEventTime(const AInputEvent *e);
size_t AMotionEvent_getPointerCount(const AInputEvent *e);
int32_t AMotionEvent_getPointerId(const AInputEvent *e, size_t i);
float AMotionEvent_getX(const AInputEvent *e, size_t i);
float AMotionEvent_getY(const AInputEvent *e, size_t i);
float AMotionEvent_getAxisValue(const AInputEvent *e, int32_t axis, size_t i);
float AMotionEvent_getRawX(const AInputEvent *e, size_t i);
float AMotionEvent_getRawY(const AInputEvent *e, size_t i);
float AMotionEvent_getPressure(const AInputEvent *e, size_t i);
size_t AMotionEvent_getHistorySize(const AInputEvent *e);
float AMotionEvent_getHistoricalX(const AInputEvent *e, size_t i, size_t h);
float AMotionEvent_getHistoricalY(const AInputEvent *e, size_t i, size_t h);
void AInputQueue_attachLooper(AInputQueue *q, ALooper *l, int ident, ALooper_callbackFunc cb, void *data);
void AInputQueue_detachLooper(AInputQueue *q);
int32_t AInputQueue_hasEvents(AInputQueue *q);
int32_t AInputQueue_getEvent(AInputQueue *q, AInputEvent **out);
int32_t AInputQueue_preDispatchEvent(AInputQueue *q, AInputEvent *e);
void AInputQueue_finishEvent(AInputQueue *q, AInputEvent *e, int handled);
#endif
