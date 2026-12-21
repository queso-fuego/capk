#ifndef _CAPK_CAMERA_NDKCAMERAMETADATATAGS_H
#define _CAPK_CAMERA_NDKCAMERAMETADATATAGS_H
/* The metadata tags capk uses: a camera's characteristics, and settings in a capture request.
   A tag is its section's number << 16 plus its index in the section. */
typedef enum {
    ACAMERA_CONTROL_AE_TARGET_FPS_RANGE = 0x10005,      /* int32[2]: the least and the most frames a second */
    ACAMERA_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES = 0x10014,   /* int32[2 * n] */
    ACAMERA_JPEG_ORIENTATION = 0x70003,         /* int32: degrees clockwise, 0 90 180 270 */
    ACAMERA_JPEG_QUALITY = 0x70004,             /* byte: 1 to 100 */
    ACAMERA_LENS_FACING = 0x80005,              /* byte: ACAMERA_LENS_FACING_* */
    /* int32 quadruples: format (AIMAGE_FORMAT_*), width, height, and whether it is an input */
    ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS = 0xd000a,
    /* int32: degrees clockwise to turn the sensor's image upright on the device in its
       natural orientation */
    ACAMERA_SENSOR_ORIENTATION = 0xe000e
} acamera_metadata_tag_t;

enum {
    ACAMERA_LENS_FACING_FRONT = 0, ACAMERA_LENS_FACING_BACK = 1, ACAMERA_LENS_FACING_EXTERNAL = 2
};
enum {
    ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT = 0,
    ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_INPUT = 1
};
#endif
