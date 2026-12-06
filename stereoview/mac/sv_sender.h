/* StereoView sender (macOS): encode pictures with VideoToolbox and stream them to the StereoView iPhone/iPad app,
 * read back the head pose and (v2) touch / keyboard input. C API, thread-safe; all network work happens on background
 * threads. Links: USB (usbmuxd), SV_HOST over TCP, and optionally Wi-Fi through a transport (sv_wifi.h).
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

struct sv_transport;

typedef struct {
    const char *host;  /* NULL: USB (usbmuxd) only; else also try this host over TCP (e.g. "127.0.0.1"). env SV_HOST */
    int port;          /* phone's port, default SV_DEFAULT_PORT. env SV_PORT */
    int bitrate_kbps;  /* default 20000. env SV_BITRATE */
    int fps;           /* expected frame rate, default 60. env SV_FPS */
    int keyframe_s;    /* seconds between keyframes, default 2 */
    int hevc;          /* 0 H.264 (lowest latency rate control), 1 HEVC. env SV_HEVC */
    int layout;        /* SV_LAYOUT_SBS (default) or SV_LAYOUT_MONO */
    int verbose;       /* log connects and stats every 5 s to stderr. env SV_VERBOSE */
    /* v2 (zero = off) */
    void (*on_message)(void *user, uint16_t type, const void *payload, uint32_t len); /* POINTER, KEY and unknown types,
                          called on the connection thread (plain payload, also on sealed links) */
    void *user;
    const struct sv_transport *transport; /* an extra link tried after USB and host: sv_wifi_transport() */
    int no_usb;        /* 1: do not look for USB devices. env SV_NO_USB */
} sv_config;

/* An extra link (Wi-Fi). connect returns a connected, authenticated socket or -1, and sets *link to the
 * connection's state (sealing), or NULL for a plain link. */
typedef struct sv_transport {
    void *ctx;
    int (*connect)(void *ctx, int port, void **link, char *how, size_t howlen);
    int (*send)(void *link, int fd, const void *msg, size_t len); /* one whole message (header + payload); 0 ok */
    long (*open)(void *link, uint8_t *payload, size_t len);       /* a SEALED payload -> the inner message, in place */
    void (*close)(void *link);
} sv_transport;

typedef struct {
    uint64_t frames_in, frames_sent, frames_dropped, frames_shown;
    double encode_ms_avg;   /* submit -> encoded */
    double e2e_ms_avg;      /* sv_send_frame -> on the phone's screen (Mac clock, via SHOWN; includes the way back) */
    double e2e_ms_max;
    double phone_decode_ms_avg;
    int connected;
    char link[64]; /* "USB", the host, or the Wi-Fi device ("" when not connected) */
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
/* v2: the HELLO with its extension; returns 0 none yet, 1 a v1 HELLO (ext zeroed), 2 with the extension.
 * *seq (optional) counts the HELLOs received (the phone resends it when its mode or drawing size changes). */
int sv_get_hello2(sv_ctx *s, sv_hello *out, sv_hello_ext *ext, uint32_t *seq);
/* v2: announce what the stream is for (SV_MODE_*, SV_MODEF_*): sent now and on every connection, before each CONFIG. */
void sv_set_mode(sv_ctx *s, uint32_t mode, uint32_t flags);
/* v2: 1 if connected and the link waits for a keyframe (new connection, decoder error): a sender that only sends
 * pictures when they change should send its last picture again. */
int sv_wants_frame(sv_ctx *s);
/* v2: any message to the phone (e.g. a future type); 0 sent. */
int sv_send_message(sv_ctx *s, uint16_t type, const void *payload, uint32_t len);
void sv_get_stats(sv_ctx *s, sv_stats *out);
/* Helper: yaw (positive = head turned left) and pitch (positive = up) in radians from a pose. */
void sv_pose_yaw_pitch(const sv_pose *p, float *yaw, float *pitch);
uint64_t sv_now_us(void);

#ifdef __cplusplus
}
#endif
#endif
