/* What Bluetooth LE devices send, as text: their advertisements, and the values that they have. Bytes in,
 * words out; nothing here knows Android. */
#ifndef BLE_H
#define BLE_H
#include <stddef.h>
#include <stdint.h>

enum { UUID_TEXT = 37, SERVICES = 24, MAKER_BYTES = 64 };

/* what the parts of an advertisement say */
typedef struct {
    char name[64];                      /* "" if it says none */
    int look;                           /* its appearance (ble_kind_name), or 0 */
    int power;                          /* what it sends with, in dBm; NO_POWER */
    int flags;                          /* or -1 */
    int maker;                          /* the company's number, or -1 */
    uint8_t said[MAKER_BYTES];          /* what it says in its own way */
    int nsaid;
    char service[SERVICES][UUID_TEXT];  /* those it names, or has data of */
    int nservices;
} advert;
#define NO_POWER 127

void ble_parse(advert *a, const uint8_t *d, int size);
/* what sort of thing it seems to be: "Smartwatch", "Phone or computer", or NULL */
const char *ble_guess(const advert *a);
const char *ble_made_by(const advert *a);       /* or NULL */

/* a UUID as text to the short number it stands for, or -1 for one that its maker made up */
int ble_short(const char *uuid);
/* the name of a service or a value: "Battery", "Service fd00", or the whole UUID if it is a long one */
const char *ble_service(const char *uuid);
const char *ble_value(const char *uuid);

/* a value's bytes, in words if it is known what they mean */
void ble_say(char *s, size_t n, const char *uuid, const uint8_t *d, int size);
void ble_hex(char *s, size_t n, const uint8_t *d, int size);

/* names.c: NULL if the number is not known */
const char *ble_service_name(int id);
const char *ble_value_name(int id);
const char *ble_maker_name(int id);
const char *ble_kind_name(int look);
#endif
