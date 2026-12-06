// StereoView test tool (macOS).
//   sv_test send [--host H] [--port P] [--seconds S] [--size WxH] [--fps F] [--mono]
//       streams a synthetic side-by-side test pattern through the sender library (USB first, then --host) and prints
//       the encode time and the end-to-end latency reported by the phone.
//   sv_test recv [--port P] [--seconds S] [--png out.png] [--png-at N] [--png-every N] [--yaw DEG] [--pitch DEG]
//       [--pair-at N --yaw2 DEG]  (head turn test: picture at frame N, head to yaw2, picture at N+8)
//       a fake phone: listens, sends HELLO and a fixed head pose at 100 Hz, decodes the frames with VideoToolbox,
//       answers SHOWN, writes decoded frame N as a PNG (for checking a sender without an iPhone).
//       v2: [--screen WxH@S] sends a v2 HELLO for Screen mode (drawing area W x H px, S px per point), no pose;
//       [--input X,Y] (needs the sender's MODE with SV_MODEF_INPUT) sends, from picture 60 on: a tap at X,Y (0..1),
//       a double tap there at 100, a drag of 10% to the right at 140, a scroll of 100 px down at 180, key 'a' at 220.
#include "sv_sender.h"
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreMedia/CoreMedia.h>
#include <ImageIO/ImageIO.h>
#include <VideoToolbox/VideoToolbox.h>
#include <math.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static const char *arg_s(int argc, char **argv, const char *k, const char *def)
{
    for (int i = 2; i + 1 < argc; ++i)
        if (!strcmp(argv[i], k))
            return argv[i + 1];
    return def;
}
static int has(int argc, char **argv, const char *k)
{
    for (int i = 2; i < argc; ++i)
        if (!strcmp(argv[i], k))
            return 1;
    return 0;
}

// ---- send ------------------------------------------------------------------------------------------------------------
static void pattern(uint8_t *px, int w, int h, int n, int mono)
{
    const int eyes = mono ? 1 : 2, ew = w / eyes;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            const int e = x / ew, ex = x % ew;
            uint8_t *p = px + ((size_t)y * w + x) * 4;
            int r = 30, g = 30, b = 40;
            if (ex % 64 == 0 || y % 64 == 0)
                r = g = b = 90; // grid
            const float cx = ex - ew * 0.5f + (e == 0 ? -40.0f : 40.0f), cy = y - h * 0.5f; // a disc in front: crossed disparity (left image shifted right); the grid is identical in both eyes = at infinity in a headset
            if (cx * cx + cy * cy < (h * 0.12f) * (h * 0.12f))
                r = 230, g = 200, b = 40;
            { // moving bar that also swings in depth: disparity 0 (at infinity) .. 80 px crossed (near), period 4 s
                const float d = 40.0f * (1.0f - cosf((float)n * 6.2831853f / 240.0f));
                const float bx = (float)((n * 4) % ew) + (e == 0 ? d * 0.5f : -d * 0.5f);
                if (fabsf((float)ex - bx) < 6.0f && y > h / 6)
                    r = 240, g = 60, b = 60;
            }
            if (y < h / 12 && ex < ew / 6)
                (e == 0 ? (b = 255) : (g = 255)); // eye marker: blue left, green right
            p[0] = (uint8_t)b, p[1] = (uint8_t)g, p[2] = (uint8_t)r, p[3] = 255;
        }
}

static int cmd_send(int argc, char **argv)
{
    int w = 1920, h = 1080;
    sscanf(arg_s(argc, argv, "--size", "1920x1080"), "%dx%d", &w, &h);
    const int fps = atoi(arg_s(argc, argv, "--fps", "60")), secs = atoi(arg_s(argc, argv, "--seconds", "20"));
    const int mono = has(argc, argv, "--mono");
    sv_config c = {0};
    c.host = arg_s(argc, argv, "--host", "127.0.0.1");
    c.port = atoi(arg_s(argc, argv, "--port", "0"));
    c.fps = fps;
    c.layout = mono ? SV_LAYOUT_MONO : SV_LAYOUT_SBS;
    c.verbose = 1;
    sv_ctx *s = sv_open(&c);
    uint8_t *px = malloc((size_t)w * h * 4);
    const uint64_t t0 = sv_now_us();
    for (int n = 0; sv_now_us() - t0 < (uint64_t)secs * 1000000u; ++n)
    {
        const uint64_t tf = t0 + (uint64_t)n * 1000000u / (uint64_t)fps;
        while (sv_now_us() < tf)
            usleep(500);
        pattern(px, w, h, n, mono);
        sv_pose p = {{0, 0, 0, 1}, 0};
        sv_get_head_pose(s, &p);
        sv_send_frame_bgra(s, px, w, h, (size_t)w * 4, &p);
    }
    sv_stats st;
    sv_get_stats(s, &st);
    sv_pose p;
    float yaw = 0, pitch = 0;
    if (sv_get_head_pose(s, &p))
        sv_pose_yaw_pitch(&p, &yaw, &pitch);
    printf("send: %dx%d @%d: frames in %llu sent %llu dropped %llu shown %llu; encode avg %.2f ms; end-to-end avg %.1f ms max %.1f; "
           "phone decode %.2f ms; last head yaw %.1f pitch %.1f deg\n",
           w, h, fps, (unsigned long long)st.frames_in, (unsigned long long)st.frames_sent, (unsigned long long)st.frames_dropped,
           (unsigned long long)st.frames_shown, st.encode_ms_avg, st.e2e_ms_avg, st.e2e_ms_max, st.phone_decode_ms_avg, yaw * 57.2958f,
           pitch * 57.2958f);
    sv_close(s);
    free(px);
    return st.frames_shown > 0 ? 0 : 1;
}

// ---- recv ------------------------------------------------------------------------------------------------------------
typedef struct
{
    int fd;
    pthread_mutex_t wlock;
    VTDecompressionSessionRef dec;
    CMVideoFormatDescriptionRef fmt;
    const char *png;
    int png_at, png_every, decoded, written;
    float yaw, pitch, yaw2;
    int pair_at;
    int running;
    uint64_t recv_us;
    int layout, configs; // (the newest CONFIG's layout; layout changes are logged)
    int pair_sbs;        // --pair-sbs N: the pair of --pair-at taken N pictures after the stream first turns side by side
    int screen;          // --screen: v2 HELLO in Screen mode, no pose
    float in_x, in_y;    // --input
    int input, input_ok; // input_ok: the sender's MODE allows input
} rx;

static void rx_send(rx *r, uint16_t type, const void *p, uint32_t n)
{
    sv_header h = {SV_MAGIC, SV_VERSION, type, n};
    pthread_mutex_lock(&r->wlock);
    send(r->fd, &h, sizeof h, 0);
    if (n)
        send(r->fd, p, n, 0);
    pthread_mutex_unlock(&r->wlock);
}

static void *pose_thread(void *a)
{
    rx *r = a;
    uint32_t seq = 0;
    while (r->running)
    {
        // yaw about y, then pitch about x: q = qy * qx
        const float cy = cosf(r->yaw / 2), sy = sinf(r->yaw / 2), cp = cosf(r->pitch / 2), sp = sinf(r->pitch / 2);
        sv_pose_msg m = {sv_now_us(), {cy * sp, sy * cp, -sy * sp, cy * cp}, seq++};
        rx_send(r, SV_MSG_POSE, &m, sizeof m);
        usleep(10000);
    }
    return NULL;
}

static void write_png(const char *path, CVPixelBufferRef pb)
{
    CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(CVPixelBufferGetBaseAddress(pb), CVPixelBufferGetWidth(pb), CVPixelBufferGetHeight(pb), 8,
                                             CVPixelBufferGetBytesPerRow(pb), cs, kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
    CGImageRef img = CGBitmapContextCreateImage(ctx);
    CFStringRef ps = CFStringCreateWithCString(NULL, path, kCFStringEncodingUTF8);
    CFURLRef url = CFURLCreateWithFileSystemPath(NULL, ps, kCFURLPOSIXPathStyle, false);
    CGImageDestinationRef d = CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, NULL);
    CGImageDestinationAddImage(d, img, NULL);
    CGImageDestinationFinalize(d);
    CFRelease(d), CFRelease(url), CFRelease(ps), CGImageRelease(img), CGContextRelease(ctx), CGColorSpaceRelease(cs);
    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
    static int n;
    if (n++ < 3)
        fprintf(stderr, "[sv_test] wrote %s\n", path);
}

static void dec_done(void *ref, void *frameRef, OSStatus st, VTDecodeInfoFlags f, CVImageBufferRef img, CMTime pts, CMTime dur)
{
    rx *r = ref;
    sv_frame_msg *fm = frameRef;
    (void)f, (void)pts, (void)dur;
    if (st != noErr || !img)
    {
        rx_send(r, SV_MSG_KEYREQ, NULL, 0);
        free(fm);
        return;
    }
    const uint64_t now = sv_now_us();
    sv_shown_msg m = {fm->frame_no, fm->mac_t_us, (uint32_t)(now - r->recv_us), (uint32_t)(now - r->recv_us)};
    rx_send(r, SV_MSG_SHOWN, &m, sizeof m);
    if (r->png && r->decoded >= r->png_at && (!r->written || (r->png_every > 0 && (r->decoded - r->png_at) % r->png_every == 0)))
    {
        write_png(r->png, img);
        r->written = 1;
    }
    if (r->pair_at > 0 && (r->decoded == r->pair_at || r->decoded == r->pair_at + 8))
    {
        char path[1024];
        snprintf(path, sizeof path, "%s.%c.png", r->png ? r->png : "/tmp/sv_pair", r->decoded == r->pair_at ? 'a' : 'b');
        write_png(path, img);
        if (r->decoded == r->pair_at)
            r->yaw = r->yaw2; // (the head turns right after picture a: picture b shows the turned view)
    }
    r->decoded++;
    free(fm);
    if (r->input && r->input_ok)
    {
        const int d = r->decoded;
        sv_pointer_msg pm = {0, 0, r->in_x, r->in_y, 0, 0, 0};
        if (d == 60 || d == 100 || d == 104)
        {
            pm.kind = SV_PTR_DOWN, rx_send(r, SV_MSG_POINTER, &pm, sizeof pm);
            pm.kind = SV_PTR_UP, rx_send(r, SV_MSG_POINTER, &pm, sizeof pm);
            fprintf(stderr, "[sv_test] sent a tap at %.3f,%.3f (picture %d)\n", r->in_x, r->in_y, d);
        }
        else if (d >= 140 && d <= 150)
        {
            pm.kind = d == 140 ? SV_PTR_DOWN : d == 150 ? SV_PTR_UP : SV_PTR_DRAG, pm.x = r->in_x + 0.01f * (float)(d - 140);
            rx_send(r, SV_MSG_POINTER, &pm, sizeof pm);
            if (d == 150)
                fprintf(stderr, "[sv_test] sent a drag to %.3f\n", pm.x);
        }
        else if (d >= 180 && d < 190)
        {
            pm.kind = SV_PTR_SCROLL, pm.dy = 10;
            rx_send(r, SV_MSG_POINTER, &pm, sizeof pm);
            if (d == 189)
                fprintf(stderr, "[sv_test] sent a scroll of 100 px down\n");
        }
        else if (d == 220)
        {
            sv_key_msg k = {4, 1, 0};
            rx_send(r, SV_MSG_KEY, &k, sizeof k);
            k.down = 0;
            rx_send(r, SV_MSG_KEY, &k, sizeof k);
            fprintf(stderr, "[sv_test] sent key 'a'\n");
        }
    }
}

static int read_all(int fd, void *p, size_t n)
{
    uint8_t *b = p;
    while (n)
    {
        ssize_t k = recv(fd, b, n, 0);
        if (k <= 0)
            return -1;
        b += k, n -= (size_t)k;
    }
    return 0;
}

static void on_config(rx *r, const uint8_t *p, uint32_t n)
{
    const sv_config_msg *c = (const void *)p;
    const uint8_t *ptrs[8];
    size_t lens[8];
    size_t off = sizeof *c;
    for (uint32_t i = 0; i < c->nsets && i < 8; ++i)
    {
        uint32_t l;
        memcpy(&l, p + off, 4);
        ptrs[i] = p + off + 4, lens[i] = l, off += 4 + l;
    }
    (void)n;
    if (r->configs++ && (int)c->layout != r->layout)
    {
        fprintf(stderr, "[sv_test] layout -> %s at picture %d\n", c->layout == SV_LAYOUT_SBS ? "sbs" : "mono", r->decoded);
        if (c->layout == SV_LAYOUT_SBS && r->pair_sbs > 0 && r->pair_at <= 0)
            r->pair_at = r->decoded + r->pair_sbs;
    }
    r->layout = (int)c->layout;
    CMVideoFormatDescriptionRef fmt = NULL;
    OSStatus st = c->codec == SV_CODEC_HEVC ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL, c->nsets, ptrs, lens, 4, NULL, &fmt)
                                            : CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, c->nsets, ptrs, lens, 4, &fmt);
    if (st != noErr)
        return;
    if (r->dec && r->fmt && VTDecompressionSessionCanAcceptFormatDescription(r->dec, fmt))
    {
        CFRelease(fmt);
        return;
    }
    if (r->dec)
    {
        VTDecompressionSessionInvalidate(r->dec);
        CFRelease(r->dec);
        r->dec = NULL;
    }
    if (r->fmt)
        CFRelease(r->fmt);
    r->fmt = fmt;
    const void *k[] = {kCVPixelBufferPixelFormatTypeKey};
    int pf = kCVPixelFormatType_32BGRA;
    CFNumberRef pfn = CFNumberCreate(NULL, kCFNumberIntType, &pf);
    const void *v[] = {pfn};
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    VTDecompressionOutputCallbackRecord cb = {dec_done, r};
    VTDecompressionSessionCreate(NULL, fmt, NULL, attrs, &cb, &r->dec);
    CFRelease(attrs), CFRelease(pfn);
    fprintf(stderr, "[sv_test] stream %ux%u %s, layout %s\n", c->width, c->height, c->codec == SV_CODEC_HEVC ? "HEVC" : "H.264",
            c->layout == SV_LAYOUT_SBS ? "sbs" : "mono");
}

static void on_frame(rx *r, uint8_t *p, uint32_t n)
{
    if (!r->dec || n < sizeof(sv_frame_msg))
        return;
    sv_frame_msg *fm = malloc(sizeof *fm);
    memcpy(fm, p, sizeof *fm);
    const size_t len = n - sizeof *fm;
    CMBlockBufferRef bb = NULL;
    CMBlockBufferCreateWithMemoryBlock(NULL, p + sizeof *fm, len, kCFAllocatorNull, NULL, 0, len, 0, &bb);
    CMSampleBufferRef sb = NULL;
    CMSampleBufferCreateReady(NULL, bb, r->fmt, 1, 0, NULL, 1, &len, &sb);
    if (VTDecompressionSessionDecodeFrame(r->dec, sb, 0, fm, NULL) != noErr)
        free(fm);
    CFRelease(sb), CFRelease(bb);
}

static int cmd_recv(int argc, char **argv)
{
    rx r = {0};
    pthread_mutex_init(&r.wlock, NULL);
    r.png = arg_s(argc, argv, "--png", NULL);
    r.png_at = atoi(arg_s(argc, argv, "--png-at", "30"));
    r.yaw2 = (float)atof(arg_s(argc, argv, "--yaw2", "0")) / 57.2958f;
    r.pair_at = atoi(arg_s(argc, argv, "--pair-at", "0")); // (writes <png>.a.png at frame N, switches to --yaw2, <png>.b.png at N+8)
    r.pair_sbs = atoi(arg_s(argc, argv, "--pair-sbs", "0")); // (or N pictures after the stream first turns side by side)
    r.png_every = atoi(arg_s(argc, argv, "--png-every", "0")); // (rewrite the PNG every N frames: the last one stays)
    r.yaw = (float)atof(arg_s(argc, argv, "--yaw", "0")) / 57.2958f;
    r.pitch = (float)atof(arg_s(argc, argv, "--pitch", "0")) / 57.2958f;
    const int port = atoi(arg_s(argc, argv, "--port", "41750")), secs = atoi(arg_s(argc, argv, "--seconds", "60"));
    int ls = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET, a.sin_port = htons((uint16_t)port), a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 1))
    {
        perror("bind");
        return 2;
    }
    struct timeval tv = {secs, 0};
    setsockopt(ls, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    fprintf(stderr, "[sv_test] fake phone on 127.0.0.1:%d, head yaw %.0f pitch %.0f deg\n", port, r.yaw * 57.2958f, r.pitch * 57.2958f);
    r.fd = accept(ls, NULL, NULL);
    if (r.fd < 0)
    {
        fprintf(stderr, "[sv_test] nobody connected\n");
        return 1;
    }
    setsockopt(r.fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    setsockopt(r.fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    tv.tv_sec = 1;
    setsockopt(r.fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    sv_hello hello = {2556, 1179, 0.1412f, 0.0651f, 0.0639f, 0.039f, 0.34f, 0.55f, 90.0f, 3u, "sv_test"};
    unsigned sw = 0, sh = 0;
    float sc = 2;
    r.screen = sscanf(arg_s(argc, argv, "--screen", ""), "%ux%u@%f", &sw, &sh, &sc) >= 2;
    r.input = sscanf(arg_s(argc, argv, "--input", ""), "%f,%f", &r.in_x, &r.in_y) == 2;
    if (r.screen)
    {
        struct
        {
            sv_hello h;
            sv_hello_ext e;
        } __attribute__((packed)) h2 = {hello, {SV_MODE_SCREEN, sw, sh, sc, SV_HELLOF_TOUCH, 60, {0}}};
        rx_send(&r, SV_MSG_HELLO, &h2, sizeof h2);
    }
    else
        rx_send(&r, SV_MSG_HELLO, &hello, sizeof hello);
    r.running = 1;
    pthread_t pt;
    if (!r.screen)
        pthread_create(&pt, NULL, pose_thread, &r);
    uint8_t *buf = malloc(8u << 20);
    uint64_t frames = 0, bytes = 0, keys = 0;
    const uint64_t t0 = sv_now_us();
    while (sv_now_us() - t0 < (uint64_t)secs * 1000000u)
    {
        sv_header h;
        ssize_t k = recv(r.fd, &h, sizeof h, MSG_WAITALL);
        if (k < 0)
            continue; // timeout
        if (k != sizeof h || h.magic != SV_MAGIC || h.length > (8u << 20) || read_all(r.fd, buf, h.length))
            break;
        r.recv_us = sv_now_us();
        if (h.type == SV_MSG_MODE && h.length >= sizeof(sv_mode_msg))
        {
            const sv_mode_msg *m = (const void *)buf;
            if (r.input_ok != (int)(m->flags & SV_MODEF_INPUT))
                fprintf(stderr, "[sv_test] MODE %u, input %s\n", m->mode, m->flags & SV_MODEF_INPUT ? "accepted" : "off");
            r.input_ok = m->flags & SV_MODEF_INPUT;
        }
        else if (h.type == SV_MSG_CONFIG)
            on_config(&r, buf, h.length);
        else if (h.type == SV_MSG_FRAME)
        {
            frames++, bytes += h.length;
            keys += (((sv_frame_msg *)buf)->flags & SV_FRAME_KEY) != 0;
            on_frame(&r, buf, h.length);
            if (r.dec)
                VTDecompressionSessionWaitForAsynchronousFrames(r.dec);
        }
    }
    r.running = 0;
    if (!r.screen)
        pthread_join(pt, NULL);
    const double s = (double)(sv_now_us() - t0) / 1e6;
    printf("recv: %llu frames (%llu keyframes), %d decoded, %.1f Mbit/s over %.0f s\n", (unsigned long long)frames, (unsigned long long)keys,
           r.decoded, bytes * 8.0 / 1e6 / s, s);
    close(r.fd);
    close(ls);
    return r.decoded > 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "send"))
        return cmd_send(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "recv"))
        return cmd_recv(argc, argv);
    fprintf(stderr, "usage: sv_test send|recv [options] (see the top of sv_test.c)\n");
    return 2;
}
