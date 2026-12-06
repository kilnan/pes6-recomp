// Minimal usbmuxd client (macOS): TCP to an app on a USB-connected iPhone, no network setup.
#ifndef SV_USBMUX_H
#define SV_USBMUX_H
#ifdef __cplusplus
extern "C" {
#endif
// Fills ids with the usbmux device ids of the USB-attached devices; returns the count, -1 if usbmuxd is unreachable.
int usbmux_list_devices(int *ids, int max);
// A connected socket to `port` on the device, or -1 (device gone, or nothing listening there).
int usbmux_connect(int device_id, int port);
#ifdef __cplusplus
}
#endif
#endif
