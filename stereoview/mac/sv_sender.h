/* StereoView sender (macOS): encode pictures with VideoToolbox and stream them to the StereoView iPhone app,
 * read back the head pose. C API, thread-safe; all network work happens on background threads.
 *
 *   sv_ctx *sv = sv_open(NULL);                    // defaults + environment (SV_HOST, SV_PORT, SV_BITRATE ...)
 *   sv_send_frame_bgra(sv, px, w, h, stride, &pose); // from the render loop; drops the frame if the link is busy
 *   sv_pose p; if (sv_get_head_pose(sv, &p)) ...   // latest head pose from the phone
 *   sv_close(sv);
 */
#ifndef SV_SENDER_H
#define SV_SENDER_H
#include <stddef.h>
#include <stdint.h>
#include "../common/sv_protocol.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct sv_ctx sv_ctx;

typedef struct {
    float q[4];    /* x y z w, convention of sv_protocol.h */
    uint64_t t_us; /* phone clock */
} sv_pose;

typedef struct {
    const char *host;  /* NULL: USB (usbmuxd) only; else also try this host over TCP (e.g. "127.0.0.1"). env SV_HOST */
    int port;          /* phone's port, default SV_DEFAULT_PORT. env SV_PORT */
    int bitrate_kbps;  /* default 20000. env SV_BITRATE */
    int fps;           /* expected frame rate, default 60. env SV_FPS */
    int keyframe_s;    /* seconds between keyframes, default 2 */
    int hevc;          /* 0 H.264 (lowest latency rate control), 1 HEVC. env SV_HEVC */
    int layout;        /* SV_LAYOUT_SBS (default) or SV_LAYOUT_MONO */
    int verbose;       /* log connects and stats every 5 s to stderr. env SV_VERBOSE */
} sv_config;

typedef struct {
    uint64_t frames_in, frames_sent, frames_dropped, frames_shown;
    double encode_ms_avg;   /* submit -> encoded */
    double e2e_ms_avg;      /* sv_send_frame -> on the phone's screen (Mac clock, via SHOWN; includes the way back) */
    double e2e_ms_max;
    double phone_decode_ms_avg;
    int connected;
} sv_stats;

sv_ctx *sv_open(const sv_config *cfg);
void sv_close(sv_ctx *s);
int sv_connected(sv_ctx *s);
/* Copies the picture and encodes it asynchronously. Returns 1 queued, 0 dropped (not connected or link busy). */
int sv_send_frame_bgra(sv_ctx *s, const void *bgra, int width, int height, size_t stride, const sv_pose *pose);
/* Same with a CVPixelBufferRef (BGRA or 420 biplanar), retained while encoding. */
int sv_send_frame_pixbuf(sv_ctx *s, void *cvpixelbuffer, const sv_pose *pose);
/* The layout of the pictures sent from now on (SV_LAYOUT_SBS / SV_LAYOUT_MONO); a change starts with a keyframe. */
void sv_set_layout(sv_ctx *s, int layout);
/* Latest head pose; returns 0 if none was received on the current connection. */
int sv_get_head_pose(sv_ctx *s, sv_pose *out);
/* The phone's HELLO; returns 0 before it arrived. */
int sv_get_hello(sv_ctx *s, sv_hello *out);
void sv_get_stats(sv_ctx *s, sv_stats *out);
/* Helper: yaw (positive = head turned left) and pitch (positive = up) in radians from a pose. */
void sv_pose_yaw_pitch(const sv_pose *p, float *yaw, float *pitch);
uint64_t sv_now_us(void);

#ifdef __cplusplus
}
#endif
#endif
