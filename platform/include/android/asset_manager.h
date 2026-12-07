#ifndef _CAPK_ANDROID_ASSET_MANAGER_H
#define _CAPK_ANDROID_ASSET_MANAGER_H
#include <sys/types.h>
typedef struct AAssetManager AAssetManager;
typedef struct AAsset AAsset;
enum { AASSET_MODE_UNKNOWN = 0, AASSET_MODE_RANDOM = 1, AASSET_MODE_STREAMING = 2,
       AASSET_MODE_BUFFER = 3 };
AAsset *AAssetManager_open(AAssetManager *m, const char *name, int mode);
int AAsset_read(AAsset *a, void *buf, size_t n);
off_t AAsset_seek(AAsset *a, off_t off, int whence);
void AAsset_close(AAsset *a);
const void *AAsset_getBuffer(AAsset *a);
off_t AAsset_getLength(AAsset *a);
off_t AAsset_getRemainingLength(AAsset *a);
#endif
