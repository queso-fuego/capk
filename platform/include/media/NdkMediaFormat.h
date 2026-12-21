#ifndef _CAPK_MEDIA_NDKMEDIAFORMAT_H
#define _CAPK_MEDIA_NDKMEDIAFORMAT_H
/* AMediaFormat (libmediandk, API 21): what a track or a codec's output is, as named values. The
   getters return false if the name is missing or its value is of another type; a string from
   AMediaFormat_getString lives until the next one is asked for, or the format is deleted. The NDK
   declares the names as variables (AMEDIAFORMAT_KEY_MIME); capk as the strings that they hold. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <media/NdkMediaError.h>

#define AMEDIAFORMAT_KEY_MIME          "mime"
#define AMEDIAFORMAT_KEY_DURATION      "durationUs"
#define AMEDIAFORMAT_KEY_BIT_RATE      "bitrate"
#define AMEDIAFORMAT_KEY_SAMPLE_RATE   "sample-rate"
#define AMEDIAFORMAT_KEY_CHANNEL_COUNT "channel-count"
#define AMEDIAFORMAT_KEY_PCM_ENCODING  "pcm-encoding"
#define AMEDIAFORMAT_KEY_AAC_PROFILE   "aac-profile"
#define AMEDIAFORMAT_KEY_MAX_INPUT_SIZE "max-input-size"
/* a video's: a pixel is SAR_WIDTH wide and SAR_HEIGHT high; ROTATION: clockwise, in degrees */
#define AMEDIAFORMAT_KEY_WIDTH         "width"
#define AMEDIAFORMAT_KEY_HEIGHT        "height"
#define AMEDIAFORMAT_KEY_DISPLAY_WIDTH "display-width"
#define AMEDIAFORMAT_KEY_DISPLAY_HEIGHT "display-height"
#define AMEDIAFORMAT_KEY_SAR_WIDTH     "sar-width"
#define AMEDIAFORMAT_KEY_SAR_HEIGHT    "sar-height"
#define AMEDIAFORMAT_KEY_ROTATION      "rotation-degrees"
#define AMEDIAFORMAT_KEY_FRAME_RATE    "frame-rate"
#define AMEDIAFORMAT_KEY_COLOR_FORMAT  "color-format"
#define AMEDIAFORMAT_KEY_I_FRAME_INTERVAL "i-frame-interval"
#define AMEDIAFORMAT_KEY_PROFILE       "profile"
#define AMEDIAFORMAT_KEY_COLOR_STANDARD "color-standard"
#define AMEDIAFORMAT_KEY_COLOR_RANGE   "color-range"
#define AMEDIAFORMAT_KEY_COLOR_TRANSFER "color-transfer"

typedef struct AMediaFormat AMediaFormat;
AMediaFormat  *AMediaFormat_new(void);
media_status_t AMediaFormat_delete(AMediaFormat *format);
const char    *AMediaFormat_toString(AMediaFormat *format);
bool AMediaFormat_getInt32(AMediaFormat *format, const char *name, int32_t *out);
bool AMediaFormat_getInt64(AMediaFormat *format, const char *name, int64_t *out);
bool AMediaFormat_getString(AMediaFormat *format, const char *name, const char **out);
void AMediaFormat_setInt32(AMediaFormat *format, const char *name, int32_t value);
void AMediaFormat_setInt64(AMediaFormat *format, const char *name, int64_t value);
void AMediaFormat_setString(AMediaFormat *format, const char *name, const char *value);
#endif
