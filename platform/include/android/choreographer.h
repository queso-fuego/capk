#ifndef _CAPK_ANDROID_CHOREOGRAPHER_H
#define _CAPK_ANDROID_CHOREOGRAPHER_H
#include <stdint.h>
typedef struct AChoreographer AChoreographer;
typedef void (*AChoreographer_frameCallback64)(int64_t frameTimeNanos, void *data);
AChoreographer *AChoreographer_getInstance(void);                   /* API 24 */
void AChoreographer_postFrameCallback64(AChoreographer *c, AChoreographer_frameCallback64 cb,
                                        void *data);                 /* API 29 */
void AChoreographer_postFrameCallbackDelayed64(AChoreographer *c, AChoreographer_frameCallback64 cb,
                                               void *data, uint32_t delayMillis); /* API 29 */
#endif
