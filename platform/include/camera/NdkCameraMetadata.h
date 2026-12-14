#ifndef _CAPK_CAMERA_NDKCAMERAMETADATA_H
#define _CAPK_CAMERA_NDKCAMERAMETADATA_H
/* ACameraMetadata (libcamera2ndk, API 24): a camera's characteristics, or a capture's
   settings and results, as tagged arrays of one type each */
#include <stdint.h>
#include <camera/NdkCameraError.h>
#include <camera/NdkCameraMetadataTags.h>

typedef struct ACameraMetadata ACameraMetadata;
enum {
    ACAMERA_TYPE_BYTE = 0, ACAMERA_TYPE_INT32 = 1, ACAMERA_TYPE_FLOAT = 2,
    ACAMERA_TYPE_INT64 = 3, ACAMERA_TYPE_DOUBLE = 4, ACAMERA_TYPE_RATIONAL = 5
};
typedef struct ACameraMetadata_rational {
    int32_t numerator, denominator;
} ACameraMetadata_rational;
typedef struct ACameraMetadata_const_entry {
    uint32_t tag;
    uint8_t type;                               /* ACAMERA_TYPE_* */
    uint32_t count;                             /* values, not bytes */
    union {
        const uint8_t *u8;
        const int32_t *i32;
        const float *f;
        const int64_t *i64;
        const double *d;
        const ACameraMetadata_rational *r;
    } data;
} ACameraMetadata_const_entry;

/* ACAMERA_ERROR_METADATA_NOT_FOUND if the tag is not there */
camera_status_t ACameraMetadata_getConstEntry(const ACameraMetadata *metadata, uint32_t tag,
                                              ACameraMetadata_const_entry *entry);
void            ACameraMetadata_free(ACameraMetadata *metadata);
#endif
