// Minimal usbmuxd client: list the USB-attached iOS devices and open a TCP tunnel to a port on one of them
// (the approach of peertalk). Protocol: on the unix socket /var/run/usbmuxd, a 16-byte header
// (u32 total length, u32 version = 1, u32 message = 8 "plist", u32 tag) + an XML plist; the reply has the same form.
// After a successful "Connect" the same socket carries the device port's raw TCP stream.
#include "usbmux.h"
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int mux_socket(void)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_un a = {0};
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, "/var/run/usbmuxd", sizeof(a.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0)
    {
        close(fd);
        return -1;
    }
    struct timeval tv = {2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}

static int io_all(int fd, void *p, size_t n, int wr)
{
    uint8_t *b = p;
    while (n)
    {
        ssize_t k = wr ? write(fd, b, n) : read(fd, b, n);
        if (k <= 0)
            return -1;
        b += k, n -= (size_t)k;
    }
    return 0;
}

static int mux_send(int fd, CFDictionaryRef d, uint32_t tag)
{
    CFDataRef x = CFPropertyListCreateData(NULL, d, kCFPropertyListXMLFormat_v1_0, 0, NULL);
    if (!x)
        return -1;
    uint32_t h[4] = {(uint32_t)(16 + CFDataGetLength(x)), 1, 8, tag};
    int r = io_all(fd, h, 16, 1) || io_all(fd, (void *)CFDataGetBytePtr(x), (size_t)CFDataGetLength(x), 1) ? -1 : 0;
    CFRelease(x);
    return r;
}

static CFDictionaryRef mux_recv(int fd)
{
    uint32_t h[4];
    if (io_all(fd, h, 16, 0) || h[0] < 16 || h[0] > (1u << 24))
        return NULL;
    size_t n = h[0] - 16;
    uint8_t *b = malloc(n);
    if (!b || io_all(fd, b, n, 0))
    {
        free(b);
        return NULL;
    }
    CFDataRef x = CFDataCreateWithBytesNoCopy(NULL, b, (CFIndex)n, kCFAllocatorNull);
    CFPropertyListRef pl = CFPropertyListCreateWithData(NULL, x, kCFPropertyListImmutable, NULL, NULL);
    CFRelease(x);
    free(b);
    if (pl && CFGetTypeID(pl) != CFDictionaryGetTypeID())
    {
        CFRelease(pl);
        return NULL;
    }
    return pl;
}

static CFMutableDictionaryRef mux_msg(const char *type)
{
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFStringRef t = CFStringCreateWithCString(NULL, type, kCFStringEncodingUTF8);
    CFDictionarySetValue(d, CFSTR("MessageType"), t);
    CFDictionarySetValue(d, CFSTR("ClientVersionString"), CFSTR("stereoview-1"));
    CFDictionarySetValue(d, CFSTR("ProgName"), CFSTR("stereoview"));
    CFRelease(t);
    return d;
}

static int dict_int(CFDictionaryRef d, CFStringRef k, int def)
{
    CFNumberRef n = d ? CFDictionaryGetValue(d, k) : NULL;
    int v = def;
    if (n && CFGetTypeID(n) == CFNumberGetTypeID())
        CFNumberGetValue(n, kCFNumberIntType, &v);
    return v;
}

int usbmux_list_devices(int *ids, int max)
{
    int fd = mux_socket();
    if (fd < 0)
        return -1;
    CFMutableDictionaryRef m = mux_msg("ListDevices");
    int n = 0;
    if (mux_send(fd, m, 1) == 0)
    {
        CFDictionaryRef r = mux_recv(fd);
        CFArrayRef list = r ? CFDictionaryGetValue(r, CFSTR("DeviceList")) : NULL;
        if (list && CFGetTypeID(list) == CFArrayGetTypeID())
            for (CFIndex i = 0; i < CFArrayGetCount(list) && n < max; ++i)
            {
                CFDictionaryRef dev = CFArrayGetValueAtIndex(list, i);
                CFDictionaryRef props = CFDictionaryGetValue(dev, CFSTR("Properties"));
                CFStringRef ct = props ? CFDictionaryGetValue(props, CFSTR("ConnectionType")) : NULL;
                if (ct && CFStringCompare(ct, CFSTR("USB"), 0) != kCFCompareEqualTo)
                    continue; // (network-paired devices are listed too: USB only)
                ids[n++] = dict_int(dev, CFSTR("DeviceID"), -1);
            }
        if (r)
            CFRelease(r);
    }
    CFRelease(m);
    close(fd);
    return n;
}

int usbmux_connect(int device_id, int port)
{
    int fd = mux_socket();
    if (fd < 0)
        return -1;
    CFMutableDictionaryRef m = mux_msg("Connect");
    int pn = ((port & 0xFF) << 8) | ((port >> 8) & 0xFF); // the port in network byte order, as an integer
    CFNumberRef did = CFNumberCreate(NULL, kCFNumberIntType, &device_id), pnum = CFNumberCreate(NULL, kCFNumberIntType, &pn);
    CFDictionarySetValue(m, CFSTR("DeviceID"), did);
    CFDictionarySetValue(m, CFSTR("PortNumber"), pnum);
    CFRelease(did);
    CFRelease(pnum);
    int result = -1;
    if (mux_send(fd, m, 2) == 0)
    {
        CFDictionaryRef r = mux_recv(fd);
        result = dict_int(r, CFSTR("Number"), -1); // 0 = connected, 3 = connection refused (app not listening)
        if (r)
            CFRelease(r);
    }
    CFRelease(m);
    if (result != 0)
    {
        close(fd);
        return -1;
    }
    struct timeval tv = {0, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}
