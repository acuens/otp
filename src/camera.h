/* The back camera through the NDK's Camera2 API, and a thread that looks
 * for a QR code in every frame it can keep up with. */
#ifndef CAMERA_H
#define CAMERA_H

#include <stddef.h>
#include <stdint.h>

/* Starts the camera. wake_fd (an eventfd) is written to on every new
 * frame and result, from other threads. Returns 0, or -1 if there is no
 * camera that can be used. */
int cam_start(int wake_fd);
/* Stops the camera and the decoder, and wipes the frames. */
void cam_stop(void);
int cam_running(void);
/* The camera was taken away or reported an error since cam_start. */
int cam_failed(void);
int cam_has_torch(void);
int cam_torch(void);
void cam_set_torch(int on);

typedef struct {
    const uint8_t *y, *u, *v; /* planes: y is w x h, u and v (w/2) x (h/2) */
    int w, h;
    int rotation; /* clockwise degrees that turn the frame upright */
} cam_frame;

/* The latest frame, held still until cam_frame_unlock. Returns 0 (and
 * holds nothing) if there is none yet. */
int cam_frame_lock(cam_frame *f);
void cam_frame_unlock(void);

/* The text of a QR code found since the last call, copied out once.
 * Returns its length, or 0. The decoder pauses until it is taken. */
int cam_take_result(char *out, size_t cap);

#endif
