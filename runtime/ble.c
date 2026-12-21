/* capk ble: what Android calls in an app that uses Bluetooth LE (capk_ble_scan in capk.h). Built in with
 * BLE := 1 in the app's Makefile, which also puts the classes capk.Near, capk.Link and capk.Radio in the APK
 * (tools/mkdex.c): their methods are these functions, which run on the main thread. The work is in
 * runtime/jni.c. */
#include "capk.h"
#include <jni.h>

#define METHOD(type, name) __attribute__((visibility("default"))) type Java_capk_##name
/* two methods of one name: JNI tells them apart by their parameters */
#define VALUE(name, rest) METHOD(void, Link_##name##__Landroid_bluetooth_BluetoothGatt_2Landroid_bluetooth_BluetoothGattCharacteristic_2##rest)

METHOD(void, Near_onScanResult)(JNIEnv *env, jobject self, jint type, jobject result)
{
    (void)self; (void)type;
    capk__ble_near(env, result);
}
METHOD(void, Near_onScanFailed)(JNIEnv *env, jobject self, jint why)
{
    (void)env; (void)self;
    capk__ble_scan_failed(why);
}

METHOD(void, Radio_onReceive)(JNIEnv *env, jobject self, jobject context, jobject intent)
{
    (void)self; (void)context;
    capk__ble_radio(env, intent);
}

METHOD(void, Link_onConnectionStateChange)(JNIEnv *env, jobject self, jobject gatt, jint status, jint state)
{
    (void)self;
    capk__ble_state(env, gatt, status, state);
}
METHOD(void, Link_onServicesDiscovered)(JNIEnv *env, jobject self, jobject gatt, jint status)
{
    (void)self;
    capk__ble_services(env, gatt, status);
}
METHOD(void, Link_onDescriptorWrite)(JNIEnv *env, jobject self, jobject gatt, jobject descriptor, jint status)
{
    (void)self; (void)descriptor;
    capk__ble_listening(env, gatt, status);
}

/* Android 13 and later */
VALUE(onCharacteristicRead, _3BI)(JNIEnv *env, jobject self, jobject gatt, jobject c, jbyteArray bytes, jint status)
{
    (void)self;
    capk__ble_data(env, gatt, c, bytes, status, 1);
}
VALUE(onCharacteristicChanged, _3B)(JNIEnv *env, jobject self, jobject gatt, jobject c, jbyteArray bytes)
{
    (void)self;
    capk__ble_data(env, gatt, c, bytes, 0, 0);
}
/* before it: the bytes are in the characteristic */
VALUE(onCharacteristicRead, I)(JNIEnv *env, jobject self, jobject gatt, jobject c, jint status)
{
    (void)self;
    capk__ble_data(env, gatt, c, NULL, status, 1);
}
VALUE(onCharacteristicChanged, )(JNIEnv *env, jobject self, jobject gatt, jobject c)
{
    (void)self;
    capk__ble_data(env, gatt, c, NULL, 0, 0);
}
