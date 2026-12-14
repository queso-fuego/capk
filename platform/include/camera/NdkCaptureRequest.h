#ifndef _CAPK_CAMERA_NDKCAPTUREREQUEST_H
#define _CAPK_CAMERA_NDKCAPTUREREQUEST_H
/* ACaptureRequest (libcamera2ndk, API 24): the settings of a capture and the windows it
   draws into. ACameraDevice_createCaptureRequest makes one from a template. */
#include <stdint.h>
#include <camera/NdkCameraError.h>
#include <camera/NdkCameraMetadata.h>
#include <camera/NdkCameraWindowType.h>

typedef struct ACaptureRequest ACaptureRequest;
typedef struct ACameraOutputTarget ACameraOutputTarget;

camera_status_t ACameraOutputTarget_create(ACameraWindowType *window, ACameraOutputTarget **output);
void            ACameraOutputTarget_free(ACameraOutputTarget *output);
camera_status_t ACaptureRequest_addTarget(ACaptureRequest *request,
                                          const ACameraOutputTarget *output);
camera_status_t ACaptureRequest_removeTarget(ACaptureRequest *request,
                                             const ACameraOutputTarget *output);
camera_status_t ACaptureRequest_getConstEntry(const ACaptureRequest *request, uint32_t tag,
                                              ACameraMetadata_const_entry *entry);
camera_status_t ACaptureRequest_setEntry_u8(ACaptureRequest *request, uint32_t tag,
                                            uint32_t count, const uint8_t *data);
camera_status_t ACaptureRequest_setEntry_i32(ACaptureRequest *request, uint32_t tag,
                                             uint32_t count, const int32_t *data);
void            ACaptureRequest_free(ACaptureRequest *request);
#endif
