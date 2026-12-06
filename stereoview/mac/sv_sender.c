// StereoView sender: VideoToolbox low-latency encoding + the StereoView protocol (v2) over a USB (usbmuxd), TCP or
// sealed Wi-Fi link. See sv_sender.h and ../common/sv_protocol.h.
#include "sv_sender.h"
#include "usbmux.h"
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct sv_ctx
{
    sv_config cfg;
    char host[256];
    pthread_t thread;
    atomic_int running;
    pthread_mutex_t lock;    // fd, pose, hello, stats
    pthread_mutex_t wlock;   // socket writes
    pthread_mutex_t enclock; // encoder session
    int fd;
    int gen;    // connection generation
    void *link; // the transport's state for the current connection (sealed link), or NULL
    VTCompressionSessionRef sess;
    int enc_w, enc_h;
    atomic_int in_flight;
    atomic_int need_key;
    atomic_int want_layout; // sv_set_layout: the layout of the next pictures
    int enc_layout;         // the layout of the newest keyframe's CONFIG (enclock)
    uint32_t frame_no;
    int have_pose, have_hello;
    sv_pose pose;
    sv_hello hello;
    sv_hello_ext hello_ext;
    int have_ext;
    uint32_t hello_seq;
    atomic_uint mode, mode_flags; // sv_set_mode
    sv_stats st;
    double enc_sum, e2e_sum, dec_sum;
    uint64_t enc_n, e2e_n, dec_n, last_log_us;
};

typedef struct
{
    uint64_t t_us, submit_us;
    sv_pose pose;
    int gen;
    int layout;
} frame_ref;

uint64_t sv_now_us(void)
{
    static mach_timebase_info_data_t tb;
    if (!tb.denom)
        mach_timebase_info(&tb);
    return mach_absolute_time() * tb.numer / tb.denom / 1000u;
}

static int env_int(const char *n, int def)
{
    const char *e = getenv(n);
    return e && *e ? atoi(e) : def;
}

// ---- socket helpers --------------------------------------------------------------------------------------------------
static int write_all(int fd, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n)
    {
        ssize_t k = send(fd, b, n, 0);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return -1;
        b += k, n -= (size_t)k;
    }
    return 0;
}
static int read_all(int fd, void *p, size_t n)
{
    uint8_t *b = p;
    while (n)
    {
        ssize_t k = recv(fd, b, n, 0);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return -1;
        b += k, n -= (size_t)k;
    }
    return 0;
}

// sends header + up to 3 payload parts as one message; on failure the connection is shut down (the reader closes it)
static int send_msg(sv_ctx *s, int fd, uint16_t type, const void *a, size_t na, const void *b, size_t nb, const void *c, size_t nc)
{
    sv_header h = {SV_MAGIC, SV_VERSION, type, (uint32_t)(na + nb + nc)};
    pthread_mutex_lock(&s->lock);
    void *link = fd == s->fd ? s->link : NULL;
    pthread_mutex_unlock(&s->lock);
    if (link) // sealed link: the whole message goes through the transport
    {
        uint8_t *m = malloc(sizeof h + na + nb + nc);
        if (!m)
            return -1;
        memcpy(m, &h, sizeof h);
        if (na)
            memcpy(m + sizeof h, a, na);
        if (nb)
            memcpy(m + sizeof h + na, b, nb);
        if (nc)
            memcpy(m + sizeof h + na + nb, c, nc);
        pthread_mutex_lock(&s->wlock);
        int r = s->cfg.transport->send(link, fd, m, sizeof h + na + nb + nc);
        pthread_mutex_unlock(&s->wlock);
        free(m);
        if (r)
            shutdown(fd, SHUT_RDWR);
        return r;
    }
    pthread_mutex_lock(&s->wlock);
    int r = write_all(fd, &h, sizeof h);
    if (!r && na)
        r = write_all(fd, a, na);
    if (!r && nb)
        r = write_all(fd, b, nb);
    if (!r && nc)
        r = write_all(fd, c, nc);
    pthread_mutex_unlock(&s->wlock);
    if (r)
        shutdown(fd, SHUT_RDWR);
    return r;
}

static void sock_setup(int fd)
{
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
}

static int tcp_connect(const char *host, int port)
{
    char ps[16];
    snprintf(ps, sizeof ps, "%d", port);
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, ps, &hints, &res) != 0)
        return -1;
    int fd = -1;
    for (struct addrinfo *ai = res; ai && fd < 0; ai = ai->ai_next)
    {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0)
            continue;
        fcntl(fd, F_SETFL, O_NONBLOCK);
        int r = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (r != 0 && errno == EINPROGRESS)
        {
            struct pollfd p = {fd, POLLOUT, 0};
            int err = 0;
            socklen_t l = sizeof err;
            r = poll(&p, 1, 1000) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &l) == 0 && err == 0 ? 0 : -1;
        }
        if (r != 0)
        {
            close(fd);
            fd = -1;
            continue;
        }
        fcntl(fd, F_SETFL, 0);
    }
    freeaddrinfo(res);
    return fd;
}

// ---- encoder ---------------------------------------------------------------------------------------------------------
static void send_config(sv_ctx *s, int fd, CMFormatDescriptionRef fmt, int layout)
{
    const int hevc = CMFormatDescriptionGetMediaSubType(fmt) == kCMVideoCodecType_HEVC;
    size_t count = 0;
    OSStatus st = hevc ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fmt, 0, NULL, NULL, &count, NULL)
                       : CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, 0, NULL, NULL, &count, NULL);
    if (st != noErr || count == 0 || count > 8)
        return;
    uint8_t buf[4096];
    size_t n = 0;
    for (size_t i = 0; i < count; ++i)
    {
        const uint8_t *p = NULL;
        size_t len = 0;
        st = hevc ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fmt, i, &p, &len, NULL, NULL)
                  : CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, i, &p, &len, NULL, NULL);
        if (st != noErr || n + 4 + len > sizeof buf)
            return;
        uint32_t l32 = (uint32_t)len;
        memcpy(buf + n, &l32, 4);
        memcpy(buf + n + 4, p, len);
        n += 4 + len;
    }
    CMVideoDimensions d = CMVideoFormatDescriptionGetDimensions(fmt);
    sv_config_msg m = {hevc ? SV_CODEC_HEVC : SV_CODEC_H264, (uint32_t)d.width, (uint32_t)d.height, (uint32_t)layout, (uint32_t)count};
    send_msg(s, fd, SV_MSG_CONFIG, &m, sizeof m, buf, n, NULL, 0);
}

static void enc_done(void *outRef, void *srcRef, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sb)
{
    sv_ctx *s = outRef;
    frame_ref *fr = srcRef;
    atomic_fetch_sub(&s->in_flight, 1);
    (void)flags;
    pthread_mutex_lock(&s->lock);
    const int fd = s->fd, gen = s->gen;
    pthread_mutex_unlock(&s->lock);
    if (status != noErr || !sb || fd < 0 || fr->gen != gen)
    {
        if (status != noErr)
            atomic_store(&s->need_key, 1);
        free(fr);
        return;
    }
    const uint64_t now = sv_now_us();
    int key = 1;
    CFArrayRef att = CMSampleBufferGetSampleAttachmentsArray(sb, false);
    if (att && CFArrayGetCount(att) > 0)
    {
        CFDictionaryRef a = CFArrayGetValueAtIndex(att, 0);
        CFBooleanRef ns = CFDictionaryGetValue(a, kCMSampleAttachmentKey_NotSync);
        key = !(ns && CFBooleanGetValue(ns));
    }
    if (key)
    {
        sv_mode_msg mm = {atomic_load(&s->mode), atomic_load(&s->mode_flags)};
        if (mm.mode || mm.flags)
            send_msg(s, fd, SV_MSG_MODE, &mm, sizeof mm, NULL, 0, NULL, 0);
        send_config(s, fd, CMSampleBufferGetFormatDescription(sb), fr->layout);
    }
    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
    size_t len = CMBlockBufferGetDataLength(bb), lenAtOff = 0;
    char *ptr = NULL;
    void *tmp = NULL;
    if (CMBlockBufferGetDataPointer(bb, 0, &lenAtOff, NULL, &ptr) != noErr || lenAtOff < len)
    {
        tmp = malloc(len);
        CMBlockBufferCopyDataBytes(bb, 0, len, tmp);
        ptr = tmp;
    }
    pthread_mutex_lock(&s->lock);
    const uint32_t no = s->frame_no++;
    s->enc_sum += (double)(now - fr->submit_us) / 1000.0, s->enc_n++;
    pthread_mutex_unlock(&s->lock);
    sv_frame_msg m = {no, key ? SV_FRAME_KEY : 0u, fr->t_us, fr->pose.t_us, {fr->pose.q[0], fr->pose.q[1], fr->pose.q[2], fr->pose.q[3]}};
    if (send_msg(s, fd, SV_MSG_FRAME, &m, sizeof m, ptr, len, NULL, 0) == 0)
    {
        pthread_mutex_lock(&s->lock);
        s->st.frames_sent++;
        pthread_mutex_unlock(&s->lock);
    }
    free(tmp);
    free(fr);
}

static void set_num(VTCompressionSessionRef ss, CFStringRef k, int v)
{
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &v);
    VTSessionSetProperty(ss, k, n);
    CFRelease(n);
}

// (enclock held)
static int make_session(sv_ctx *s, int w, int h)
{
    if (s->sess)
    {
        VTCompressionSessionCompleteFrames(s->sess, kCMTimeInvalid);
        VTCompressionSessionInvalidate(s->sess);
        CFRelease(s->sess);
        s->sess = NULL;
    }
    CFMutableDictionaryRef spec = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(spec, kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder, kCFBooleanTrue);
    if (!s->cfg.hevc) // low-latency rate control (H.264): no frame buffering in the encoder, steady frame sizes
        CFDictionarySetValue(spec, kVTVideoEncoderSpecification_EnableLowLatencyRateControl, kCFBooleanTrue);
    OSStatus st = VTCompressionSessionCreate(NULL, w, h, s->cfg.hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264, spec, NULL, NULL,
                                             enc_done, s, &s->sess);
    CFRelease(spec);
    if (st != noErr)
    {
        fprintf(stderr, "[stereoview] encoder %dx%d failed (%d)\n", w, h, (int)st);
        s->sess = NULL;
        return -1;
    }
    VTSessionSetProperty(s->sess, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
    VTSessionSetProperty(s->sess, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse); // no B-frames
    VTSessionSetProperty(s->sess, kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality, kCFBooleanTrue);
    VTSessionSetProperty(s->sess, kVTCompressionPropertyKey_ProfileLevel,
                         s->cfg.hevc ? kVTProfileLevel_HEVC_Main_AutoLevel : kVTProfileLevel_H264_High_AutoLevel);
    set_num(s->sess, kVTCompressionPropertyKey_AverageBitRate, s->cfg.bitrate_kbps * 1000);
    set_num(s->sess, kVTCompressionPropertyKey_ExpectedFrameRate, s->cfg.fps);
    set_num(s->sess, kVTCompressionPropertyKey_MaxKeyFrameInterval, s->cfg.fps * s->cfg.keyframe_s);
    set_num(s->sess, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, s->cfg.keyframe_s);
    VTCompressionSessionPrepareToEncodeFrames(s->sess);
    s->enc_w = w, s->enc_h = h;
    atomic_store(&s->need_key, 1);
    return 0;
}

static int encode(sv_ctx *s, CVPixelBufferRef pb, const sv_pose *pose, uint64_t t_us)
{
    pthread_mutex_lock(&s->lock);
    const int gen = s->gen;
    pthread_mutex_unlock(&s->lock);
    frame_ref *fr = calloc(1, sizeof *fr);
    fr->t_us = t_us, fr->submit_us = sv_now_us(), fr->gen = gen;
    if (pose)
        fr->pose = *pose;
    // a new layout starts with a keyframe, whose CONFIG carries it (the phone reads the layout from CONFIG)
    const int lay = atomic_load(&s->want_layout);
    if (lay != s->enc_layout)
    {
        s->enc_layout = lay;
        atomic_store(&s->need_key, 1);
    }
    fr->layout = s->enc_layout;
    CFDictionaryRef opts = NULL;
    if (atomic_exchange(&s->need_key, 0))
    {
        const void *k[] = {kVTEncodeFrameOptionKey_ForceKeyFrame}, *v[] = {kCFBooleanTrue};
        opts = CFDictionaryCreate(NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    }
    atomic_fetch_add(&s->in_flight, 1);
    OSStatus st = VTCompressionSessionEncodeFrame(s->sess, pb, CMTimeMake((int64_t)t_us, 1000000), kCMTimeInvalid, opts, fr, NULL);
    if (opts)
        CFRelease(opts);
    if (st != noErr)
    {
        atomic_fetch_sub(&s->in_flight, 1);
        atomic_store(&s->need_key, 1);
        free(fr);
        return 0;
    }
    return 1;
}

// returns 0 if the frame must be dropped
static int admit(sv_ctx *s)
{
    pthread_mutex_lock(&s->lock);
    s->st.frames_in++;
    const int ok = s->fd >= 0 && atomic_load(&s->in_flight) < 2; // (at most 2 pictures in the encoder: latency over throughput)
    if (!ok)
        s->st.frames_dropped++;
    pthread_mutex_unlock(&s->lock);
    return ok;
}

int sv_send_frame_bgra(sv_ctx *s, const void *bgra, int w, int h, size_t stride, const sv_pose *pose)
{
    if (!s || !bgra || w <= 0 || h <= 0 || !admit(s))
        return 0;
    const uint64_t t = sv_now_us();
    pthread_mutex_lock(&s->enclock);
    int r = 0;
    if ((s->sess && s->enc_w == w && s->enc_h == h) || make_session(s, w, h) == 0)
    {
        CVPixelBufferRef pb = NULL;
        CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(s->sess);
        if (pool && CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &pb) == kCVReturnSuccess && CVPixelBufferGetPixelFormatType(pb) == kCVPixelFormatType_32BGRA)
        {
            CVPixelBufferLockBaseAddress(pb, 0);
            uint8_t *d = CVPixelBufferGetBaseAddress(pb);
            const size_t ds = CVPixelBufferGetBytesPerRow(pb);
            for (int y = 0; y < h; ++y)
                memcpy(d + (size_t)y * ds, (const uint8_t *)bgra + (size_t)y * stride, (size_t)w * 4);
            CVPixelBufferUnlockBaseAddress(pb, 0);
        }
        else
        {
            if (pb)
                CVPixelBufferRelease(pb);
            pb = NULL;
            CVPixelBufferCreate(NULL, (size_t)w, (size_t)h, kCVPixelFormatType_32BGRA, NULL, &pb);
            if (pb)
            {
                CVPixelBufferLockBaseAddress(pb, 0);
                uint8_t *d = CVPixelBufferGetBaseAddress(pb);
                const size_t ds = CVPixelBufferGetBytesPerRow(pb);
                for (int y = 0; y < h; ++y)
                    memcpy(d + (size_t)y * ds, (const uint8_t *)bgra + (size_t)y * stride, (size_t)w * 4);
                CVPixelBufferUnlockBaseAddress(pb, 0);
            }
        }
        if (pb)
        {
            r = encode(s, pb, pose, t);
            CVPixelBufferRelease(pb);
        }
    }
    pthread_mutex_unlock(&s->enclock);
    return r;
}

int sv_send_frame_pixbuf(sv_ctx *s, void *cvpb, const sv_pose *pose)
{
    if (!s || !cvpb || !admit(s))
        return 0;
    CVPixelBufferRef pb = cvpb;
    const int w = (int)CVPixelBufferGetWidth(pb), h = (int)CVPixelBufferGetHeight(pb);
    pthread_mutex_lock(&s->enclock);
    int r = 0;
    if ((s->sess && s->enc_w == w && s->enc_h == h) || make_session(s, w, h) == 0)
        r = encode(s, pb, pose, sv_now_us());
    pthread_mutex_unlock(&s->enclock);
    return r;
}

// ---- connection thread -----------------------------------------------------------------------------------------------
static void handle(sv_ctx *s, const sv_header *h, const uint8_t *p)
{
    if (h->type == SV_MSG_POINTER || h->type == SV_MSG_KEY ||
        (h->type != SV_MSG_POSE && h->type != SV_MSG_HELLO && h->type != SV_MSG_SHOWN && h->type != SV_MSG_KEYREQ))
    {
        if (s->cfg.on_message)
            s->cfg.on_message(s->cfg.user, h->type, p, h->length);
        return;
    }
    pthread_mutex_lock(&s->lock);
    if (h->type == SV_MSG_POSE && h->length >= sizeof(sv_pose_msg))
    {
        const sv_pose_msg *m = (const void *)p;
        memcpy(s->pose.q, m->q, sizeof m->q);
        s->pose.t_us = m->t_us;
        s->have_pose = 1;
    }
    else if (h->type == SV_MSG_HELLO && h->length >= sizeof(sv_hello))
    {
        memcpy(&s->hello, p, sizeof s->hello);
        s->hello.name[31] = 0;
        s->have_hello = 1;
        s->have_ext = h->length >= sizeof(sv_hello) + sizeof(sv_hello_ext);
        if (s->have_ext)
            memcpy(&s->hello_ext, p + sizeof(sv_hello), sizeof s->hello_ext);
        else
            memset(&s->hello_ext, 0, sizeof s->hello_ext);
        s->hello_seq++;
        if (s->cfg.verbose)
            fprintf(stderr, "[stereoview] phone '%s': %ux%u px, %.1fx%.1f mm, lens ipd %.1f mm, k1 %.2f k2 %.2f, fov %.0f\n", s->hello.name,
                    s->hello.screen_w_px, s->hello.screen_h_px, s->hello.screen_w_m * 1000, s->hello.screen_h_m * 1000, s->hello.ipd_m * 1000,
                    s->hello.k1, s->hello.k2, s->hello.fov_deg);
        if (s->cfg.verbose && s->have_ext)
            fprintf(stderr, "[stereoview]   mode %u, view %ux%u px at %.0fx, flags %x, %.0f Hz\n", s->hello_ext.mode, s->hello_ext.view_w_px,
                    s->hello_ext.view_h_px, s->hello_ext.scale, s->hello_ext.flags, s->hello_ext.refresh_hz);
    }
    else if (h->type == SV_MSG_SHOWN && h->length >= sizeof(sv_shown_msg))
    {
        const sv_shown_msg *m = (const void *)p;
        const double e2e = (double)(sv_now_us() - m->mac_t_us) / 1000.0;
        s->st.frames_shown++;
        s->e2e_sum += e2e, s->e2e_n++;
        if (e2e > s->st.e2e_ms_max)
            s->st.e2e_ms_max = e2e;
        s->dec_sum += m->decode_us / 1000.0, s->dec_n++;
    }
    else if (h->type == SV_MSG_KEYREQ)
        atomic_store(&s->need_key, 1);
    pthread_mutex_unlock(&s->lock);
}

static void log_stats(sv_ctx *s)
{
    const uint64_t now = sv_now_us();
    if (!s->cfg.verbose || now - s->last_log_us < 5000000u)
        return;
    s->last_log_us = now;
    sv_stats st;
    sv_get_stats(s, &st);
    fprintf(stderr, "[stereoview] frames in %llu sent %llu dropped %llu shown %llu; encode %.2f ms, end-to-end %.1f ms (max %.1f), phone decode %.2f ms\n",
            (unsigned long long)st.frames_in, (unsigned long long)st.frames_sent, (unsigned long long)st.frames_dropped,
            (unsigned long long)st.frames_shown, st.encode_ms_avg, st.e2e_ms_avg, st.e2e_ms_max, st.phone_decode_ms_avg);
}

static int try_connect(sv_ctx *s, char *how, size_t howlen, void **link)
{
    *link = NULL;
    int ids[8];
    const int n = s->cfg.no_usb ? 0 : usbmux_list_devices(ids, 8);
    for (int i = 0; i < n; ++i)
    {
        int fd = usbmux_connect(ids[i], s->cfg.port);
        if (fd >= 0)
        {
            snprintf(how, howlen, "USB");
            return fd;
        }
    }
    if (s->host[0])
    {
        int fd = tcp_connect(s->host, s->cfg.port);
        if (fd >= 0)
        {
            snprintf(how, howlen, "%s", s->host);
            return fd;
        }
    }
    if (s->cfg.transport)
        return s->cfg.transport->connect(s->cfg.transport->ctx, s->cfg.port, link, how, howlen);
    return -1;
}

static void *conn_thread(void *arg)
{
    sv_ctx *s = arg;
    uint8_t *buf = malloc(65536);
    while (atomic_load(&s->running))
    {
        char how[64] = "";
        void *link = NULL;
        int fd = try_connect(s, how, sizeof how, &link);
        if (fd < 0)
        {
            for (int i = 0; i < 10 && atomic_load(&s->running); ++i)
                usleep(100000);
            log_stats(s);
            continue;
        }
        sock_setup(fd);
        pthread_mutex_lock(&s->lock);
        s->fd = fd, s->link = link, s->gen++, s->have_pose = 0, s->have_hello = 0, s->st.connected = 1;
        snprintf(s->st.link, sizeof s->st.link, "%s", how);
        pthread_mutex_unlock(&s->lock);
        atomic_store(&s->need_key, 1);
        {
            sv_mode_msg mm = {atomic_load(&s->mode), atomic_load(&s->mode_flags)};
            if (mm.mode || mm.flags)
                send_msg(s, fd, SV_MSG_MODE, &mm, sizeof mm, NULL, 0, NULL, 0);
        }
        if (s->cfg.verbose)
            fprintf(stderr, "[stereoview] connected (%s, port %d)\n", how, s->cfg.port);
        struct timeval tv = {0, 500000};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        while (atomic_load(&s->running))
        {
            sv_header h;
            ssize_t k = recv(fd, &h, sizeof h, MSG_WAITALL);
            if (k < 0 && (errno == EAGAIN || errno == EINTR))
            {
                log_stats(s);
                continue;
            }
            if (k != (ssize_t)sizeof h || h.magic != SV_MAGIC || h.length > 65536)
                break;
            tv.tv_usec = 0, tv.tv_sec = 2; // (inside a message: wait for its payload)
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            if (h.length && read_all(fd, buf, h.length))
                break;
            tv.tv_sec = 0, tv.tv_usec = 500000;
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            if (link) // sealed link: only SEALED messages, each holding one plain message
            {
                long n = h.type == SV_MSG_SEALED ? s->cfg.transport->open(link, buf, h.length) : -1;
                if (n < (long)sizeof h)
                    break;
                memcpy(&h, buf, sizeof h);
                if (h.magic != SV_MAGIC || h.length != (uint32_t)n - sizeof h)
                    break;
                handle(s, &h, buf + sizeof h);
                log_stats(s);
                continue;
            }
            handle(s, &h, buf);
            log_stats(s);
        }
        pthread_mutex_lock(&s->lock);
        s->fd = -1, s->link = NULL, s->gen++, s->have_pose = 0, s->st.connected = 0;
        s->st.link[0] = 0;
        pthread_mutex_unlock(&s->lock);
        pthread_mutex_lock(&s->wlock); // (no write in progress on it)
        close(fd);
        if (link)
            s->cfg.transport->close(link);
        pthread_mutex_unlock(&s->wlock);
        if (s->cfg.verbose)
            fprintf(stderr, "[stereoview] disconnected\n");
    }
    free(buf);
    return NULL;
}

// ---- public ----------------------------------------------------------------------------------------------------------
sv_ctx *sv_open(const sv_config *cfg)
{
    sv_ctx *s = calloc(1, sizeof *s);
    if (cfg)
        s->cfg = *cfg;
    const char *host = getenv("SV_HOST") ? getenv("SV_HOST") : s->cfg.host;
    if (host)
        snprintf(s->host, sizeof s->host, "%s", host);
    s->cfg.host = s->host;
    s->cfg.port = env_int("SV_PORT", s->cfg.port ? s->cfg.port : SV_DEFAULT_PORT);
    s->cfg.bitrate_kbps = env_int("SV_BITRATE", s->cfg.bitrate_kbps ? s->cfg.bitrate_kbps : 20000);
    s->cfg.fps = env_int("SV_FPS", s->cfg.fps ? s->cfg.fps : 60);
    s->cfg.keyframe_s = s->cfg.keyframe_s ? s->cfg.keyframe_s : 2;
    s->cfg.hevc = env_int("SV_HEVC", s->cfg.hevc);
    s->cfg.verbose = env_int("SV_VERBOSE", s->cfg.verbose);
    s->cfg.no_usb = env_int("SV_NO_USB", s->cfg.no_usb);
    s->fd = -1;
    atomic_store(&s->want_layout, s->cfg.layout);
    s->enc_layout = s->cfg.layout;
    pthread_mutex_init(&s->lock, NULL);
    pthread_mutex_init(&s->wlock, NULL);
    pthread_mutex_init(&s->enclock, NULL);
    atomic_store(&s->running, 1);
    pthread_create(&s->thread, NULL, conn_thread, s);
    return s;
}

void sv_close(sv_ctx *s)
{
    if (!s)
        return;
    atomic_store(&s->running, 0);
    pthread_mutex_lock(&s->lock);
    if (s->fd >= 0)
        shutdown(s->fd, SHUT_RDWR);
    pthread_mutex_unlock(&s->lock);
    pthread_join(s->thread, NULL);
    pthread_mutex_lock(&s->enclock);
    if (s->sess)
    {
        VTCompressionSessionCompleteFrames(s->sess, kCMTimeInvalid);
        VTCompressionSessionInvalidate(s->sess);
        CFRelease(s->sess);
    }
    pthread_mutex_unlock(&s->enclock);
    free(s);
}

void sv_set_layout(sv_ctx *s, int layout)
{
    if (s && (layout == SV_LAYOUT_SBS || layout == SV_LAYOUT_MONO))
        atomic_store(&s->want_layout, layout);
}

int sv_connected(sv_ctx *s)
{
    pthread_mutex_lock(&s->lock);
    const int c = s->fd >= 0;
    pthread_mutex_unlock(&s->lock);
    return c;
}

int sv_get_head_pose(sv_ctx *s, sv_pose *out)
{
    pthread_mutex_lock(&s->lock);
    const int ok = s->have_pose;
    if (ok)
        *out = s->pose;
    pthread_mutex_unlock(&s->lock);
    return ok;
}

int sv_get_hello2(sv_ctx *s, sv_hello *out, sv_hello_ext *ext, uint32_t *seq)
{
    pthread_mutex_lock(&s->lock);
    const int ok = s->have_hello ? (s->have_ext ? 2 : 1) : 0;
    if (ok && out)
        *out = s->hello;
    if (ok && ext)
        *ext = s->hello_ext;
    if (seq)
        *seq = s->hello_seq;
    pthread_mutex_unlock(&s->lock);
    return ok;
}

void sv_set_mode(sv_ctx *s, uint32_t mode, uint32_t flags)
{
    if (!s)
        return;
    atomic_store(&s->mode, mode);
    atomic_store(&s->mode_flags, flags);
    sv_mode_msg mm = {mode, flags};
    sv_send_message(s, SV_MSG_MODE, &mm, sizeof mm);
}

int sv_wants_frame(sv_ctx *s)
{
    pthread_mutex_lock(&s->lock);
    const int c = s->fd >= 0;
    pthread_mutex_unlock(&s->lock);
    return c && atomic_load(&s->need_key);
}

int sv_send_message(sv_ctx *s, uint16_t type, const void *payload, uint32_t len)
{
    pthread_mutex_lock(&s->lock);
    const int fd = s->fd;
    pthread_mutex_unlock(&s->lock);
    // (the connection thread closes fd only under wlock after clearing s->fd: a stale fd fails the write harmlessly
    // unless reused; send_msg checks fd == s->fd for the link)
    return fd >= 0 ? send_msg(s, fd, type, payload, len, NULL, 0, NULL, 0) : -1;
}

int sv_get_hello(sv_ctx *s, sv_hello *out)
{
    pthread_mutex_lock(&s->lock);
    const int ok = s->have_hello;
    if (ok)
        *out = s->hello;
    pthread_mutex_unlock(&s->lock);
    return ok;
}

void sv_get_stats(sv_ctx *s, sv_stats *out)
{
    pthread_mutex_lock(&s->lock);
    *out = s->st;
    out->encode_ms_avg = s->enc_n ? s->enc_sum / (double)s->enc_n : 0.0;
    out->e2e_ms_avg = s->e2e_n ? s->e2e_sum / (double)s->e2e_n : 0.0;
    out->phone_decode_ms_avg = s->dec_n ? s->dec_sum / (double)s->dec_n : 0.0;
    pthread_mutex_unlock(&s->lock);
}

void sv_pose_yaw_pitch(const sv_pose *p, float *yaw, float *pitch)
{
    // forward = R * (0, 0, -1)
    const float x = p->q[0], y = p->q[1], z = p->q[2], w = p->q[3];
    const float fx = -(2.0f * (x * z + w * y)), fy = -(2.0f * (y * z - w * x)), fz = -(1.0f - 2.0f * (x * x + y * y));
    *yaw = atan2f(-fx, -fz);
    *pitch = asinf(fmaxf(-1.0f, fminf(1.0f, fy)));
}
