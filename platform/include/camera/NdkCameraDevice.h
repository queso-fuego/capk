#ifndef _CAPK_CAMERA_NDKCAMERADEVICE_H
#define _CAPK_CAMERA_NDKCAMERADEVICE_H
/* ACameraDevice (libcamera2ndk, API 24): an open camera. Its state callbacks run on a thread
   of the camera library's own: onDisconnected when another app takes the camera or it goes
   away, onError with an ERROR_CAMERA_* code. Either way, close it. */
#include <camera/NdkCameraCaptureSession.h>
#include <camera/NdkCameraError.h>
#include <camera/NdkCaptureRequest.h>
#include <camera/NdkCameraWindowType.h>

typedef struct ACameraDevice ACameraDevice;

typedef void (*ACameraDevice_StateCallback)(void *context, ACameraDevice *device);
typedef void (*ACameraDevice_ErrorStateCallback)(void *context, ACameraDevice *device, int error);
typedef struct ACameraDevice_StateCallbacks {
    void *context;
    ACameraDevice_StateCallback onDisconnected;
    ACameraDevice_ErrorStateCallback onError;
} ACameraDevice_StateCallbacks;
typedef ACameraDevice_StateCallbacks ACameraDevice_stateCallbacks;

enum {
    ERROR_CAMERA_IN_USE = 1, ERROR_MAX_CAMERAS_IN_USE = 2, ERROR_CAMERA_DISABLED = 3,
    ERROR_CAMERA_DEVICE = 4, ERROR_CAMERA_SERVICE = 5
};
typedef enum {
    TEMPLATE_PREVIEW = 1, TEMPLATE_STILL_CAPTURE = 2, TEMPLATE_RECORD = 3,
    TEMPLATE_VIDEO_SNAPSHOT = 4, TEMPLATE_ZERO_SHUTTER_LAG = 5, TEMPLATE_MANUAL = 6
} ACameraDevice_request_template;

typedef struct ACaptureSessionOutput ACaptureSessionOutput;
typedef struct ACaptureSessionOutputContainer ACaptureSessionOutputContainer;

camera_status_t ACameraDevice_close(ACameraDevice *device);
const char     *ACameraDevice_getId(const ACameraDevice *device);
camera_status_t ACameraDevice_createCaptureRequest(const ACameraDevice *device,
                                                   ACameraDevice_request_template templateId,
                                                   ACaptureRequest **request);
camera_status_t ACaptureSessionOutputContainer_create(ACaptureSessionOutputContainer **container);
void            ACaptureSessionOutputContainer_free(ACaptureSessionOutputContainer *container);
camera_status_t ACaptureSessionOutputContainer_add(ACaptureSessionOutputContainer *container,
                                                   const ACaptureSessionOutput *output);
camera_status_t ACaptureSessionOutput_create(ACameraWindowType *anw,
                                             ACaptureSessionOutput **output);
void            ACaptureSessionOutput_free(ACaptureSessionOutput *output);
/* closes the device's previous session, if any */
camera_status_t ACameraDevice_createCaptureSession(
    ACameraDevice *device, const ACaptureSessionOutputContainer *outputs,
    const ACameraCaptureSession_stateCallbacks *callbacks, ACameraCaptureSession **session);
#endif
