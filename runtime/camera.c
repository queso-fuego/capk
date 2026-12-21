/* capk camera: a live picture and photos through the camera2 NDK API (libcamera2ndk), the
 * frames and photos coming through AImageReaders (libmediandk). An app that never starts a
 * camera links neither.
 *
 * Threads: the preview reader calls on_preview on a thread of its own, which converts the
 * YUV frame to RGB there, turned upright for the screen. Frames reach the main thread through
 * three canvases: the converter fills `back`, the main thread draws `front`, and they trade
 * through `mid` with an atomic exchange, whose FRESH bit says mid holds a frame not yet
 * shown. A byte down a pipe on the main looper says a frame, a photo or an error has come.
 * For a film (film.c) a session has the window of an encoder instead of the photos' reader.
 * The camera is closed on pause, so other apps can have it, and opened again on resume. */
#include "capk.h"
#include <android/looper.h>
#include <camera/NdkCameraManager.h>
#include <fcntl.h>
#include <media/NdkImageReader.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LOOPER_ID_CAMERA 6
#define PERM "android.permission.CAMERA"
#define MAX_CAMERAS 8
/* the preview stays within 1920x1080, the size every camera can stream beside a full-size
   JPEG (the guaranteed stream combinations: YUV PREVIEW + JPEG MAXIMUM) */
#define PREVIEW_LONG 1920
#define PREVIEW_SHORT 1080
#define OUTPUT ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT

enum { EV_FRAME = 1, EV_PHOTO, EV_PHOTO_FAILED, EV_LOST };
enum { FRESH = 4 };

typedef struct {
    char id[32];
    int facing, orientation;
} camera;

static ACameraManager *mgr;
static camera cams[MAX_CAMERAS];
static int ncams = -1;                  /* not listed yet */

static capk_app *app;
static int resumed, state, pipe_fd[2] = { -1, -1 };
static int want = -1, want_w, want_h;   /* the camera asked for, and its size */
static int open_i = -1;                 /* the camera the buffers are for */
static int frame_w, frame_h, jpeg_w, jpeg_h;
static const capk__film_hooks *film;     /* NULL: photos */
static int film_w, film_h;

static ACameraDevice *dev;
static ACameraCaptureSession *session;
static AImageReader *preview, *still;
static ACaptureSessionOutputContainer *outputs;
static ACaptureSessionOutput *preview_out, *still_out, *film_out;
static ACameraOutputTarget *preview_target, *still_target, *film_target;
static ACaptureRequest *repeat_req, *still_req;

/* frames: buf[back] is the converter's, buf[front] the main thread's, mid between them */
static capk_canvas buf[3];
static int front, back = 1, mid = 2, shown;
static int turn, mirror;                /* how the converter turns frames: set by main */
static int lost_error;                  /* from the device callbacks */
static int shown_w, shown_h;            /* the frame size last shown, for the log */

/* the photo on its way */
static capk_photo_fn *photo_fn;
static void *photo_user;
static void *photo_data;                /* malloc'd by the still reader's thread */
static size_t photo_size;

static void signal_main(char ev)
{
    ssize_t r = write(pipe_fd[1], &ev, 1);    /* a full pipe: the main thread is behind */
    (void)r;
}

/* ------------------------------------------------------------------ the cameras */

static int list_cameras(void)
{
    if (ncams >= 0) return ncams;
    ncams = 0;
    if (!mgr && !(mgr = ACameraManager_create())) { LOGE("camera: no camera manager"); return 0; }
    ACameraIdList *ids = NULL;
    if (ACameraManager_getCameraIdList(mgr, &ids) != ACAMERA_OK || !ids) return 0;
    for (int i = 0; i < ids->numCameras && ncams < MAX_CAMERAS; i++) {
        ACameraMetadata *m = NULL;
        if (strlen(ids->cameraIds[i]) >= sizeof cams[0].id ||
            ACameraManager_getCameraCharacteristics(mgr, ids->cameraIds[i], &m) != ACAMERA_OK)
            continue;
        camera *c = &cams[ncams++];
        strcpy(c->id, ids->cameraIds[i]);
        ACameraMetadata_const_entry e;
        c->facing = ACameraMetadata_getConstEntry(m, ACAMERA_LENS_FACING, &e) == ACAMERA_OK
                    && e.count ? e.data.u8[0] : CAPK_FACING_EXTERNAL;
        c->orientation = ACameraMetadata_getConstEntry(m, ACAMERA_SENSOR_ORIENTATION, &e)
                         == ACAMERA_OK && e.count ? e.data.i32[0] : 0;
        ACameraMetadata_free(m);
        LOGI("camera %s: facing %s, sensor turned %d", c->id,
             c->facing == CAPK_FACING_FRONT ? "front" : c->facing == CAPK_FACING_BACK ? "back"
                                                                                  : "external",
             c->orientation);
    }
    ACameraManager_deleteCameraIdList(ids);
    return ncams;
}

int capk_camera_count(capk_app *a) { (void)a; return list_cameras(); }

int capk_camera_facing(capk_app *a, int i)
{
    return i >= 0 && i < capk_camera_count(a) ? cams[i].facing : -1;
}

static int64_t area(int w, int h) { return (int64_t)w * h; }

/* w x h and the shape of W x H agree within 1% */
static int same_shape(int w, int h, int W, int H)
{
    int64_t off = area(w, H) - area(h, W);
    return (off < 0 ? -off : off) * 100 <= area(h, W);
}

/* The sizes to stream: the largest JPEG for which there is a YUV size of the same shape within
   max_w x max_h either way round (and within PREVIEW_*), the largest of those, so that the
   picture shows what the photo will. A camera with no such pair: its largest JPEG, and the
   largest YUV that fits, or else the smallest. */
static int pick_sizes(const camera *c, int max_w, int max_h)
{
    ACameraMetadata *m = NULL;
    if (ACameraManager_getCameraCharacteristics(mgr, c->id, &m) != ACAMERA_OK) return -1;
    ACameraMetadata_const_entry e;
    if (ACameraMetadata_getConstEntry(m, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e)
        != ACAMERA_OK) {
        ACameraMetadata_free(m);
        return -1;
    }
    int big = max_w > max_h ? max_w : max_h, small = max_w > max_h ? max_h : max_w;
    if (big <= 0) big = small = 1 << 30;
    if (big > PREVIEW_LONG) big = PREVIEW_LONG;
    if (small > PREVIEW_SHORT) small = PREVIEW_SHORT;
    /* the largest JPEG, the largest YUV that fits, the smallest YUV */
    int jw = 0, jh = 0, fw = 0, fh = 0, sw = 0, sh = 0;
    jpeg_w = jpeg_h = frame_w = frame_h = 0;
    for (uint32_t i = 0; i + 4 <= e.count; i += 4) {
        const int32_t *j = e.data.i32 + i;
        if (j[0] == AIMAGE_FORMAT_YUV_420_888 && j[3] == OUTPUT) {
            int w = j[1], h = j[2], l = w > h ? w : h, n = w > h ? h : w;
            if (!sw || area(w, h) < area(sw, sh)) { sw = w; sh = h; }
            if (l <= big && n <= small && area(w, h) > area(fw, fh)) { fw = w; fh = h; }
        }
        if (j[0] != AIMAGE_FORMAT_JPEG || j[3] != OUTPUT) continue;
        if (area(j[1], j[2]) > area(jw, jh)) { jw = j[1]; jh = j[2]; }
        if (area(j[1], j[2]) <= area(jpeg_w, jpeg_h)) continue;
        int yw = 0, yh = 0;                      /* its shape's largest YUV that fits */
        for (uint32_t k = 0; k + 4 <= e.count; k += 4) {
            const int32_t *y = e.data.i32 + k;
            int w = y[1], h = y[2], l = w > h ? w : h, n = w > h ? h : w;
            if (y[0] == AIMAGE_FORMAT_YUV_420_888 && y[3] == OUTPUT && l <= big && n <= small
                && same_shape(w, h, j[1], j[2]) && area(w, h) > area(yw, yh)) {
                yw = w;
                yh = h;
            }
        }
        if (yw) { jpeg_w = j[1]; jpeg_h = j[2]; frame_w = yw; frame_h = yh; }
    }
    ACameraMetadata_free(m);
    if (!frame_w) {
        jpeg_w = jw;
        jpeg_h = jh;
        frame_w = fw ? fw : sw;
        frame_h = fw ? fh : sh;
    }
    if (!frame_w) { LOGE("camera %s: no YUV output", c->id); return -1; }
    LOGI("camera %s: frames %dx%d, photos %dx%d", c->id, frame_w, frame_h, jpeg_w, jpeg_h);
    return 0;
}

/* a film's sizes: the largest up to 1920x1080 that is 16:9, or else of any shape, and the frames' of the same
   shape within 1280x720, as they are only to look at, and are converted without the GPU */
static int pick_film(const camera *c)
{
    ACameraMetadata *m = NULL;
    if (ACameraManager_getCameraCharacteristics(mgr, c->id, &m) != ACAMERA_OK) return -1;
    ACameraMetadata_const_entry e;
    film_w = film_h = frame_w = frame_h = jpeg_w = jpeg_h = 0;
    int any = ACameraMetadata_getConstEntry(m, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e) == ACAMERA_OK;
    for (int wide = 1; any && wide >= 0 && !film_w; wide--)
        for (uint32_t i = 0; i + 4 <= e.count; i += 4) {
            const int32_t *v = e.data.i32 + i;
            if (v[0] != AIMAGE_FORMAT_PRIVATE || v[3] != OUTPUT || v[1] > 1920 || v[2] > 1080 || (v[1] | v[2]) & 1 ||
                (wide && !same_shape(v[1], v[2], 16, 9)) || area(v[1], v[2]) <= area(film_w, film_h)) continue;
            int yw = 0, yh = 0;
            for (uint32_t k = 0; k + 4 <= e.count; k += 4) {
                const int32_t *y = e.data.i32 + k;
                if (y[0] == AIMAGE_FORMAT_YUV_420_888 && y[3] == OUTPUT && y[1] <= 1280 && y[2] <= 960 &&
                    same_shape(y[1], y[2], v[1], v[2]) && area(y[1], y[2]) > area(yw, yh)) { yw = y[1]; yh = y[2]; }
            }
            if (yw) { film_w = v[1]; film_h = v[2]; frame_w = yw; frame_h = yh; }
        }
    ACameraMetadata_free(m);
    if (!film_w) { LOGE("camera %s: no size for a film", c->id); return -1; }
    LOGI("camera %s: frames %dx%d, films %dx%d", c->id, frame_w, frame_h, film_w, film_h);
    return 0;
}

/* 30 frames a second, also in the dark, if the camera has that */
static void steady_rate(const camera *c, ACaptureRequest *r)
{
    ACameraMetadata *m = NULL;
    ACameraMetadata_const_entry e;
    int32_t want_fps[2] = { 30, 30 };
    if (ACameraManager_getCameraCharacteristics(mgr, c->id, &m) != ACAMERA_OK) return;
    if (ACameraMetadata_getConstEntry(m, ACAMERA_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, &e) == ACAMERA_OK)
        for (uint32_t i = 0; i + 2 <= e.count; i += 2)
            if (e.data.i32[i] == 30 && e.data.i32[i + 1] == 30)
                ACaptureRequest_setEntry_i32(r, ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, 2, want_fps);
    ACameraMetadata_free(m);
}

/* degrees clockwise to turn camera c's frames (and photos) upright on the screen: the sensor's
   own turn, less the screen's for a back camera; for a front one, which is then mirrored,
   plus it */
static int turn_for(const camera *c)
{
    int d = capk_rotation(app);
    if (d < 0) d = 0;
    return c->facing == CAPK_FACING_FRONT ? (c->orientation + d) % 360
                                         : (c->orientation - d + 360) % 360;
}

/* ------------------------------------------------------------------ other threads */

static void on_preview(void *ctx, AImageReader *r)
{
    (void)ctx;
    AImage *img = NULL;
    if (AImageReader_acquireLatestImage(r, &img) != AMEDIA_OK || !img) return;
    capk__yuv f;
    int32_t w = 0, h = 0, ys = 0, uvs = 0, step = 0;
    uint8_t *p[3];
    int len;
    int ok = AImage_getWidth(img, &w) == AMEDIA_OK && AImage_getHeight(img, &h) == AMEDIA_OK
             && w <= frame_w && h <= frame_h
             && AImage_getPlaneRowStride(img, 0, &ys) == AMEDIA_OK
             && AImage_getPlaneRowStride(img, 1, &uvs) == AMEDIA_OK
             && AImage_getPlanePixelStride(img, 1, &step) == AMEDIA_OK;
    for (int i = 0; ok && i < 3; i++) ok = AImage_getPlaneData(img, i, &p[i], &len) == AMEDIA_OK;
    if (ok) {
        f = (capk__yuv){ p[0], p[1], p[2], w, h, ys, uvs, step };
        capk__yuv_to_canvas(&f, GET(&turn), mirror, &buf[back]);
    }
    AImage_delete(img);
    if (!ok) return;
    int old = __atomic_exchange_n(&mid, back | FRESH, __ATOMIC_ACQ_REL);
    back = old & 3;
    if (!(old & FRESH)) signal_main(EV_FRAME);     /* else one is on its way already */
}

static void on_still(void *ctx, AImageReader *r)
{
    (void)ctx;
    AImage *img = NULL;
    if (AImageReader_acquireNextImage(r, &img) != AMEDIA_OK || !img) return;
    uint8_t *data;
    int len = 0;
    void *copy = NULL;
    if (AImage_getPlaneData(img, 0, &data, &len) == AMEDIA_OK && len > 0 && (copy = malloc(len)))
        memcpy(copy, data, len);
    AImage_delete(img);
    if (!copy) { signal_main(EV_PHOTO_FAILED); return; }
    photo_size = (size_t)len;
    PUT(&photo_data, copy);
    signal_main(EV_PHOTO);
}

static void on_still_failed(void *ctx, ACameraCaptureSession *s, ACaptureRequest *r,
                            ACameraCaptureFailure *f)
{
    (void)ctx; (void)s; (void)r;
    LOGE("camera: the photo failed (reason %d)", f ? f->reason : -1);
    if (!f || !f->wasImageCaptured) signal_main(EV_PHOTO_FAILED);   /* else the JPEG comes */
}

static void on_disconnected(void *ctx, ACameraDevice *d)
{
    (void)ctx; (void)d;
    PUT(&lost_error, ERROR_CAMERA_IN_USE);
    signal_main(EV_LOST);
}

static void on_error(void *ctx, ACameraDevice *d, int error)
{
    (void)ctx; (void)d;
    PUT(&lost_error, error);
    signal_main(EV_LOST);
}

static void on_session(void *ctx, ACameraCaptureSession *s) { (void)ctx; (void)s; }

static ACameraDevice_StateCallbacks device_cb = { NULL, on_disconnected, on_error };
static ACameraCaptureSession_stateCallbacks session_cb = { NULL, on_session, on_session,
                                                          on_session };
static ACameraCaptureSession_captureCallbacks still_cb = { NULL, NULL, NULL, NULL, on_still_failed,
                                                           NULL, NULL, NULL };
static AImageReader_ImageListener preview_listener = { NULL, on_preview };
static AImageReader_ImageListener still_listener = { NULL, on_still };

/* ------------------------------------------------------------------ main thread */

static void deliver_photo(const void *data, size_t size)
{
    capk_photo_fn *fn = photo_fn;
    photo_fn = NULL;
    if (fn) fn(app, photo_user, data, size);
}

/* everything the camera holds, in the order it lets go */
static void close_camera(void)
{
    if (film) film->ending();
    if (session) ACameraCaptureSession_close(session);
    session = NULL;
    if (dev) ACameraDevice_close(dev);         /* waits for its captures to end */
    dev = NULL;
    if (repeat_req) ACaptureRequest_free(repeat_req);
    if (still_req) ACaptureRequest_free(still_req);
    repeat_req = still_req = NULL;
    if (preview_target) ACameraOutputTarget_free(preview_target);
    if (still_target) ACameraOutputTarget_free(still_target);
    if (film_target) ACameraOutputTarget_free(film_target);
    preview_target = still_target = film_target = NULL;
    if (outputs) ACaptureSessionOutputContainer_free(outputs);
    outputs = NULL;
    if (preview_out) ACaptureSessionOutput_free(preview_out);
    if (still_out) ACaptureSessionOutput_free(still_out);
    if (film_out) ACaptureSessionOutput_free(film_out);
    preview_out = still_out = film_out = NULL;
    if (film) film->closed();
    if (preview) AImageReader_delete(preview);  /* waits for on_preview to return */
    if (still) AImageReader_delete(still);
    preview = still = NULL;
    /* a frame not taken (its byte read while closing) would stop the next ones' wake-ups */
    mid &= 3;
    free(__atomic_exchange_n(&photo_data, NULL, __ATOMIC_ACQ_REL));
    if (photo_fn) deliver_photo(NULL, 0);
}

static void free_buffers(void)
{
    for (int i = 0; i < 3; i++) {
        free(buf[i].px);
        memset(&buf[i], 0, sizeof buf[i]);
    }
    front = 0; back = 1; mid = 2; shown = 0;
    open_i = -1;
}

/* the session output and request target for a window */
static int add_window(ANativeWindow *win, ACaptureSessionOutput **out, ACameraOutputTarget **t)
{
    if (!win) return -1;
    if (ACaptureSessionOutput_create(win, out) != ACAMERA_OK) { *out = NULL; return -1; }
    if (ACaptureSessionOutputContainer_add(outputs, *out) != ACAMERA_OK) return -1;
    if (ACameraOutputTarget_create(win, t) != ACAMERA_OK) { *t = NULL; return -1; }
    return 0;
}

/* the reader for one stream, and those for its window */
static int add_output(int w, int h, int format, int images, AImageReader_ImageListener *l,
                      AImageReader **r, ACaptureSessionOutput **out, ACameraOutputTarget **t)
{
    ANativeWindow *win;
    if (AImageReader_new(w, h, format, images, r) != AMEDIA_OK) { *r = NULL; return -1; }
    if (AImageReader_setImageListener(*r, l) != AMEDIA_OK ||
        AImageReader_getWindow(*r, &win) != AMEDIA_OK) return -1;
    return add_window(win, out, t);
}

static const char *status_text(camera_status_t s)
{
    switch (s) {
    case ACAMERA_ERROR_CAMERA_IN_USE: return "in use";
    case ACAMERA_ERROR_MAX_CAMERA_IN_USE: return "too many cameras in use";
    case ACAMERA_ERROR_CAMERA_DISABLED: return "disabled";
    case ACAMERA_ERROR_PERMISSION_DENIED: return "permission denied";
    case ACAMERA_ERROR_CAMERA_DISCONNECTED: return "disconnected";
    default: return "an error";
    }
}

static int open_camera(void)
{
    const camera *c = &cams[want];
    if (open_i != want) {
        free_buffers();
        if (film ? pick_film(c) : pick_sizes(c, want_w, want_h)) { state = CAPK_CAMERA_FAILED; return -1; }
        for (int i = 0; i < 3; i++)
            if (!(buf[i].px = malloc((size_t)frame_w * frame_h * sizeof *buf[i].px))) {
                free_buffers();
                state = CAPK_CAMERA_FAILED;
                return -1;
            }
        open_i = want;
    }
    mirror = c->facing == CAPK_FACING_FRONT;
    PUT(&turn, turn_for(c));
    PUT(&lost_error, 0);
    shown_w = shown_h = 0;
    camera_status_t s = ACameraManager_openCamera(mgr, c->id, &device_cb, &dev);
    if (s != ACAMERA_OK) {
        dev = NULL;
        LOGE("camera %s: cannot open: %s (%d)", c->id, status_text(s), (int)s);
        state = s == ACAMERA_ERROR_CAMERA_IN_USE || s == ACAMERA_ERROR_MAX_CAMERA_IN_USE
                ? CAPK_CAMERA_BUSY : CAPK_CAMERA_FAILED;
        return -1;
    }
    const char *step = "outputs";
    if (ACaptureSessionOutputContainer_create(&outputs) != ACAMERA_OK) {
        outputs = NULL;
        goto fail;
    }
    if (add_output(frame_w, frame_h, AIMAGE_FORMAT_YUV_420_888, 3, &preview_listener, &preview,
                   &preview_out, &preview_target)) goto fail;
    if (film && add_window(film->window(film_w, film_h), &film_out, &film_target)) goto fail;
    if (jpeg_w && add_output(jpeg_w, jpeg_h, AIMAGE_FORMAT_JPEG, 2, &still_listener, &still,
                             &still_out, &still_target)) goto fail;
    step = "session";
    s = ACameraDevice_createCaptureSession(dev, outputs, &session_cb, &session);
    if (s != ACAMERA_OK) {
        session = NULL;
        goto fail;
    }
    step = "requests";
    if (ACameraDevice_createCaptureRequest(dev, film ? TEMPLATE_RECORD : TEMPLATE_PREVIEW, &repeat_req)
        != ACAMERA_OK) {
        repeat_req = NULL;
        goto fail;
    }
    if (film) steady_rate(c, repeat_req);
    if (ACaptureRequest_addTarget(repeat_req, preview_target) != ACAMERA_OK) goto fail;
    if (still_target) {
        if (ACameraDevice_createCaptureRequest(dev, TEMPLATE_STILL_CAPTURE, &still_req)
            != ACAMERA_OK) {
            still_req = NULL;
            goto fail;
        }
        uint8_t q = 95;
        if (ACaptureRequest_addTarget(still_req, still_target) != ACAMERA_OK ||
            ACaptureRequest_setEntry_u8(still_req, ACAMERA_JPEG_QUALITY, 1, &q) != ACAMERA_OK)
            goto fail;
    }
    step = "preview";
    if ((s = ACameraCaptureSession_setRepeatingRequest(session, NULL, 1, &repeat_req, NULL))
        != ACAMERA_OK) goto fail;
    state = CAPK_CAMERA_ON;
    LOGI("camera %s: open", c->id);
    return 0;
fail:
    LOGE("camera %s: %s failed: %s (%d)", c->id, step, status_text(s), (int)s);
    close_camera();
    state = CAPK_CAMERA_FAILED;
    return -1;
}

static void on_lifecycle(int is_resumed)
{
    resumed = is_resumed;
    if (want < 0) return;
    if (!resumed) {
        if (dev) { close_camera(); LOGI("camera %s: closed while paused", cams[want].id); }
        return;
    }
    /* back from the permission dialog, or from another app that had the camera */
    if (!dev && capk_permission(app, PERM, 0)) open_camera();
}

static int on_pipe(int fd, int events, void *data)
{
    (void)events; (void)data;
    char ev[32];
    ssize_t n;
    while ((n = read(fd, ev, sizeof ev)) > 0)
        for (ssize_t i = 0; i < n; i++) {
            if (ev[i] == EV_FRAME && preview) {
                if (GET(&mid) & FRESH) {
                    front = __atomic_exchange_n(&mid, front, __ATOMIC_ACQ_REL) & 3;
                    shown = 1;
                    if (buf[front].w != shown_w || buf[front].h != shown_h) {
                        shown_w = buf[front].w;
                        shown_h = buf[front].h;
                        LOGI("camera %s: frames %dx%d on the screen", cams[want].id, shown_w,
                             shown_h);
                    }
                    capk_redraw(app);
                }
                PUT(&turn, turn_for(&cams[want]));   /* for the next: the screen may turn */
            } else if (ev[i] == EV_PHOTO) {
                void *p = __atomic_exchange_n(&photo_data, NULL, __ATOMIC_ACQ_REL);
                if (p) { deliver_photo(p, photo_size); free(p); }
            } else if (ev[i] == EV_PHOTO_FAILED) {
                if (photo_fn && !GET(&photo_data)) deliver_photo(NULL, 0);
            } else if (ev[i] == EV_LOST && dev) {
                int e = GET(&lost_error);
                LOGE("camera %s: lost (%d)", cams[want].id, e);
                close_camera();
                state = e == ERROR_CAMERA_IN_USE || e == ERROR_MAX_CAMERAS_IN_USE
                        ? CAPK_CAMERA_BUSY : CAPK_CAMERA_FAILED;
                capk_redraw(app);
            }
        }
    return 1;
}

int capk_camera_start(capk_app *a, int i, int max_w, int max_h)
{
    app = a;
    capk_camera_stop(a);
    if (i < 0 || i >= capk_camera_count(a)) { state = CAPK_CAMERA_FAILED; return -1; }
    if (pipe_fd[0] < 0) {
        if (pipe(pipe_fd) != 0) { state = CAPK_CAMERA_FAILED; return -1; }
        for (int k = 0; k < 2; k++) {
            fcntl(pipe_fd[k], F_SETFL, fcntl(pipe_fd[k], F_GETFL) | O_NONBLOCK);
            fcntl(pipe_fd[k], F_SETFD, FD_CLOEXEC);
        }
        ALooper_addFd(ALooper_forThread(), pipe_fd[0], LOOPER_ID_CAMERA, ALOOPER_EVENT_INPUT,
                      on_pipe, NULL);
    }
    capk_on_lifecycle(on_lifecycle);
    resumed = a->resumed;
    want = i;
    want_w = max_w;
    want_h = max_h;
    if (!capk_permission(a, PERM, 1)) {
        LOGI("camera: waiting for the CAMERA permission");
        state = CAPK_CAMERA_WAITING;
        return 0;
    }
    state = CAPK_CAMERA_ON;
    if (!resumed) return 1;                     /* opens at the resume */
    return open_camera() == 0 ? 1 : -1;
}

int capk_camera_state(capk_app *a)
{
    (void)a;
    /* refused, or granted in the settings meanwhile */
    if (state == CAPK_CAMERA_WAITING && app && capk_permission(app, PERM, 0) && resumed &&
        !dev)
        open_camera();
    return state;
}

const capk_canvas *capk_camera_frame(capk_app *a)
{
    (void)a;
    return shown ? &buf[front] : NULL;
}

int capk_camera_photo(capk_app *a, capk_photo_fn *fn, void *user)
{
    (void)a;
    if (photo_fn || !session || !still_req) return -1;
    int32_t o = GET(&turn);
    if (ACaptureRequest_setEntry_i32(still_req, ACAMERA_JPEG_ORIENTATION, 1, &o) != ACAMERA_OK)
        return -1;
    photo_fn = fn;
    photo_user = user;
    camera_status_t s = ACameraCaptureSession_capture(session, &still_cb, 1, &still_req, NULL);
    if (s != ACAMERA_OK) {
        LOGE("camera: photo: %s (%d)", status_text(s), (int)s);
        photo_fn = NULL;
        return -1;
    }
    return 0;
}

void capk__camera_reopen(void)
{
    if (!dev) return;
    close_camera();
    if (resumed) open_camera();
}

void capk__camera_film(const capk__film_hooks *f)
{
    if (f == film) return;
    int on = dev != NULL;
    if (on) close_camera();
    film = f;
    if (want < 0) return;
    free_buffers();                             /* other sizes */
    if (on && resumed) open_camera();
}

int capk__camera_shoot(void)
{
    if (!session || !film_target || ACaptureRequest_addTarget(repeat_req, film_target) != ACAMERA_OK) return -1;
    return ACameraCaptureSession_setRepeatingRequest(session, NULL, 1, &repeat_req, NULL) == ACAMERA_OK ? 0 : -1;
}

int capk__camera_turn(void) { return want < 0 ? 0 : turn_for(&cams[want]); }

void capk_camera_stop(capk_app *a)
{
    (void)a;
    close_camera();
    free_buffers();
    want = -1;
    state = CAPK_CAMERA_OFF;
}
