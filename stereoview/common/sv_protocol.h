/* StereoView wire protocol, version 2 (version 1 is a subset: see "Compatibility").
 *
 * One TCP connection. The phone listens (default port 41750); the Mac connects, over USB through usbmuxd or over
 * Wi-Fi/TCP. Every message is a 12-byte header followed by `length` payload bytes. All integers and floats are
 * little-endian (both ends are Apple silicon / ARM). Unknown message types must be skipped (read `length` bytes).
 *
 *   header: u32 magic 'SVW1' (0x31575653), u16 version (2), u16 type, u32 length
 *
 * Phone -> Mac
 *   HELLO   after connecting (and after the handshake on a network link): the display and viewer the picture will be
 *           shown on: sv_hello, then (v2) sv_hello_ext. Sent again when the content mode or the drawing size changes.
 *   POSE    head pose at ~100 Hz (sv_pose_msg). Not sent in Screen mode.
 *   SHOWN   a frame reached the screen: echoes its frame number and Mac timestamp (sv_shown_msg) -> latency.
 *   KEYREQ  no payload: the decoder lost sync, send a keyframe.
 *   POINTER (v2) touch / pointer input (sv_pointer_msg). Only in Screen mode and only after the Mac's MODE said
 *           SV_MODEF_INPUT. Coordinates are relative to the picture (0..1, origin top left).
 *   KEY     (v2) a hardware keyboard key (sv_key_msg), same conditions as POINTER.
 * Mac -> phone
 *   MODE    (v2) what the stream is for (sv_mode_msg): the phone's "Auto" mode follows it. Sent after connecting and
 *           before each CONFIG. Without it (PES6, v1 senders) the phone uses the headset modes.
 *   CONFIG  before the first frame and before every keyframe: codec, size, layout, parameter sets (sv_config_msg + sets).
 *   FRAME   one encoded picture (sv_frame_msg + data). data = the encoder's sample in AVCC/HVCC form
 *           (NAL units each prefixed by a 4-byte big-endian length, as VideoToolbox produces and consumes them).
 *           It carries the head pose the frame was rendered with (pose_t_us echoes the phone's POSE timestamp, so the
 *           phone can compute motion-to-photon on its own clock, and later re-project: timewarp).
 *
 * Head pose convention: quaternion (x, y, z, w) rotating head coordinates into a world frame with
 * x right, y up, -z forward (OpenXR style); yaw 0 = the direction the head faced at the last recentre.
 * Timestamps are microseconds of the sender's own monotonic clock, except the echoed fields.
 *
 * Links. USB: usbmuxd tunnels the Mac's connection to the phone's port; on the phone it arrives from the loopback
 * address. Loopback links are trusted: plain messages, exactly as version 1. Wi-Fi: the phone advertises itself with
 * Bonjour as `_stereoview._tcp` (TXT: id = its 32-hex-digit device id, v = 2). On any link that is not loopback the phone
 * accepts nothing but the handshake below, and after it every message in both directions is wrapped in SEALED.
 * The Mac only connects over Wi-Fi to phones it has paired with (or, when asked to pair, to the one the user picked).
 *
 * Handshake (AUTH1..AUTH4, plain messages; ids are random 16-byte device ids, names NUL-padded UTF-8):
 *   Mac   -> AUTH1 {mac_id[16], mac_name[32], commit[32]}           commit = SHA256(mac_pub[32] || mac_nonce[16])
 *   phone -> AUTH2 {phone_id[16], phone_name[32], phone_pub[32], phone_nonce[16], u32 flags}  flags bit 0: the phone
 *                                                                    has a pairing key for mac_id
 *   Mac   -> AUTH3 {mac_pub[32], mac_nonce[16], u32 flags}          flags bit 0: paired mode (both have the key)
 *   X25519 ephemeral keys (fresh per connection). The phone checks the commitment. The commitment makes the Mac choose
 *   its key before seeing the phone's, so a man in the middle cannot search for keys that give matching codes.
 *   TH = SHA256(AUTH1 payload || AUTH2 payload || AUTH3 payload); DH = X25519(own private key, peer public key).
 *   IKM = DH (pairing) or DH || K (paired, K = the stored 32-byte pairing key); PRK = HMAC-SHA256(key = TH, IKM);
 *   OKM = HKDF-Expand-SHA256(PRK, info "SV2 keys", 196 bytes):
 *     [0,16) Mac->phone AES-128 key  [16,48) Mac->phone HMAC key  [48,64) phone->Mac AES key  [64,96) phone->Mac HMAC key
 *     [96,128) Mac confirm key  [128,160) phone confirm key  [160,192) new pairing key K  [192,196) u32 code
 *   Pairing (first time): both screens show the code (u32 % 1000000, six digits); the user checks they match and
 *   accepts on both devices. Paired: no question.
 *   Both  -> AUTH4 {u32 accept, proof[32]}    proof = HMAC-SHA256(own confirm key, TH). Each side checks the other's
 *   proof; in paired mode a wrong K fails here. After both AUTH4 accepted, a pairing stores K under the peer's id.
 * SEALED (after the handshake): payload = AES-128-CTR(inner message = header + payload) || tag[16], per direction
 *   keys and a message counter n (u64, from 0): CTR initial block = n (8 bytes LE) || 8 zero bytes (counter
 *   incremented big-endian), tag = HMAC-SHA256(HMAC key, n (8 bytes LE) || ciphertext) truncated to 16 bytes.
 *   A bad tag closes the connection.
 *
 * Compatibility. Receivers accept header versions 1 and 2 (the field says what the sender knows; message types are
 * additive). A v1 sender (PES6 built before v2) reads the first sv_hello part of HELLO and skips the new types; a v1
 * phone app skips MODE. Version-1 senders never do the handshake, so they work over USB only (as before).
 */
#ifndef SV_PROTOCOL_H
#define SV_PROTOCOL_H
#include <stdint.h>

#define SV_MAGIC 0x31575653u /* "SVW1" */
#define SV_VERSION 2
#define SV_DEFAULT_PORT 41750
#define SV_BONJOUR_TYPE "_stereoview._tcp"

enum sv_msg_type {
    SV_MSG_HELLO = 1,
    SV_MSG_POSE = 2,
    SV_MSG_SHOWN = 3,
    SV_MSG_KEYREQ = 4,
    SV_MSG_POINTER = 5, /* v2 */
    SV_MSG_KEY = 6,     /* v2 */
    SV_MSG_CONFIG = 16,
    SV_MSG_FRAME = 17,
    SV_MSG_MODE = 18, /* v2 */
    SV_MSG_AUTH1 = 32, /* v2, network links */
    SV_MSG_AUTH2 = 33,
    SV_MSG_AUTH3 = 34,
    SV_MSG_AUTH4 = 35,
    SV_MSG_SEALED = 36,
};

enum sv_layout { SV_LAYOUT_SBS = 0, SV_LAYOUT_MONO = 1 };
#define SV_CODEC_H264 0x31637661u /* 'avc1' */
#define SV_CODEC_HEVC 0x31637668u /* 'hvc1' */
#define SV_FRAME_KEY 1u

/* content modes (sv_mode_msg.mode, sv_hello_ext.mode) */
enum sv_mode {
    SV_MODE_AUTO = 0,           /* hello: follow the Mac; MODE: not specified (headset) */
    SV_MODE_HEADSET_STEREO = 1, /* phone in a viewer, lens correction, side by side = 3D, mono = a screen in space */
    SV_MODE_HEADSET_SCREEN = 2, /* phone in a viewer, the picture as a flat screen fixed in space */
    SV_MODE_SCREEN = 3,         /* plain full screen, aspect fit, no lenses (tablet / phone as a monitor) */
};
#define SV_MODEF_INPUT 1u /* MODE flags: the Mac accepts POINTER / KEY */

#define SV_HELLOF_TOUCH 1u    /* the device has a touch screen */
#define SV_HELLOF_KEYBOARD 2u /* a hardware keyboard is attached */
#define SV_HELLOF_NETWORK 4u  /* this link is Wi-Fi (sealed) */

enum sv_pointer_kind { SV_PTR_MOVE = 0, SV_PTR_DOWN = 1, SV_PTR_DRAG = 2, SV_PTR_UP = 3, SV_PTR_SCROLL = 4 };
#define SV_KEYMOD_SHIFT 1u
#define SV_KEYMOD_CTRL 2u
#define SV_KEYMOD_ALT 4u
#define SV_KEYMOD_CMD 8u
#define SV_KEYMOD_CAPS 16u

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

typedef struct { /* v2: follows sv_hello in HELLO */
    uint32_t mode;                 /* SV_MODE_* chosen on the device (SV_MODE_AUTO: follows the Mac's MODE) */
    uint32_t view_w_px, view_h_px; /* the drawing area as the device is held now (portrait or landscape) */
    float scale;                   /* pixels per point (2, 3): the Mac makes a HiDPI display when >= 2 */
    uint32_t flags;                /* SV_HELLOF_* */
    float refresh_hz;              /* the screen's maximum refresh rate */
    uint8_t device_id[16];
} sv_hello_ext;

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

typedef struct {
    uint32_t mode;  /* SV_MODE_* */
    uint32_t flags; /* SV_MODEF_* */
} sv_mode_msg;

typedef struct {
    uint32_t kind;      /* sv_pointer_kind. A tap is DOWN + UP; a drag DOWN, DRAG..., UP; hover (iPad pointer) MOVE */
    uint32_t button;    /* 0 primary, 1 secondary (two-finger tap / long press) */
    float x, y;         /* position in the picture, 0..1 from the top left */
    float dx, dy;       /* SCROLL: the fingers' movement in picture pixels (+ = right / down; content follows fingers) */
    uint32_t modifiers; /* SV_KEYMOD_* held on a hardware keyboard */
} sv_pointer_msg;

typedef struct {
    uint32_t usage;     /* USB HID usage, keyboard page (0x07): 4 = A ... */
    uint32_t down;      /* 1 pressed, 0 released */
    uint32_t modifiers; /* SV_KEYMOD_* after this event */
} sv_key_msg;
#pragma pack(pop)

#endif
