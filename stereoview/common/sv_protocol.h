/* StereoView wire protocol, version 1.
 *
 * One TCP connection. The phone listens (default port 41750); the Mac connects, over USB through usbmuxd or over
 * plain TCP. Every message is a 12-byte header followed by `length` payload bytes. All integers and floats are
 * little-endian (both ends are Apple silicon / ARM). Unknown message types must be skipped (read `length` bytes).
 *
 *   header: u32 magic 'SVW1' (0x31575653), u16 version (1), u16 type, u32 length
 *
 * Phone -> Mac
 *   HELLO   once after connecting: the display and viewer the picture will be shown on (sv_hello).
 *   POSE    head pose at ~100 Hz (sv_pose_msg).
 *   SHOWN   a frame reached the screen: echoes its frame number and Mac timestamp (sv_shown_msg) -> latency.
 *   KEYREQ  no payload: the decoder lost sync, send a keyframe.
 * Mac -> phone
 *   CONFIG  before the first frame and before every keyframe: codec, size, layout, parameter sets (sv_config_msg + sets).
 *   FRAME   one encoded picture (sv_frame_msg + data). data = the encoder's sample in AVCC/HVCC form
 *           (NAL units each prefixed by a 4-byte big-endian length, as VideoToolbox produces and consumes them).
 *           It carries the head pose the frame was rendered with (pose_t_us echoes the phone's POSE timestamp, so the
 *           phone can compute motion-to-photon on its own clock, and later re-project: timewarp).
 *
 * Head pose convention: quaternion (x, y, z, w) rotating head coordinates into a world frame with
 * x right, y up, -z forward (OpenXR style); yaw 0 = the direction the head faced at the last recentre.
 * Timestamps are microseconds of the sender's own monotonic clock, except the echoed fields.
 */
#ifndef SV_PROTOCOL_H
#define SV_PROTOCOL_H
#include <stdint.h>

#define SV_MAGIC 0x31575653u /* "SVW1" */
#define SV_VERSION 1
#define SV_DEFAULT_PORT 41750

enum sv_msg_type {
    SV_MSG_HELLO = 1,
    SV_MSG_POSE = 2,
    SV_MSG_SHOWN = 3,
    SV_MSG_KEYREQ = 4,
    SV_MSG_CONFIG = 16,
    SV_MSG_FRAME = 17,
};

enum sv_layout { SV_LAYOUT_SBS = 0, SV_LAYOUT_MONO = 1 };
#define SV_CODEC_H264 0x31637661u /* 'avc1' */
#define SV_CODEC_HEVC 0x31637668u /* 'hvc1' */
#define SV_FRAME_KEY 1u

#pragma pack(push, 1)
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint32_t length;
} sv_header;

typedef struct {
    uint32_t screen_w_px, screen_h_px; /* landscape */
    float screen_w_m, screen_h_m;      /* physical size */
    float ipd_m;                       /* lens centre distance */
    float lens_screen_m;               /* screen to lens distance */
    float k1, k2;                      /* radial distortion coefficients (Cardboard style) */
    float fov_deg;                     /* horizontal field of view per eye the content should cover */
    uint32_t caps;                     /* bit 0: H.264, bit 1: HEVC */
    char name[32];                     /* device name, NUL padded */
} sv_hello;

typedef struct {
    uint64_t t_us;
    float q[4]; /* x y z w */
    uint32_t seq;
} sv_pose_msg;

typedef struct {
    uint32_t frame_no;
    uint64_t mac_t_us;  /* echoed from FRAME */
    uint32_t decode_us; /* receive -> decoded */
    uint32_t total_us;  /* receive -> on screen */
} sv_shown_msg;

typedef struct {
    uint32_t codec;  /* SV_CODEC_* */
    uint32_t width, height;
    uint32_t layout; /* sv_layout */
    uint32_t nsets;  /* then nsets x (u32 length + parameter set bytes): SPS, PPS (H.264) or VPS, SPS, PPS (HEVC) */
} sv_config_msg;

typedef struct {
    uint32_t frame_no;
    uint32_t flags;    /* SV_FRAME_KEY */
    uint64_t mac_t_us; /* when the Mac took the picture */
    uint64_t pose_t_us;/* phone timestamp of the pose used (0 = none) */
    float pose_q[4];
} sv_frame_msg; /* then the sample data up to the header's length */
#pragma pack(pop)

#endif
