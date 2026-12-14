#ifndef _CAPK_CAMERA_NDKCAMERAMANAGER_H
#define _CAPK_CAMERA_NDKCAMERAMANAGER_H
/* ACameraManager (libcamera2ndk, API 24): the cameras, their characteristics, and opening
   one, which needs the CAMERA permission. Listing them and reading their characteristics
   does not. */
#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraError.h>
#include <camera/NdkCameraMetadata.h>

typedef struct ACameraManager ACameraManager;
typedef struct ACameraIdList {
    int numCameras;
    const char **cameraIds;
} ACameraIdList;

ACameraManager *ACameraManager_create(void);
void            ACameraManager_delete(ACameraManager *manager);
camera_status_t ACameraManager_getCameraIdList(ACameraManager *manager,
                                               ACameraIdList **cameraIdList);
void            ACameraManager_deleteCameraIdList(ACameraIdList *cameraIdList);
/* *characteristics is the caller's: ACameraMetadata_free it */
camera_status_t ACameraManager_getCameraCharacteristics(ACameraManager *manager,
                                                        const char *cameraId,
                                                        ACameraMetadata **characteristics);
/* opens the camera before returning; the callbacks must stay valid until it is closed */
camera_status_t ACameraManager_openCamera(ACameraManager *manager, const char *cameraId,
                                          ACameraDevice_StateCallbacks *callback,
                                          ACameraDevice **device);
#endif
