#ifndef _CAPK_ANDROID_HARDWARE_BUFFER_H
#define _CAPK_ANDROID_HARDWARE_BUFFER_H
/* AHardwareBuffer (API 26): memory that the codecs, the camera and the GPU share. capk only
   passes it on, from AImage_getHardwareBuffer to EGL. */
typedef struct AHardwareBuffer AHardwareBuffer;
enum { AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE = 1 << 8 };
#endif
