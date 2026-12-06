// StereoView over Wi-Fi (macOS side): Bonjour discovery of the app (_stereoview._tcp), the pairing handshake and the
// sealed link of ../common/sv_protocol.h, as an sv_transport for the sender:
//
//   sv_wifi_config w = {.pair = 1, .confirm = ask_user};
//   sv_config c = {.transport = sv_wifi_transport(&w)};
//   sv_ctx *sv = sv_open(&c);
//
// Without .pair it only connects to devices paired before. Pairings are kept in
// ~/Library/Application Support/StereoView/pairings (one line per device: id, key, name; mode 0600).
#ifndef SV_WIFI_H
#define SV_WIFI_H
#include "sv_sender.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    const char *name;   /* this Mac's name as the device shows it (default: the host name) */
    int pair;           /* 1: also connect to unpaired devices and pair with them (needs confirm) */
    const char *device; /* only the device whose name contains this text (case-insensitive) or whose id starts with it */
    /* pairing: show `code` and ask the user whether the device shows the same; 1 = accept. Blocking, called on the
     * connection thread. NULL refuses every pairing. */
    int (*confirm)(void *user, const char *device, const char *code);
    void *user;
    int verbose;
} sv_wifi_config;

/* Starts browsing (once per process) and returns the transport; the config is copied. */
const sv_transport *sv_wifi_transport(const sv_wifi_config *cfg);

typedef struct
{
    char name[64];
    char id[33]; /* hex, "" if its TXT record has none */
    char host[256];
    int port;
    int paired;
} sv_wifi_device;
/* The devices seen on the network now (browsing must have run for a moment). Returns the count. */
int sv_wifi_devices(sv_wifi_device *out, int max);
/* Forgets the pairing with the device whose id or name starts with `which` ("all": every one). Returns how many. */
int sv_wifi_forget(const char *which);

#ifdef __cplusplus
}
#endif
#endif
