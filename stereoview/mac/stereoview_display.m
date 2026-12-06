// stereoview-display: an extra Mac monitor that exists only on an iPhone / iPad running StereoView, or a mirror of an
// existing display or window. A virtual display (CGVirtualDisplay, private API: CGVirtualDisplay.h) sized from the
// device's HELLO, captured with ScreenCaptureKit (frames only when the content changes), streamed with libstereoview
// (USB, or Wi-Fi with pairing); touches and keys from the device come back and are injected with CGEvent.
// Usage: stereoview-display --help. See stereoview/README.md.
#import <AppKit/AppKit.h>
#import <CoreMedia/CoreMedia.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#import <objc/runtime.h>
#include <mach/mach_time.h>
#include <os/lock.h>
#include <signal.h>
#include <stdatomic.h>
#include "CGVirtualDisplay.h"
#include "sv_sender.h"
#include "sv_wifi.h"

// ---- options and state -----------------------------------------------------------------------------------------------
static struct
{
    // options
    int headset;           // --headset: a virtual screen for the headset mode
    unsigned hs_w, hs_h;   // its size in points (default 1920x1080)
    unsigned force_w, force_h; // --size WxH (points)
    int hidpi;             // -1 auto (device scale >= 2), 0 off, 1 on
    int mirror;            // --mirror: 0 none, 1 display, 2 window
    CGDirectDisplayID mirror_id;
    char window_q[256];
    int fps, bitrate, wifi, usb, input, verbose, menu, seconds;
    int pair, demo;
    char device[64];
    NSWindow *demo_win;
    // runtime
    sv_ctx *sv;
    CGVirtualDisplay *vd;
    unsigned vd_w, vd_h, vd_pw, vd_ph, vd_maxpx;
    int vd_hidpi;
    CGDirectDisplayID cap_display; // the display being captured (virtual or mirrored)
    CGRect target;                 // where input lands (global points)
    unsigned cap_w, cap_h;         // picture size in pixels
    SCStream *stream;
    int restarting;
    uint32_t hello_seq;
    dispatch_queue_t capq;
    os_unfair_lock lock; // last
    CVPixelBufferRef last;
    double last_t;
    int refines;
    atomic_ullong frames_cap, frames_sub;
    double cap_lat_sum;
    unsigned long cap_lat_n;
    int input_ok;
    NSStatusItem *item;
    NSMenuItem *info;
    // pointer state
    double last_down_t;
    CGPoint last_down_p;
    int clicks;
    double scroll_rx, scroll_ry;
} G = {.hs_w = 1920, .hs_h = 1080, .hidpi = -1, .fps = 60, .wifi = 1, .usb = 1, .input = 1, .menu = 1, .lock = OS_UNFAIR_LOCK_INIT};

static double now_s(void) { return (double)sv_now_us() / 1e6; }

#define LOG(...) fprintf(stderr, "[stereoview-display] " __VA_ARGS__)

static void restart_capture(void);
static void cleanup_and_exit(int code);

static void show_demo(void);
static void install_demo_tap(void);

// ---- capture ---------------------------------------------------------------------------------------------------------
@interface Capture : NSObject <SCStreamOutput, SCStreamDelegate>
@end
@implementation Capture
- (void)stream:(SCStream *)stream didOutputSampleBuffer:(CMSampleBufferRef)sb ofType:(SCStreamOutputType)type
{
    if (type != SCStreamOutputTypeScreen || stream != G.stream)
        return;
    CFArrayRef att = CMSampleBufferGetSampleAttachmentsArray(sb, false);
    if (!att || CFArrayGetCount(att) < 1)
        return;
    NSDictionary *info = (__bridge NSDictionary *)CFArrayGetValueAtIndex(att, 0);
    NSNumber *st = info[SCStreamFrameInfoStatus];
    if (!st || st.integerValue != SCFrameStatusComplete)
        return; // (idle: nothing changed on the screen, nothing to send)
    CVPixelBufferRef pb = CMSampleBufferGetImageBuffer(sb);
    if (!pb)
        return;
    NSNumber *dt = info[SCStreamFrameInfoDisplayTime]; // mach time of the screen update
    if (dt)
    {
        static mach_timebase_info_data_t tb;
        if (!tb.denom)
            mach_timebase_info(&tb);
        const double lat = (double)(mach_absolute_time() - dt.unsignedLongLongValue) * tb.numer / tb.denom / 1e6;
        if (lat >= 0 && lat < 1000)
        {
            os_unfair_lock_lock(&G.lock);
            G.cap_lat_sum += lat, G.cap_lat_n++;
            os_unfair_lock_unlock(&G.lock);
        }
    }
    atomic_fetch_add(&G.frames_cap, 1);
    if (sv_send_frame_pixbuf(G.sv, pb, NULL))
        atomic_fetch_add(&G.frames_sub, 1);
    CVPixelBufferRetain(pb);
    os_unfair_lock_lock(&G.lock);
    CVPixelBufferRef old = G.last;
    G.last = pb, G.last_t = now_s(), G.refines = 0;
    os_unfair_lock_unlock(&G.lock);
    if (old)
        CVPixelBufferRelease(old);
}
- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error
{
    LOG("capture stopped: %s\n", error.localizedDescription.UTF8String);
    dispatch_async(dispatch_get_main_queue(), ^{
        if (stream == G.stream)
        {
            G.stream = nil;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{ restart_capture(); });
        }
    });
}
@end
static Capture *g_capture;

// ---- the virtual display ---------------------------------------------------------------------------------------------
typedef struct
{
    unsigned w, h, pw, ph; // points, pixels
    int hidpi;
    char name[48];
    float mm_w, mm_h;
} vsize;

static int device_wants_headset(const sv_hello_ext *e, int k) { return k == 2 && (e->mode == SV_MODE_HEADSET_SCREEN || e->mode == SV_MODE_HEADSET_STEREO); }

// the virtual display the connected device asks for; 0 = none yet (no device)
static int wanted_size(vsize *v)
{
    memset(v, 0, sizeof *v);
    sv_hello h;
    sv_hello_ext e;
    const int k = sv_get_hello2(G.sv, &h, &e, NULL);
    snprintf(v->name, sizeof v->name, "StereoView%s%s", k ? " " : "", k ? h.name : "");
    unsigned pw = 0, ph = 0;
    float scale = 1;
    if (G.force_w)
        pw = G.force_w, ph = G.force_h, scale = G.hidpi == 1 ? 2 : 1;
    else if (G.headset || device_wants_headset(&e, k))
        pw = G.hs_w, ph = G.hs_h, scale = G.hidpi == 1 ? 2 : 1;
    else if (k)
    {
        pw = k == 2 && e.view_w_px ? e.view_w_px : h.screen_w_px;
        ph = k == 2 && e.view_h_px ? e.view_h_px : h.screen_h_px;
        scale = k == 2 && e.scale > 0 ? e.scale : 2;
        if (G.hidpi == 0)
            scale = 1;
        else if (G.hidpi == 1)
            scale = 2;
        if (scale >= 2) // (a device at 2x or 3x: a HiDPI display at half its pixels, i.e. like a Retina Mac)
            pw /= 2, ph /= 2;
    }
    else
        return 0;
    if (pw < 320 || ph < 240 || pw > 8192 || ph > 8192)
        return 0;
    v->w = pw & ~1u, v->h = ph & ~1u;
    v->hidpi = scale >= 2;
    v->pw = v->hidpi ? v->w * 2 : v->w, v->ph = v->hidpi ? v->h * 2 : v->h;
    // the physical size macOS is told: 110 points per inch, like a Mac screen. (With the device's real, small size
    // macOS picks a 1x mode; it also offers no HiDPI mode narrower than about 1024 points: then it gives 1x.)
    v->mm_w = v->w * 25.4f / 110, v->mm_h = v->h * 25.4f / 110;
    return 1;
}

static void remove_display(void)
{
    if (!G.vd)
        return;
    [G.demo_win orderOut:nil];
    const CGDirectDisplayID id = G.vd.displayID;
    G.vd = nil;
    G.vd_w = G.vd_h = 0;
    LOG("virtual display %u removed\n", id);
}

// creates or resizes the virtual display; returns 1 if something changed (capture must restart)
static int ensure_display(void)
{
    vsize v;
    if (!wanted_size(&v))
        return 0;
    if (G.vd && v.w == G.vd_w && v.h == G.vd_h && v.hidpi == G.vd_hidpi)
        return 0;
    // (the descriptor's maximum is square, so a rotation is only a new mode of the same display and its windows stay;
    // a bigger device needs a new display)
    const unsigned maxpx = MAX(v.pw, v.ph);
    if (G.vd && maxpx > G.vd_maxpx)
        remove_display();
    if (!G.vd)
    {
        CGVirtualDisplayDescriptor *d = [CGVirtualDisplayDescriptor new];
        d.queue = dispatch_get_main_queue();
        d.name = [NSString stringWithUTF8String:v.name];
        d.maxPixelsWide = d.maxPixelsHigh = maxpx;
        d.sizeInMillimeters = CGSizeMake(v.mm_w, v.mm_h);
        d.vendorID = 0x5356; // 'SV'
        d.productID = G.headset ? 2 : 1;
        d.serialNum = G.headset ? 2 : 1; // (stable: macOS remembers where the display was arranged)
        d.terminationHandler = ^(id a, CGVirtualDisplay *b) { LOG("the system removed the virtual display\n"); };
        G.vd = [[CGVirtualDisplay alloc] initWithDescriptor:d];
        if (!G.vd || !G.vd.displayID)
        {
            LOG("could not create the virtual display (CGVirtualDisplay failed)\n");
            G.vd = nil;
            return 0;
        }
        G.vd_maxpx = maxpx;
    }
    CGVirtualDisplaySettings *s = [CGVirtualDisplaySettings new];
    s.hiDPI = v.hidpi ? 1 : 0;
    s.modes = @[ [[CGVirtualDisplayMode alloc] initWithWidth:v.w height:v.h refreshRate:60] ];
    if (![G.vd applySettings:s])
    {
        LOG("the virtual display refused %ux%u%s\n", v.w, v.h, v.hidpi ? " HiDPI" : "");
        return 0;
    }
    G.vd_w = v.w, G.vd_h = v.h, G.vd_pw = v.pw, G.vd_ph = v.ph, G.vd_hidpi = v.hidpi;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 700 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ show_demo(); });
    LOG("virtual display %u '%s': %ux%u points, %ux%u pixels%s\n", G.vd.displayID, v.name, v.w, v.h, v.pw, v.ph, v.hidpi ? " (HiDPI)" : "");
    return 1;
}

// ---- capture setup ---------------------------------------------------------------------------------------------------
// fits w x h into the device's drawing area (mirroring: no point sending more pixels than it shows)
static void fit_to_device(unsigned *w, unsigned *h)
{
    sv_hello hh;
    sv_hello_ext e;
    const int k = sv_get_hello2(G.sv, &hh, &e, NULL);
    unsigned dw = k == 2 && e.view_w_px ? e.view_w_px : (k ? hh.screen_w_px : 2560), dh = k == 2 && e.view_h_px ? e.view_h_px : (k ? hh.screen_h_px : 1600);
    if (G.headset || device_wants_headset(&e, k))
        dw = G.hs_w, dh = G.hs_h;
    const double s = fmin(1.0, fmin((double)dw / *w, (double)dh / *h));
    *w = (unsigned)(*w * s) & ~1u, *h = (unsigned)(*h * s) & ~1u;
}

static void start_stream(SCContentFilter *f, unsigned pw, unsigned ph, CGDirectDisplayID disp, CGRect target)
{
    SCStreamConfiguration *c = [SCStreamConfiguration new];
    c.width = pw, c.height = ph;
    c.minimumFrameInterval = CMTimeMake(1, G.fps);
    c.pixelFormat = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange; // (what the encoder takes without converting)
    c.colorMatrix = kCGDisplayStreamYCbCrMatrix_ITU_R_709_2;
    c.showsCursor = YES;
    c.queueDepth = 6; // (one buffer is kept for the resend of a still screen)
    c.scalesToFit = YES;
    if (@available(macOS 14.0, *))
        c.preservesAspectRatio = YES;
    SCStream *s = [[SCStream alloc] initWithFilter:f configuration:c delegate:g_capture];
    NSError *err = nil;
    if (![s addStreamOutput:g_capture type:SCStreamOutputTypeScreen sampleHandlerQueue:G.capq error:&err])
    {
        LOG("capture output: %s\n", err.localizedDescription.UTF8String);
        return;
    }
    G.stream = s;
    G.cap_w = pw, G.cap_h = ph, G.cap_display = disp, G.target = target;
    [s startCaptureWithCompletionHandler:^(NSError *e) {
        if (e)
        {
            LOG("capture failed: %s\n", e.localizedDescription.UTF8String);
            if (!CGPreflightScreenCaptureAccess())
                LOG("Screen Recording is not allowed for the app this runs in. System Settings -> Privacy & Security -> "
                    "Screen & System Audio Recording: turn on your terminal app (Terminal, iTerm...), then restart it.\n");
            dispatch_async(dispatch_get_main_queue(), ^{
                if (G.stream == s)
                    G.stream = nil;
            });
        }
        else
            LOG("capturing %ux%u px at up to %d fps\n", pw, ph, G.fps);
    }];
    os_unfair_lock_lock(&G.lock);
    if (G.last)
        CVPixelBufferRelease(G.last);
    G.last = NULL;
    os_unfair_lock_unlock(&G.lock);
}

static void stop_stream(void)
{
    SCStream *s = G.stream;
    G.stream = nil;
    if (!s)
        return;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    [s stopCaptureWithCompletionHandler:^(NSError *e) { dispatch_semaphore_signal(sem); }];
    dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC));
}

// (re)starts the capture of what we show: the virtual display (once it reports its new mode), a display or a window
static void restart_capture_try(int attempt)
{
    [SCShareableContent getShareableContentExcludingDesktopWindows:NO onScreenWindowsOnly:G.mirror != 2
                                                 completionHandler:^(SCShareableContent *content, NSError *err) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if (err || !content)
            {
                LOG("cannot list the screen content: %s\n", err.localizedDescription.UTF8String);
                if (!CGPreflightScreenCaptureAccess())
                    LOG("Screen Recording permission missing: System Settings -> Privacy & Security -> Screen & System Audio "
                        "Recording -> turn on your terminal app, restart it, run again.\n");
                G.restarting = 0;
                return;
            }
            if (G.mirror == 2)
            {
                SCWindow *best = nil;
                const unsigned long wid = strtoul(G.window_q, NULL, 10);
                for (SCWindow *w in content.windows)
                {
                    const BOOL hit = wid ? w.windowID == wid
                                         : ([w.owningApplication.applicationName localizedCaseInsensitiveContainsString:@(G.window_q)] ||
                                            [w.title localizedCaseInsensitiveContainsString:@(G.window_q)]);
                    if (hit && w.windowLayer == 0 && (!best || w.frame.size.width * w.frame.size.height > best.frame.size.width * best.frame.size.height))
                        best = w;
                }
                if (!best)
                {
                    LOG("no window matches '%s' (stereoview-display --list shows them)\n", G.window_q);
                    cleanup_and_exit(2);
                }
                SCContentFilter *f = [[SCContentFilter alloc] initWithDesktopIndependentWindow:best];
                float scale = 2;
                if (@available(macOS 14.0, *))
                    scale = f.pointPixelScale;
                unsigned pw = (unsigned)(best.frame.size.width * scale), ph = (unsigned)(best.frame.size.height * scale);
                fit_to_device(&pw, &ph);
                LOG("mirroring window %u '%s' (%s)\n", best.windowID, best.title.UTF8String ?: "", best.owningApplication.applicationName.UTF8String ?: "");
                start_stream(f, pw, ph, 0, best.frame);
                G.restarting = 0;
                return;
            }
            const CGDirectDisplayID want = G.mirror == 1 ? G.mirror_id : G.vd.displayID;
            SCDisplay *disp = nil;
            for (SCDisplay *d in content.displays)
                if (d.displayID == want)
                    disp = d;
            // (the virtual display: wait until it reports the new mode; macOS may give a 1x mode instead of the HiDPI one)
            CGDisplayModeRef vm = !G.mirror && disp ? CGDisplayCopyDisplayMode(want) : NULL;
            const int ready = disp && (G.mirror || (vm && (((unsigned)disp.width == G.vd_w && (unsigned)disp.height == G.vd_h) || attempt >= 10)));
            unsigned vpw = vm ? (unsigned)CGDisplayModeGetPixelWidth(vm) : 0, vph = vm ? (unsigned)CGDisplayModeGetPixelHeight(vm) : 0;
            if (vm)
                CGDisplayModeRelease(vm);
            if (!ready)
            {
                if (attempt < 30)
                    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 200 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ restart_capture_try(attempt + 1); });
                else
                {
                    LOG("display %u did not show up for capture\n", want);
                    G.restarting = 0;
                }
                return;
            }
            SCContentFilter *f = [[SCContentFilter alloc] initWithDisplay:disp excludingWindows:@[]];
            unsigned pw, ph;
            if (G.mirror)
            {
                CGDisplayModeRef m = CGDisplayCopyDisplayMode(want);
                pw = m ? (unsigned)CGDisplayModeGetPixelWidth(m) : (unsigned)disp.width;
                ph = m ? (unsigned)CGDisplayModeGetPixelHeight(m) : (unsigned)disp.height;
                if (m)
                    CGDisplayModeRelease(m);
                fit_to_device(&pw, &ph);
            }
            else
            {
                pw = vpw, ph = vph;
                if (pw != G.vd_pw || ph != G.vd_ph)
                    LOG("macOS gave the display %ux%u points = %ux%u pixels (asked %ux%u%s)\n", (unsigned)disp.width, (unsigned)disp.height, pw, ph, G.vd_w,
                        G.vd_h, G.vd_hidpi ? " HiDPI" : "");
            }
            start_stream(f, pw, ph, want, CGDisplayBounds(want));
            G.restarting = 0;
        });
    }];
}

static void restart_capture(void)
{
    if (G.restarting)
        return;
    if (!G.mirror && !G.vd)
        return;
    G.restarting = 1;
    stop_stream();
    restart_capture_try(0);
}

// ---- input from the device -------------------------------------------------------------------------------------------
static const uint8_t hid_to_mac[256] = {
    [4] = 0x00, [5] = 0x0B, [6] = 0x08, [7] = 0x02, [8] = 0x0E, [9] = 0x03, [10] = 0x05, [11] = 0x04, [12] = 0x22, [13] = 0x26,
    [14] = 0x28, [15] = 0x25, [16] = 0x2E, [17] = 0x2D, [18] = 0x1F, [19] = 0x23, [20] = 0x0C, [21] = 0x0F, [22] = 0x01, [23] = 0x11,
    [24] = 0x20, [25] = 0x09, [26] = 0x0D, [27] = 0x07, [28] = 0x10, [29] = 0x06, // a..z
    [30] = 0x12, [31] = 0x13, [32] = 0x14, [33] = 0x15, [34] = 0x17, [35] = 0x16, [36] = 0x1A, [37] = 0x1C, [38] = 0x19, [39] = 0x1D, // 1..0
    [40] = 0x24, [41] = 0x35, [42] = 0x33, [43] = 0x30, [44] = 0x31, [45] = 0x1B, [46] = 0x18, [47] = 0x21, [48] = 0x1E, [49] = 0x2A,
    [50] = 0x2A, [51] = 0x29, [52] = 0x27, [53] = 0x32, [54] = 0x2B, [55] = 0x2F, [56] = 0x2C, [57] = 0x39,
    [58] = 0x7A, [59] = 0x78, [60] = 0x63, [61] = 0x76, [62] = 0x60, [63] = 0x61, [64] = 0x62, [65] = 0x64, [66] = 0x65, [67] = 0x6D,
    [68] = 0x67, [69] = 0x6F, // F1..F12
    [73] = 0x72, [74] = 0x73, [75] = 0x74, [76] = 0x75, [77] = 0x77, [78] = 0x79, [79] = 0x7C, [80] = 0x7B, [81] = 0x7D, [82] = 0x7E,
    [83] = 0x47, [84] = 0x4B, [85] = 0x43, [86] = 0x4E, [87] = 0x45, [88] = 0x4C, [89] = 0x53, [90] = 0x54, [91] = 0x55, [92] = 0x56,
    [93] = 0x57, [94] = 0x58, [95] = 0x59, [96] = 0x5B, [97] = 0x5C, [98] = 0x52, [99] = 0x41, [100] = 0x0A, [103] = 0x51,
    [0xE0] = 0x3B, [0xE1] = 0x38, [0xE2] = 0x3A, [0xE3] = 0x37, [0xE4] = 0x3E, [0xE5] = 0x3C, [0xE6] = 0x3D, [0xE7] = 0x36,
};

static CGEventFlags mac_flags(uint32_t m)
{
    CGEventFlags f = 0;
    if (m & SV_KEYMOD_SHIFT)
        f |= kCGEventFlagMaskShift;
    if (m & SV_KEYMOD_CTRL)
        f |= kCGEventFlagMaskControl;
    if (m & SV_KEYMOD_ALT)
        f |= kCGEventFlagMaskAlternate;
    if (m & SV_KEYMOD_CMD)
        f |= kCGEventFlagMaskCommand;
    if (m & SV_KEYMOD_CAPS)
        f |= kCGEventFlagMaskAlphaShift;
    return f;
}

#define SV_EVENT_TAG 0x53560001 // (kCGEventSourceUserData of the events we inject)

static void post(CGEventRef e, uint32_t mods)
{
    if (!e)
        return;
    CGEventSetIntegerValueField(e, kCGEventSourceUserData, SV_EVENT_TAG);
    CGEventSetFlags(e, mac_flags(mods));
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

static void on_pointer(const sv_pointer_msg *m)
{
    if (!G.input_ok || CGRectIsEmpty(G.target))
        return;
    const CGRect r = G.target;
    const CGPoint p = CGPointMake(r.origin.x + fmin(fmax(m->x, 0), 0.9999) * r.size.width, r.origin.y + fmin(fmax(m->y, 0), 0.9999) * r.size.height);
    const int right = m->button == 1;
    const CGMouseButton b = right ? kCGMouseButtonRight : kCGMouseButtonLeft;
    CGEventRef e = NULL;
    switch (m->kind)
    {
    case SV_PTR_MOVE:
        post(CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, p, kCGMouseButtonLeft), m->modifiers);
        return;
    case SV_PTR_DOWN:
    {
        const double t = now_s();
        G.clicks = (t - G.last_down_t < 0.4 && hypot(p.x - G.last_down_p.x, p.y - G.last_down_p.y) < 10 && G.clicks < 3) ? G.clicks + 1 : 1;
        G.last_down_t = t, G.last_down_p = p;
        post(CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, p, b), m->modifiers);
        e = CGEventCreateMouseEvent(NULL, right ? kCGEventRightMouseDown : kCGEventLeftMouseDown, p, b);
        break;
    }
    case SV_PTR_DRAG:
        e = CGEventCreateMouseEvent(NULL, right ? kCGEventRightMouseDragged : kCGEventLeftMouseDragged, p, b);
        break;
    case SV_PTR_UP:
        e = CGEventCreateMouseEvent(NULL, right ? kCGEventRightMouseUp : kCGEventLeftMouseUp, p, b);
        break;
    case SV_PTR_SCROLL:
    {
        post(CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, p, kCGMouseButtonLeft), m->modifiers); // (scrolls what is under it)
        // picture pixels -> points; the content follows the fingers (positive wheel = content moves down / right)
        const double sy = G.cap_h ? r.size.height / G.cap_h : 1, sx = G.cap_w ? r.size.width / G.cap_w : 1;
        G.scroll_ry += m->dy * sy, G.scroll_rx += m->dx * sx;
        const int32_t dy = (int32_t)G.scroll_ry, dx = (int32_t)G.scroll_rx;
        G.scroll_ry -= dy, G.scroll_rx -= dx;
        if (dx || dy)
            post(CGEventCreateScrollWheelEvent2(NULL, kCGScrollEventUnitPixel, 2, dy, dx, 0), m->modifiers);
        return;
    }
    default:
        return;
    }
    if (e)
    {
        CGEventSetIntegerValueField(e, kCGMouseEventClickState, G.clicks ? G.clicks : 1);
        post(e, m->modifiers);
    }
}

static void on_key(const sv_key_msg *m)
{
    if (!G.input_ok || m->usage > 255 || G.demo == 2)
        return;

    const uint8_t kc = hid_to_mac[m->usage];
    if (!kc && m->usage != 4) // (0x00 is 'a')
        return;
    CGEventRef e = CGEventCreateKeyboardEvent(NULL, kc, m->down != 0);
    if (m->usage >= 0xE0 && e) // modifier keys: flags-changed events
        CGEventSetType(e, kCGEventFlagsChanged);
    post(e, m->modifiers);
}

static void on_message(void *user, uint16_t type, const void *p, uint32_t len)
{
    if (type == SV_MSG_POINTER && len >= sizeof(sv_pointer_msg))
    {
        sv_pointer_msg m;
        memcpy(&m, p, sizeof m);
        dispatch_async(dispatch_get_main_queue(), ^{ on_pointer(&m); });
    }
    else if (type == SV_MSG_KEY && len >= sizeof(sv_key_msg))
    {
        sv_key_msg m;
        memcpy(&m, p, sizeof m);
        dispatch_async(dispatch_get_main_queue(), ^{ on_key(&m); });
    }
}

static void announce_mode(void)
{
    sv_set_mode(G.sv, G.headset ? SV_MODE_HEADSET_SCREEN : SV_MODE_SCREEN, G.input_ok ? SV_MODEF_INPUT : 0);
}

static void check_input_permission(int ask)
{
    if (!G.input)
        return;
    const int ok = CGPreflightPostEventAccess();
    if (!ok && ask)
    {
        LOG("touch input needs Accessibility: System Settings -> Privacy & Security -> Accessibility -> turn on your "
            "terminal app (it is asked now). Until then the picture works, touches are ignored.\n");
        CGRequestPostEventAccess();
    }
    if (ok != G.input_ok)
    {
        G.input_ok = ok;
        if (ok)
            LOG("input from the device: on\n");
        announce_mode();
    }
}

// ---- pairing prompt (connection thread) ------------------------------------------------------------------------------
static int confirm_pair(void *user, const char *device, const char *code)
{
    fprintf(stderr, "\n[stereoview-display] Pair with '%s' over Wi-Fi?\n"
                    "    The device shows a code. Only if it is   %s   type y and Enter (anything else refuses): ",
            device, code);
    fflush(stderr);
    char line[32] = "";
    if (!fgets(line, sizeof line, stdin))
        return 0;
    return line[0] == 'y' || line[0] == 'Y';
}

// ---- main loop -------------------------------------------------------------------------------------------------------
static void tick(void)
{
    // a new HELLO (device connected, rotated, changed mode): resize the display / the capture
    uint32_t seq = 0;
    sv_get_hello2(G.sv, NULL, NULL, &seq);
    if (seq != G.hello_seq)
    {
        G.hello_seq = seq;
        if (G.mirror ? 1 : ensure_display())
            restart_capture();
        else if (!G.stream && !G.restarting)
            restart_capture();
    }
    if (G.mirror == 0 && G.vd && !CGRectEqualToRect(CGDisplayBounds(G.vd.displayID), G.target) && G.cap_display == G.vd.displayID)
        G.target = CGDisplayBounds(G.vd.displayID); // (the user moved the display in the arrangement)
    // still screen: resend the last picture when the link needs a keyframe, and twice after the content stopped
    // changing (the encoder's low-latency rate control sharpens a still picture over a few frames)
    os_unfair_lock_lock(&G.lock);
    CVPixelBufferRef pb = G.last;
    int resend = 0;
    if (pb && sv_wants_frame(G.sv))
        resend = 1;
    else if (pb && G.refines < 2 && now_s() - G.last_t > 0.2)
        resend = 1, G.refines++, G.last_t = now_s();
    if (resend)
        CVPixelBufferRetain(pb);
    os_unfair_lock_unlock(&G.lock);
    if (resend)
    {
        sv_send_frame_pixbuf(G.sv, pb, NULL);
        CVPixelBufferRelease(pb);
    }
}

// latency over the last interval (final: over the whole run): screen update -> captured (ScreenCaptureKit's display
// time), then submitted -> on the device's screen (the device's SHOWN; includes encode, link, decode, the next refresh)
static void stats(int final)
{
    static double p_cap_sum, p_e2e_sum;
    static unsigned long p_cap_n;
    static unsigned long long p_shown;
    sv_stats st;
    sv_get_stats(G.sv, &st);
    os_unfair_lock_lock(&G.lock);
    const double cs = G.cap_lat_sum;
    const unsigned long cn = G.cap_lat_n;
    os_unfair_lock_unlock(&G.lock);
    const double es = st.e2e_ms_avg * st.frames_shown;
    const double cap = final ? (cn ? cs / cn : 0) : (cn > p_cap_n ? (cs - p_cap_sum) / (cn - p_cap_n) : 0);
    const double e2e = final ? st.e2e_ms_avg : (st.frames_shown > p_shown ? (es - p_e2e_sum) / (st.frames_shown - p_shown) : 0);
    p_cap_sum = cs, p_cap_n = cn, p_e2e_sum = es, p_shown = st.frames_shown;
    char line[256];
    snprintf(line, sizeof line, "%s | captured %llu, sent %llu, shown %llu | %s capture %.1f ms + encode->shown %.1f ms = %.1f ms (max e2e %.0f)",
             st.connected ? st.link : "no device", (unsigned long long)atomic_load(&G.frames_cap), (unsigned long long)st.frames_sent,
             (unsigned long long)st.frames_shown, final ? "run avg" : "last 5 s", cap, e2e, cap + e2e, st.e2e_ms_max);
    if (G.verbose || final)
        LOG("%s\n", line);
    if (G.info)
        G.info.title = [NSString stringWithFormat:@"%s", line];
}

static void cleanup_and_exit(int code)
{
    static int once;
    if (once++)
        _exit(code);
    stats(1);
    stop_stream();
    remove_display();
    os_unfair_lock_lock(&G.lock);
    if (G.last)
        CVPixelBufferRelease(G.last);
    G.last = NULL;
    os_unfair_lock_unlock(&G.lock);
    if (G.sv)
        sv_close(G.sv);
    G.sv = NULL;
    exit(code);
}

// --demo: a window on the virtual display with moving content, a clock and a click counter (loopback tests, latency)
@interface DemoView : NSView
@property int clicks;
@property NSPoint lastClick;
@end
@implementation DemoView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }
- (void)mouseDown:(NSEvent *)e
{
    self.clicks++;
    self.lastClick = [self convertPoint:e.locationInWindow fromView:nil];
    LOG("demo window: click %d at %.0f,%.0f (click count %ld, t %.2f)\n", self.clicks, self.lastClick.x, self.lastClick.y, (long)e.clickCount, fmod(now_s(), 1000));
}
- (void)mouseUp:(NSEvent *)e
{
    const NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    if (fabs(p.x - self.lastClick.x) > 5)
        LOG("demo window: dragged from %.0f,%.0f to %.0f,%.0f\n", self.lastClick.x, self.lastClick.y, p.x, p.y);
}
- (void)rightMouseDown:(NSEvent *)e { LOG("demo window: right click\n"); }
- (void)scrollWheel:(NSEvent *)e { LOG("demo window: scroll %.1f,%.1f\n", e.scrollingDeltaX, e.scrollingDeltaY); }
- (void)keyDown:(NSEvent *)e { LOG("demo window: key '%s' (code %u)\n", e.characters.UTF8String, e.keyCode); }
- (BOOL)acceptsFirstResponder { return YES; }
- (void)drawRect:(NSRect)r
{
    const NSRect b = self.bounds;
    [[NSColor colorWithCalibratedRed:0.12 green:0.13 blue:0.16 alpha:1] setFill];
    NSRectFill(b);
    [[NSColor colorWithCalibratedWhite:0.3 alpha:1] setFill];
    for (CGFloat x = 0; x < b.size.width; x += 50)
        NSRectFill(NSMakeRect(x, 0, 1, b.size.height));
    for (CGFloat y = 0; y < b.size.height; y += 50)
        NSRectFill(NSMakeRect(0, y, b.size.width, 1));
    const double t = now_s();
    const CGFloat x = fmod(t * 300, b.size.width);
    [[NSColor systemRedColor] setFill];
    NSRectFill(NSMakeRect(x, 0, 12, b.size.height));
    [[NSColor systemYellowColor] setFill];
    [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(self.lastClick.x - 15, self.lastClick.y - 15, 30, 30)] fill];
    NSString *txt = [NSString stringWithFormat:@"StereoView demo  %.3f s   clicks %d", fmod(t, 1000), self.clicks];
    [txt drawAtPoint:NSMakePoint(20, 20) withAttributes:@{NSFontAttributeName : [NSFont monospacedDigitSystemFontOfSize:28 weight:NSFontWeightMedium],
                                                          NSForegroundColorAttributeName : NSColor.whiteColor}];
    [@"The quick brown fox jumps over the lazy dog. 0123456789" drawAtPoint:NSMakePoint(20, 70)
                                                              withAttributes:@{NSFontAttributeName : [NSFont systemFontOfSize:13],
                                                                               NSForegroundColorAttributeName : NSColor.lightGrayColor}];
}
@end

@interface DemoWindow : NSWindow
@end
@implementation DemoWindow
- (BOOL)canBecomeKeyWindow { return YES; }
@end

// --demo: our injected keys are caught by a session event tap, logged and swallowed, so a test never types into the
// app in front
static CGEventRef demo_tap(CGEventTapProxy proxy, CGEventType type, CGEventRef e, void *u)
{
    if ((type == kCGEventKeyDown || type == kCGEventKeyUp || type == kCGEventFlagsChanged) &&
        CGEventGetIntegerValueField(e, kCGEventSourceUserData) == SV_EVENT_TAG)
    {
        LOG("demo: injected key %s, mac key code %lld, flags %llx (swallowed)\n", type == kCGEventKeyDown ? "down" : type == kCGEventKeyUp ? "up" : "flags",
            CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode), (unsigned long long)CGEventGetFlags(e));
        return NULL;
    }
    return e;
}

static void install_demo_tap(void)
{
    CFMachPortRef tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault,
                                         CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp) | CGEventMaskBit(kCGEventFlagsChanged), demo_tap, NULL);
    if (!tap)
    {
        LOG("demo: no event tap (Accessibility / Input Monitoring?): key injection is off in --demo\n");
        G.demo = 2; // (keys dropped, see on_key)
        return;
    }
    CFRunLoopSourceRef src = CFMachPortCreateRunLoopSource(NULL, tap, 0);
    CFRunLoopAddSource(CFRunLoopGetMain(), src, kCFRunLoopCommonModes);
    CGEventTapEnable(tap, true);
}

static void show_demo(void)
{
    if (!G.demo || !G.vd)
        return;
    NSRect fr = NSZeroRect;
    for (NSScreen *sc in NSScreen.screens)
        if ([sc.deviceDescription[@"NSScreenNumber"] unsignedIntValue] == G.vd.displayID)
            fr = sc.visibleFrame; // (below its menu bar)
    if (NSIsEmptyRect(fr))
        return;
    if (!G.demo_win)
    {
        G.demo_win = [[DemoWindow alloc] initWithContentRect:fr styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
        G.demo_win.releasedWhenClosed = NO;
        G.demo_win.level = NSFloatingWindowLevel;
        G.demo_win.contentView = [DemoView new];
        NSTimer *tm = [NSTimer timerWithTimeInterval:1.0 / 60 repeats:YES block:^(NSTimer *t) { G.demo_win.contentView.needsDisplay = YES; }];
        [NSRunLoop.mainRunLoop addTimer:tm forMode:NSRunLoopCommonModes];
    }
    [G.demo_win setFrame:fr display:YES];
    [G.demo_win orderFrontRegardless];
    [G.demo_win makeKeyWindow];
    [G.demo_win makeFirstResponder:G.demo_win.contentView];
}

@interface MenuTarget : NSObject
@end
@implementation MenuTarget
- (void)quit:(id)sender { cleanup_and_exit(0); }
@end

static void list_everything(void)
{
    printf("Displays (for --mirror ID):\n");
    CGDirectDisplayID ids[16];
    uint32_t n = 0;
    CGGetActiveDisplayList(16, ids, &n);
    for (uint32_t i = 0; i < n; ++i)
    {
        const CGRect b = CGDisplayBounds(ids[i]);
        printf("  %u%s  %.0fx%.0f points at %.0f,%.0f\n", ids[i], CGDisplayIsMain(ids[i]) ? " (main)" : "", b.size.width, b.size.height, b.origin.x, b.origin.y);
    }
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    [SCShareableContent getShareableContentExcludingDesktopWindows:YES onScreenWindowsOnly:YES completionHandler:^(SCShareableContent *c, NSError *err) {
        printf("Windows (for --window ID or a name):\n");
        if (err)
            printf("  (cannot list: %s; Screen Recording permission?)\n", err.localizedDescription.UTF8String);
        for (SCWindow *w in c.windows)
            if (w.windowLayer == 0 && w.frame.size.width > 100)
                printf("  %u  %s — %s  (%.0fx%.0f)\n", w.windowID, w.owningApplication.applicationName.UTF8String ?: "?", w.title.UTF8String ?: "",
                       w.frame.size.width, w.frame.size.height);
        dispatch_semaphore_signal(sem);
    }];
    dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
    sv_wifi_transport(&(sv_wifi_config){0});
    usleep(1500000);
    sv_wifi_device d[16];
    const int k = sv_wifi_devices(d, 16);
    printf("StereoView devices on the network:%s\n", k ? "" : " none (app open? same Wi-Fi?)");
    for (int i = 0; i < k; ++i)
        printf("  %s  id %s  %s:%d  %s\n", d[i].name, d[i].id, d[i].host, d[i].port, d[i].paired ? "paired" : "not paired (--pair)");
}

static void usage(void)
{
    fprintf(stderr,
            "usage: stereoview-display [options]\n"
            "  (default)          a virtual display sized for the connected device (Screen mode: tablet / phone as a monitor)\n"
            "  --headset [WxH]    a virtual screen for the phone in a VR viewer (default 1920x1080 points)\n"
            "  --size WxH         force the virtual display size (points)\n"
            "  --hidpi | --no-hidpi   HiDPI (2x) or not (default: HiDPI when the device's screen is 2x or 3x; headset: not)\n"
            "  --mirror [main|ID] mirror an existing display instead      --window ID|NAME  mirror one window\n"
            "  --list             displays, windows and StereoView devices on the network\n"
            "  --pair [NAME]      pair with a device over Wi-Fi (both show a code to compare)\n"
            "  --forget NAME|all  forget a Wi-Fi pairing\n"
            "  --no-wifi --no-usb --no-input --no-menu   --fps N (60)  --bitrate KBPS (20000)  --seconds N  -v\n"
            "  --demo             (tests) a moving test window on the virtual display that logs the clicks it gets\n");
}

int main(int argc, char **argv)
{
    @autoreleasepool
    {
        for (int i = 1; i < argc; ++i)
        {
            const char *a = argv[i], *nx = i + 1 < argc ? argv[i + 1] : NULL;
            if (!strcmp(a, "--headset"))
            {
                G.headset = 1;
                if (nx && sscanf(nx, "%ux%u", &G.hs_w, &G.hs_h) == 2)
                    ++i;
            }
            else if (!strcmp(a, "--size") && nx && sscanf(nx, "%ux%u", &G.force_w, &G.force_h) == 2)
                ++i;
            else if (!strcmp(a, "--hidpi"))
                G.hidpi = 1;
            else if (!strcmp(a, "--no-hidpi"))
                G.hidpi = 0;
            else if (!strcmp(a, "--mirror"))
            {
                G.mirror = 1, G.mirror_id = CGMainDisplayID();
                if (nx && nx[0] != '-')
                    G.mirror_id = strcmp(nx, "main") ? (CGDirectDisplayID)strtoul(nx, NULL, 10) : CGMainDisplayID(), ++i;
            }
            else if (!strcmp(a, "--window") && nx)
                G.mirror = 2, snprintf(G.window_q, sizeof G.window_q, "%s", nx), ++i;
            else if (!strcmp(a, "--pair"))
            {
                G.pair = 1;
                if (nx && nx[0] != '-')
                    snprintf(G.device, sizeof G.device, "%s", nx), ++i;
            }
            else if (!strcmp(a, "--device") && nx)
                snprintf(G.device, sizeof G.device, "%s", nx), ++i;
            else if (!strcmp(a, "--forget") && nx)
            {
                printf("forgot %d pairing(s)\n", sv_wifi_forget(nx));
                return 0;
            }
            else if (!strcmp(a, "--list"))
            {
                list_everything();
                return 0;
            }
            else if (!strcmp(a, "--no-wifi"))
                G.wifi = 0;
            else if (!strcmp(a, "--no-usb"))
                G.usb = 0;
            else if (!strcmp(a, "--no-input"))
                G.input = 0;
            else if (!strcmp(a, "--no-menu"))
                G.menu = 0;
            else if (!strcmp(a, "--fps") && nx)
                G.fps = atoi(nx), ++i;
            else if (!strcmp(a, "--bitrate") && nx)
                G.bitrate = atoi(nx), ++i;
            else if (!strcmp(a, "--seconds") && nx)
                G.seconds = atoi(nx), ++i;
            else if (!strcmp(a, "--demo"))
                G.demo = 1;
            else if (!strcmp(a, "-v") || !strcmp(a, "--verbose"))
                G.verbose = 1;
            else
            {
                usage();
                return strcmp(a, "--help") && strcmp(a, "-h") ? 2 : 0;
            }
        }
        if (G.fps <= 0 || G.fps > 120)
            G.fps = 60;
        if (!G.mirror && !objc_getClass("CGVirtualDisplay"))
        {
            LOG("this macOS has no CGVirtualDisplay (private API): use --mirror or --window\n");
            return 1;
        }
        [NSApplication sharedApplication];
        if (G.demo)
            install_demo_tap();
        [NSApp setActivationPolicy:G.menu || G.demo ? NSApplicationActivationPolicyAccessory : NSApplicationActivationPolicyProhibited];
        g_capture = [Capture new];
        G.capq = dispatch_queue_create("sv.capture", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));

        sv_config c = {0};
        c.fps = G.fps;
        c.bitrate_kbps = G.bitrate;
        c.layout = SV_LAYOUT_MONO;
        c.verbose = G.verbose;
        c.on_message = on_message;
        c.no_usb = !G.usb;
        if (G.wifi)
        {
            NSString *host = NSHost.currentHost.localizedName;
            sv_wifi_config w = {.name = host.UTF8String, .pair = G.pair, .device = G.device, .confirm = confirm_pair, .verbose = 1};
            c.transport = sv_wifi_transport(&w);
        }
        G.sv = sv_open(&c);
        check_input_permission(1);
        announce_mode();
        if (!CGPreflightScreenCaptureAccess())
        {
            LOG("Screen Recording permission is needed (asked now): System Settings -> Privacy & Security -> Screen & System "
                "Audio Recording -> turn on your terminal app, then restart the terminal.\n");
            CGRequestScreenCaptureAccess();
        }

        for (int sig = 1; sig < NSIG; ++sig)
            if (sig == SIGINT || sig == SIGTERM || sig == SIGHUP)
            {
                signal(sig, SIG_IGN);
                dispatch_source_t s = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, (uintptr_t)sig, 0, dispatch_get_main_queue());
                dispatch_source_set_event_handler(s, ^{ cleanup_and_exit(0); });
                dispatch_resume(s);
                objc_setAssociatedObject(NSApp, (void *)(intptr_t)sig, (id)s, OBJC_ASSOCIATION_RETAIN);
            }

        if (G.menu)
        {
            G.item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
            G.item.button.title = @"SV";
            NSMenu *m = [NSMenu new];
            G.info = [[NSMenuItem alloc] initWithTitle:@"waiting for a device" action:nil keyEquivalent:@""];
            [m addItem:G.info];
            [m addItem:NSMenuItem.separatorItem];
            static MenuTarget *mt;
            mt = [MenuTarget new];
            NSMenuItem *q = [[NSMenuItem alloc] initWithTitle:@"Quit stereoview-display (removes the display)" action:@selector(quit:) keyEquivalent:@"q"];
            q.target = mt;
            [m addItem:q];
            G.item.menu = m;
        }

        if (G.headset || G.force_w)
        {
            if (ensure_display())
                restart_capture();
        }
        else if (G.mirror)
            restart_capture();
        LOG("%s; waiting for the StereoView app (USB%s)%s. Ctrl-C quits and removes the display.\n",
            G.mirror == 2 ? "mirroring a window" : G.mirror ? "mirroring a display" : G.headset ? "headset virtual screen" : "virtual display for the device",
            G.wifi ? (G.pair ? ", or Wi-Fi: pairing" : ", or Wi-Fi: paired devices") : "", G.input ? "" : ", input off");

        dispatch_source_t t = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        dispatch_source_set_timer(t, DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC, 5 * NSEC_PER_MSEC);
        __block double last_stats = now_s(), last_perm = now_s();
        const double t0 = now_s();
        dispatch_source_set_event_handler(t, ^{
            tick();
            const double n = now_s();
            if (n - last_stats > 5)
                last_stats = n, stats(0);
            if (n - last_perm > 3)
                last_perm = n, check_input_permission(0);
            if (G.seconds && n - t0 > G.seconds)
                cleanup_and_exit(0);
        });
        dispatch_resume(t);
        [NSApp run];
    }
    return 0;
}
