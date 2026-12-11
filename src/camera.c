/* Three threads meet here. The image reader's own thread copies each
 * frame into C.frame; the decoder thread copies the luma out of it and
 * runs qr_decode on that; the main thread draws the preview from it and
 * picks up results. C.lock guards the frame, the counters and the result. */
#include "camera.h"

#include <android/log.h>
#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <camera/NdkCaptureRequest.h>
#include <media/NdkImageReader.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "qr.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "otp", __VA_ARGS__)

static struct {
    ACameraManager *mgr;
    ACameraDevice *dev;
    AImageReader *reader;
    ACaptureSessionOutputContainer *outs;
    ACaptureSessionOutput *out;
    ACameraOutputTarget *target;
    ACaptureRequest *req;
    ACameraCaptureSession *sess;
    int running, w, h, rotation, has_torch, torch;
    uint8_t af;
    volatile int failed;
    int wake_fd;

    pthread_mutex_t lock;
    pthread_cond_t cond;
    pthread_t thread;
    int thread_on, stop;
    uint8_t *frame; /* y, then u, then v */
    unsigned seq;   /* frames received */
    uint8_t *work;  /* the decoder's copy of y */
    char result[4096];
    int result_len;
} C = {.lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER, .wake_fd = -1};

static void wake(void)
{
    uint64_t one = 1;
    if (C.wake_fd >= 0 && write(C.wake_fd, &one, sizeof one) < 0) { /* full: a wake is pending anyway */ }
}

static void on_disconnected(void *ctx, ACameraDevice *d)
{
    (void)ctx; (void)d;
    C.failed = 1;
    wake();
}

static void on_error(void *ctx, ACameraDevice *d, int err)
{
    (void)ctx; (void)d;
    LOGI("camera error %d", err);
    C.failed = 1;
    wake();
}

static void on_session(void *ctx, ACameraCaptureSession *s) { (void)ctx; (void)s; }

static ACameraDevice_StateCallbacks dev_cb = {NULL, on_disconnected, on_error};
static ACameraCaptureSession_stateCallbacks sess_cb = {NULL, on_session, on_session, on_session};

/* The reader's thread: copy the newest frame and let the others know. */
static void on_image(void *ctx, AImageReader *r)
{
    AImage *img = NULL;
    uint8_t *pl[3];
    int len[3], i, x, y;
    int32_t rs[3], ps[3], iw = 0, ih = 0;
    (void)ctx;
    if (AImageReader_acquireLatestImage(r, &img) != AMEDIA_OK || !img) return;
    for (i = 0; i < 3; i++)
        if (AImage_getPlaneData(img, i, &pl[i], &len[i]) != AMEDIA_OK ||
            AImage_getPlaneRowStride(img, i, &rs[i]) != AMEDIA_OK ||
            AImage_getPlanePixelStride(img, i, &ps[i]) != AMEDIA_OK) {
            AImage_delete(img);
            return;
        }
    AImage_getWidth(img, &iw);
    AImage_getHeight(img, &ih);
    pthread_mutex_lock(&C.lock);
    if (C.frame && !C.stop && iw == C.w && ih == C.h) {
        int w = C.w, h = C.h, cw = w / 2, ch = h / 2;
        uint8_t *u = C.frame + (size_t)w * h, *v = u + (size_t)cw * ch;
        if ((int64_t)(h - 1) * rs[0] + w <= len[0] &&
            (int64_t)(ch - 1) * rs[1] + (int64_t)(cw - 1) * ps[1] < len[1] &&
            (int64_t)(ch - 1) * rs[2] + (int64_t)(cw - 1) * ps[2] < len[2]) {
            for (y = 0; y < h; y++) memcpy(C.frame + (size_t)y * w, pl[0] + (size_t)y * rs[0], (size_t)w);
            for (y = 0; y < ch; y++)
                for (x = 0; x < cw; x++) {
                    u[y * cw + x] = pl[1][y * rs[1] + x * ps[1]];
                    v[y * cw + x] = pl[2][y * rs[2] + x * ps[2]];
                }
            C.seq++;
            pthread_cond_broadcast(&C.cond);
        }
    }
    pthread_mutex_unlock(&C.lock);
    AImage_delete(img);
    wake();
}

static AImageReader_ImageListener listener = {NULL, on_image};

/* The decoder's thread: newest frame first, frames it missed are skipped. */
static void *decoder(void *arg)
{
    static char buf[4096];
    unsigned seen = 0;
    (void)arg;
    pthread_mutex_lock(&C.lock);
    while (!C.stop) {
        int n, w = C.w, h = C.h;
        if (C.seq == seen || C.result_len) {
            pthread_cond_wait(&C.cond, &C.lock);
            continue;
        }
        seen = C.seq;
        memcpy(C.work, C.frame, (size_t)w * h);
        pthread_mutex_unlock(&C.lock);
        n = qr_decode(C.work, w, h, w, buf, sizeof buf);
        pthread_mutex_lock(&C.lock);
        if (n > 0 && !C.stop && !C.result_len) {
            memcpy(C.result, buf, (size_t)n + 1);
            C.result_len = n;
            wake();
        }
        memset(buf, 0, sizeof buf);
    }
    pthread_mutex_unlock(&C.lock);
    return NULL;
}

/* The back camera's id, or failing that the first one's. */
static int pick_camera(char *id, size_t cap)
{
    ACameraIdList *ids = NULL;
    int i, best = -1;
    if (ACameraManager_getCameraIdList(C.mgr, &ids) != ACAMERA_OK || !ids) return -1;
    for (i = 0; i < ids->numCameras; i++) {
        ACameraMetadata *meta = NULL;
        ACameraMetadata_const_entry e;
        int back;
        if (ACameraManager_getCameraCharacteristics(C.mgr, ids->cameraIds[i], &meta) != ACAMERA_OK) continue;
        back = ACameraMetadata_getConstEntry(meta, ACAMERA_LENS_FACING, &e) == ACAMERA_OK && e.count &&
               e.data.u8[0] == ACAMERA_LENS_FACING_BACK;
        ACameraMetadata_free(meta);
        if (best < 0 || back) best = i;
        if (back) break;
    }
    if (best >= 0) {
        strncpy(id, ids->cameraIds[best], cap - 1);
        id[cap - 1] = 0;
    }
    ACameraManager_deleteCameraIdList(ids);
    return best;
}

/* Frame size, orientation, focus mode and torch from the characteristics.
 * The size is the largest YUV output up to 1280 x 960: enough pixels for
 * dense codes, few enough to decode many frames a second. */
static int read_characteristics(const char *id)
{
    ACameraMetadata *meta = NULL;
    ACameraMetadata_const_entry e;
    uint32_t i;
    int bw = 0, bh = 0, smallest = 0;
    if (ACameraManager_getCameraCharacteristics(C.mgr, id, &meta) != ACAMERA_OK) return -1;
    C.rotation = 0;
    if (ACameraMetadata_getConstEntry(meta, ACAMERA_SENSOR_ORIENTATION, &e) == ACAMERA_OK && e.count)
        C.rotation = ((e.data.i32[0] % 360) + 360) % 360 / 90 * 90;
    if (ACameraMetadata_getConstEntry(meta, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e) == ACAMERA_OK)
        for (i = 0; i + 3 < e.count; i += 4) {
            int32_t fmt = e.data.i32[i], w = e.data.i32[i + 1], h = e.data.i32[i + 2], input = e.data.i32[i + 3];
            if (fmt != AIMAGE_FORMAT_YUV_420_888 || input || w < 320 || h < 240 || (w & 1) || (h & 1)) continue;
            if ((int64_t)w * h <= 1280 * 960) {
                if ((int64_t)w * h > (int64_t)bw * bh) { bw = w; bh = h; }
            } else if (!bw && (!smallest || (int64_t)w * h < (int64_t)C.w * C.h)) {
                C.w = w; C.h = h; smallest = 1;
            }
        }
    if (bw) { C.w = bw; C.h = bh; }
    C.af = ACAMERA_CONTROL_AF_MODE_OFF;
    if (ACameraMetadata_getConstEntry(meta, ACAMERA_CONTROL_AF_AVAILABLE_MODES, &e) == ACAMERA_OK)
        for (i = 0; i < e.count; i++) {
            uint8_t m = e.data.u8[i];
            if (m == ACAMERA_CONTROL_AF_MODE_CONTINUOUS_PICTURE) C.af = m;
            else if (m == ACAMERA_CONTROL_AF_MODE_CONTINUOUS_VIDEO && C.af != ACAMERA_CONTROL_AF_MODE_CONTINUOUS_PICTURE) C.af = m;
        }
    C.has_torch = ACameraMetadata_getConstEntry(meta, ACAMERA_FLASH_INFO_AVAILABLE, &e) == ACAMERA_OK && e.count &&
                  e.data.u8[0] == ACAMERA_FLASH_INFO_AVAILABLE_TRUE;
    ACameraMetadata_free(meta);
    LOGI("camera %s: %dx%d, rotation %d, af %d, torch %d", id, C.w, C.h, C.rotation, C.af, C.has_torch);
    return C.w > 0 && C.h > 0 ? 0 : -1;
}

static void apply_settings(void)
{
    uint8_t mode = ACAMERA_CONTROL_MODE_AUTO, ae = ACAMERA_CONTROL_AE_MODE_ON;
    uint8_t flash = C.torch ? ACAMERA_FLASH_MODE_TORCH : ACAMERA_FLASH_MODE_OFF;
    ACaptureRequest_setEntry_u8(C.req, ACAMERA_CONTROL_MODE, 1, &mode);
    ACaptureRequest_setEntry_u8(C.req, ACAMERA_CONTROL_AF_MODE, 1, &C.af);
    ACaptureRequest_setEntry_u8(C.req, ACAMERA_CONTROL_AE_MODE, 1, &ae);
    if (C.has_torch) ACaptureRequest_setEntry_u8(C.req, ACAMERA_FLASH_MODE, 1, &flash);
}

int cam_start(int wake_fd)
{
    char id[64];
    ANativeWindow *win = NULL;
    size_t fsize;
    if (C.running) return 0;
    memset(id, 0, sizeof id);
    C.wake_fd = wake_fd;
    C.failed = 0;
    C.stop = 0;
    C.seq = 0;
    C.result_len = 0;
    C.torch = 0;
    C.w = C.h = 0;
    if (!(C.mgr = ACameraManager_create())) return -1;
    if (pick_camera(id, sizeof id) < 0 || read_characteristics(id) < 0) goto fail;
    fsize = (size_t)C.w * C.h + 2 * (size_t)(C.w / 2) * (C.h / 2);
    pthread_mutex_lock(&C.lock);
    C.frame = calloc(fsize, 1);
    C.work = malloc((size_t)C.w * C.h);
    pthread_mutex_unlock(&C.lock);
    if (!C.frame || !C.work) goto fail;

    if (ACameraManager_openCamera(C.mgr, id, &dev_cb, &C.dev) != ACAMERA_OK) goto fail;
    if (AImageReader_new(C.w, C.h, AIMAGE_FORMAT_YUV_420_888, 3, &C.reader) != AMEDIA_OK) goto fail;
    if (AImageReader_setImageListener(C.reader, &listener) != AMEDIA_OK) goto fail;
    if (AImageReader_getWindow(C.reader, &win) != AMEDIA_OK || !win) goto fail;
    if (ACaptureSessionOutputContainer_create(&C.outs) != ACAMERA_OK) goto fail;
    if (ACaptureSessionOutput_create(win, &C.out) != ACAMERA_OK) goto fail;
    if (ACaptureSessionOutputContainer_add(C.outs, C.out) != ACAMERA_OK) goto fail;
    if (ACameraOutputTarget_create(win, &C.target) != ACAMERA_OK) goto fail;
    if (ACameraDevice_createCaptureRequest(C.dev, TEMPLATE_PREVIEW, &C.req) != ACAMERA_OK) goto fail;
    if (ACaptureRequest_addTarget(C.req, C.target) != ACAMERA_OK) goto fail;
    apply_settings();
    if (ACameraDevice_createCaptureSession(C.dev, C.outs, &sess_cb, &C.sess) != ACAMERA_OK) goto fail;
    if (pthread_create(&C.thread, NULL, decoder, NULL) != 0) goto fail;
    C.thread_on = 1;
    if (ACameraCaptureSession_setRepeatingRequest(C.sess, NULL, 1, &C.req, NULL) != ACAMERA_OK) goto fail;
    C.running = 1;
    return 0;
fail:
    LOGI("camera could not start");
    cam_stop();
    return -1;
}

void cam_stop(void)
{
    pthread_mutex_lock(&C.lock);
    C.stop = 1;
    pthread_cond_broadcast(&C.cond);
    pthread_mutex_unlock(&C.lock);
    if (C.sess) {
        ACameraCaptureSession_stopRepeating(C.sess);
        ACameraCaptureSession_close(C.sess);
        C.sess = NULL;
    }
    if (C.dev) {
        ACameraDevice_close(C.dev);
        C.dev = NULL;
    }
    if (C.req) {
        ACaptureRequest_free(C.req);
        C.req = NULL;
    }
    if (C.target) {
        ACameraOutputTarget_free(C.target);
        C.target = NULL;
    }
    if (C.outs) {
        if (C.out) ACaptureSessionOutputContainer_remove(C.outs, C.out);
        ACaptureSessionOutputContainer_free(C.outs);
        C.outs = NULL;
    }
    if (C.out) {
        ACaptureSessionOutput_free(C.out);
        C.out = NULL;
    }
    if (C.reader) { /* returns once its listener thread has stopped */
        AImageReader_delete(C.reader);
        C.reader = NULL;
    }
    if (C.thread_on) {
        pthread_join(C.thread, NULL);
        C.thread_on = 0;
    }
    if (C.mgr) {
        ACameraManager_delete(C.mgr);
        C.mgr = NULL;
    }
    pthread_mutex_lock(&C.lock);
    if (C.frame) memset(C.frame, 0, (size_t)C.w * C.h + 2 * (size_t)(C.w / 2) * (C.h / 2));
    if (C.work) memset(C.work, 0, (size_t)C.w * C.h);
    free(C.frame);
    free(C.work);
    C.frame = C.work = NULL;
    memset(C.result, 0, sizeof C.result);
    C.result_len = 0;
    C.seq = 0;
    pthread_mutex_unlock(&C.lock);
    C.running = 0;
    C.torch = 0;
}

int cam_running(void) { return C.running; }
int cam_failed(void) { return C.failed; }
int cam_has_torch(void) { return C.running && C.has_torch; }
int cam_torch(void) { return C.torch; }

void cam_set_torch(int on)
{
    if (!C.running || !C.has_torch || !C.req || !C.sess) return;
    C.torch = on ? 1 : 0;
    apply_settings();
    ACameraCaptureSession_setRepeatingRequest(C.sess, NULL, 1, &C.req, NULL);
}

int cam_frame_lock(cam_frame *f)
{
    pthread_mutex_lock(&C.lock);
    if (!C.frame || !C.seq) {
        pthread_mutex_unlock(&C.lock);
        return 0;
    }
    f->w = C.w;
    f->h = C.h;
    f->rotation = C.rotation;
    f->y = C.frame;
    f->u = C.frame + (size_t)C.w * C.h;
    f->v = f->u + (size_t)(C.w / 2) * (C.h / 2);
    return 1;
}

void cam_frame_unlock(void) { pthread_mutex_unlock(&C.lock); }

int cam_take_result(char *out, size_t cap)
{
    int n = 0;
    pthread_mutex_lock(&C.lock);
    if (C.result_len && (size_t)C.result_len < cap) {
        memcpy(out, C.result, (size_t)C.result_len + 1);
        n = C.result_len;
    }
    memset(C.result, 0, sizeof C.result);
    C.result_len = 0;
    pthread_cond_broadcast(&C.cond);
    pthread_mutex_unlock(&C.lock);
    return n;
}
