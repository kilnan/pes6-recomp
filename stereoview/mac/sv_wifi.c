// See sv_wifi.h and the handshake in ../common/sv_protocol.h.
#include "sv_wifi.h"
#include "sv_crypto.h"
#include <dns_sd.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAXDEV 16
typedef struct
{
    char name[64];
    uint32_t ifindex;
    int present;
} bentry;

static struct
{
    pthread_mutex_t lock;
    pthread_t thread;
    int started;
    sv_wifi_config cfg;
    char name[32];
    char device[64];
    bentry dev[MAXDEV];
    char refused_id[33];
    uint64_t refused_until;
    sv_transport tr;
} W = {.lock = PTHREAD_MUTEX_INITIALIZER};

typedef struct
{
    svc_dir tx, rx; // Mac -> phone, phone -> Mac
} wlink;

// ---- small helpers ---------------------------------------------------------------------------------------------------
static void hex(const uint8_t *p, size_t n, char *out)
{
    for (size_t i = 0; i < n; ++i)
        snprintf(out + 2 * i, 3, "%02x", p[i]);
}
static int unhex(const char *s, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        if (sscanf(s + 2 * i, "%2hhx", &out[i]) != 1)
            return -1;
    return 0;
}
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
static int send_plain(int fd, uint16_t type, const void *p, uint32_t n)
{
    sv_header h = {SV_MAGIC, SV_VERSION, type, n};
    return write_all(fd, &h, sizeof h) || write_all(fd, p, n) ? -1 : 0;
}
// reads one message of `type` with exactly `n` payload bytes, waiting up to `secs`. Other small messages before it are
// skipped (on a loopback link the app sends its plain HELLO first).
static int recv_plain(int fd, uint16_t type, void *p, uint32_t n, int secs)
{
    struct timeval tv = {secs, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    for (int skip = 0; skip < 8; ++skip)
    {
        sv_header h;
        if (read_all(fd, &h, sizeof h) || h.magic != SV_MAGIC)
            return -1;
        if (h.type == type)
            return h.length == n ? read_all(fd, p, n) : -1;
        uint8_t junk[512];
        if (h.length > sizeof junk || (h.length && read_all(fd, junk, h.length)))
            return -1;
    }
    return -1;
}
static uint64_t now_s(void) { return (uint64_t)time(NULL); }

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
            r = poll(&p, 1, 2000) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &l) == 0 && err == 0 ? 0 : -1;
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
    if (fd >= 0)
    {
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    }
    return fd;
}

// ---- pairing store ---------------------------------------------------------------------------------------------------
static void store_dir(char *out, size_t n)
{
    const char *home = getenv("HOME");
    snprintf(out, n, "%s/Library/Application Support/StereoView", home ? home : "/tmp");
    mkdir(out, 0700);
}

static void mac_id(uint8_t id[16])
{
    char path[1024], line[64] = "";
    store_dir(path, sizeof path);
    strlcat(path, "/identity", sizeof path);
    FILE *f = fopen(path, "r");
    if (f)
    {
        const int ok = fgets(line, sizeof line, f) && strlen(line) >= 32 && unhex(line, id, 16) == 0;
        fclose(f);
        if (ok)
            return;
    }
    arc4random_buf(id, 16);
    hex(id, 16, line);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0)
    {
        dprintf(fd, "%s\n", line);
        close(fd);
    }
}

// finds the key for `idhex`; returns 1 if found
static int store_get(const char *idhex, uint8_t key[32])
{
    char path[1024], line[512];
    store_dir(path, sizeof path);
    strlcat(path, "/pairings", sizeof path);
    FILE *f = fopen(path, "r");
    int found = 0;
    while (f && !found && fgets(line, sizeof line, f))
        if (strlen(line) > 32 + 1 + 64 && !strncmp(line, idhex, 32) && line[32] == ' ')
            found = unhex(line + 33, key, 32) == 0;
    if (f)
        fclose(f);
    return found;
}

// rewrites the store without the entries `drop` selects, then appends `add` (a full line) if given
static int store_rewrite(const char *which, const char *add)
{
    char path[1024], tmp[1100], line[512];
    store_dir(path, sizeof path);
    strlcat(path, "/pairings", sizeof path);
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(path, "r");
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
    {
        if (f)
            fclose(f);
        return -1;
    }
    int dropped = 0;
    const size_t wl = which ? strlen(which) : 0;
    while (f && fgets(line, sizeof line, f))
    {
        if (strlen(line) < 32 + 1 + 64 + 1)
            continue;
        const char *name = line + 32 + 1 + 64 + 1;
        const int drop = which && (!strcmp(which, "all") || !strncasecmp(line, which, wl) || !strncasecmp(name, which, wl));
        if (drop)
            dropped++;
        else
            dprintf(fd, "%s", line);
    }
    if (f)
        fclose(f);
    if (add)
        dprintf(fd, "%s\n", add);
    close(fd);
    rename(tmp, path);
    return dropped;
}

int sv_wifi_forget(const char *which)
{
    pthread_mutex_lock(&W.lock);
    const int n = which && *which ? store_rewrite(which, NULL) : 0;
    pthread_mutex_unlock(&W.lock);
    return n;
}

static void store_put(const char *idhex, const uint8_t key[32], const char *name)
{
    char line[256], kh[65];
    hex(key, 32, kh);
    snprintf(line, sizeof line, "%s %s %s", idhex, kh, name);
    for (char *c = line; *c; ++c)
        if (*c == '\n' || *c == '\r')
            *c = ' ';
    pthread_mutex_lock(&W.lock);
    store_rewrite(idhex, line);
    pthread_mutex_unlock(&W.lock);
}

// ---- Bonjour ---------------------------------------------------------------------------------------------------------
static void DNSSD_API browse_cb(DNSServiceRef ref, DNSServiceFlags flags, uint32_t ifindex, DNSServiceErrorType err, const char *name,
                                const char *type, const char *domain, void *ctx)
{
    if (err != kDNSServiceErr_NoError)
        return;
    pthread_mutex_lock(&W.lock);
    int slot = -1;
    for (int i = 0; i < MAXDEV; ++i)
        if (W.dev[i].present && !strcmp(W.dev[i].name, name))
            slot = i;
    if (flags & kDNSServiceFlagsAdd)
    {
        for (int i = 0; i < MAXDEV && slot < 0; ++i)
            if (!W.dev[i].present)
                slot = i;
        if (slot >= 0)
        {
            snprintf(W.dev[slot].name, sizeof W.dev[slot].name, "%s", name);
            W.dev[slot].ifindex = ifindex;
            W.dev[slot].present = 1;
        }
    }
    else if (slot >= 0)
        W.dev[slot].present = 0;
    pthread_mutex_unlock(&W.lock);
}

static void *browse_thread(void *a)
{
    for (;;)
    {
        DNSServiceRef ref = NULL;
        if (DNSServiceBrowse(&ref, 0, 0, SV_BONJOUR_TYPE, NULL, browse_cb, NULL) != kDNSServiceErr_NoError)
        {
            sleep(2);
            continue;
        }
        const int fd = DNSServiceRefSockFD(ref);
        for (;;)
        {
            struct pollfd p = {fd, POLLIN, 0};
            const int r = poll(&p, 1, 1000);
            if (r < 0 && errno != EINTR)
                break;
            if (r > 0 && DNSServiceProcessResult(ref) != kDNSServiceErr_NoError)
                break;
        }
        DNSServiceRefDeallocate(ref);
        sleep(1);
    }
    return NULL;
}

typedef struct
{
    int done;
    char host[256];
    int port;
    char id[33];
} resolved;

static void DNSSD_API resolve_cb(DNSServiceRef ref, DNSServiceFlags flags, uint32_t ifindex, DNSServiceErrorType err, const char *fullname,
                                 const char *host, uint16_t port, uint16_t txtlen, const unsigned char *txt, void *ctx)
{
    resolved *r = ctx;
    r->done = 1;
    if (err != kDNSServiceErr_NoError)
        return;
    snprintf(r->host, sizeof r->host, "%s", host);
    r->port = ntohs(port);
    uint8_t vl = 0;
    const void *v = TXTRecordGetValuePtr(txtlen, txt, "id", &vl);
    if (v && vl == 32)
    {
        memcpy(r->id, v, 32);
        r->id[32] = 0;
        for (char *c = r->id; *c; ++c)
            if (*c >= 'A' && *c <= 'F')
                *c = (char)(*c - 'A' + 'a');
    }
}

static int resolve(const char *name, uint32_t ifindex, resolved *out)
{
    memset(out, 0, sizeof *out);
    DNSServiceRef ref = NULL;
    if (DNSServiceResolve(&ref, 0, ifindex, name, SV_BONJOUR_TYPE, "local.", resolve_cb, out) != kDNSServiceErr_NoError)
        return -1;
    const int fd = DNSServiceRefSockFD(ref);
    for (int i = 0; i < 20 && !out->done; ++i)
    {
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, 100) > 0)
            DNSServiceProcessResult(ref);
    }
    DNSServiceRefDeallocate(ref);
    return out->done && out->host[0] ? 0 : -1;
}

int sv_wifi_devices(sv_wifi_device *out, int max)
{
    bentry dev[MAXDEV];
    pthread_mutex_lock(&W.lock);
    memcpy(dev, W.dev, sizeof dev);
    pthread_mutex_unlock(&W.lock);
    int n = 0;
    for (int i = 0; i < MAXDEV && n < max; ++i)
    {
        resolved r;
        if (!dev[i].present || resolve(dev[i].name, dev[i].ifindex, &r))
            continue;
        sv_wifi_device *d = &out[n++];
        memset(d, 0, sizeof *d);
        snprintf(d->name, sizeof d->name, "%s", dev[i].name);
        snprintf(d->id, sizeof d->id, "%s", r.id);
        snprintf(d->host, sizeof d->host, "%s", r.host);
        d->port = r.port;
        uint8_t k[32];
        d->paired = r.id[0] && store_get(r.id, k);
    }
    return n;
}

// ---- handshake (Mac side) --------------------------------------------------------------------------------------------
#pragma pack(push, 1)
typedef struct
{
    uint8_t id[16];
    char name[32];
    uint8_t commit[32];
} auth1;
typedef struct
{
    uint8_t id[16];
    char name[32];
    uint8_t pub[32], nonce[16];
    uint32_t flags;
} auth2;
typedef struct
{
    uint8_t pub[32], nonce[16];
    uint32_t flags;
} auth3;
typedef struct
{
    uint32_t accept;
    uint8_t proof[32];
} auth4;
#pragma pack(pop)

// runs the handshake on a connected socket; returns the sealed link or NULL
static wlink *handshake(int fd, const char *svc_name, const char *expect_id)
{
    uint8_t priv[32], pub[32], nonce[16];
    arc4random_buf(priv, 32);
    arc4random_buf(nonce, 16);
    svc_x25519_base(pub, priv);
    auth1 a1 = {0};
    mac_id(a1.id);
    snprintf(a1.name, sizeof a1.name, "%s", W.name);
    uint8_t cm[48];
    memcpy(cm, pub, 32), memcpy(cm + 32, nonce, 16);
    svc_sha256(cm, 48, a1.commit);
    auth2 a2;
    if (send_plain(fd, SV_MSG_AUTH1, &a1, sizeof a1) || recv_plain(fd, SV_MSG_AUTH2, &a2, sizeof a2, 5))
        return NULL;
    char idhex[33], pname[33];
    hex(a2.id, 16, idhex);
    memcpy(pname, a2.name, 32), pname[32] = 0;
    if (expect_id && expect_id[0] && strcmp(expect_id, idhex))
    {
        if (W.cfg.verbose)
            fprintf(stderr, "[stereoview] wifi: '%s' answered with another id than it advertises: refused\n", svc_name);
        return NULL;
    }
    uint8_t K[32];
    const int have = store_get(idhex, K);
    const int paired = have && (a2.flags & 1);
    if (!paired && !W.cfg.pair)
        return NULL; // (a paired device that forgot us: only re-paired when asked to)
    auth3 a3 = {{0}, {0}, (uint32_t)paired};
    memcpy(a3.pub, pub, 32), memcpy(a3.nonce, nonce, 16);
    if (send_plain(fd, SV_MSG_AUTH3, &a3, sizeof a3))
        return NULL;
    uint8_t tr[sizeof a1 + sizeof a2 + sizeof a3], th[32], dh[32], ikm[64], okm[196];
    memcpy(tr, &a1, sizeof a1), memcpy(tr + sizeof a1, &a2, sizeof a2), memcpy(tr + sizeof a1 + sizeof a2, &a3, sizeof a3);
    svc_sha256(tr, sizeof tr, th);
    svc_x25519(dh, priv, a2.pub);
    uint8_t zero = 0;
    for (int i = 0; i < 32; ++i)
        zero |= dh[i];
    if (!zero)
        return NULL; // (low-order point)
    memcpy(ikm, dh, 32);
    if (paired)
        memcpy(ikm + 32, K, 32);
    svc_hkdf(th, 32, ikm, paired ? 64 : 32, "SV2 keys", okm, sizeof okm);
    memset(priv, 0, sizeof priv), memset(ikm, 0, sizeof ikm), memset(K, 0, sizeof K);
    int accept = 1;
    if (!paired)
    {
        uint32_t c;
        memcpy(&c, okm + 192, 4);
        char code[16];
        snprintf(code, sizeof code, "%03u %03u", (c % 1000000u) / 1000u, c % 1000u);
        accept = W.cfg.confirm ? W.cfg.confirm(W.cfg.user, pname[0] ? pname : svc_name, code) : 0;
    }
    auth4 mine = {(uint32_t)accept, {0}}, theirs;
    svc_hmac(okm + 96, 32, th, 32, mine.proof);
    if (send_plain(fd, SV_MSG_AUTH4, &mine, sizeof mine))
        return NULL;
    if (!accept)
    {
        pthread_mutex_lock(&W.lock);
        snprintf(W.refused_id, sizeof W.refused_id, "%s", idhex);
        W.refused_until = now_s() + 60;
        pthread_mutex_unlock(&W.lock);
        return NULL;
    }
    if (recv_plain(fd, SV_MSG_AUTH4, &theirs, sizeof theirs, paired ? 5 : 120))
        return NULL;
    uint8_t want[32];
    svc_hmac(okm + 128, 32, th, 32, want);
    if (!theirs.accept || timingsafe_bcmp(want, theirs.proof, 32))
    {
        if (W.cfg.verbose)
            fprintf(stderr, "[stereoview] wifi: '%s' %s\n", pname, !theirs.accept ? "refused the pairing" : "failed the key check");
        return NULL;
    }
    if (!paired)
    {
        store_put(idhex, okm + 160, pname[0] ? pname : svc_name);
        if (W.cfg.verbose)
            fprintf(stderr, "[stereoview] wifi: paired with '%s'\n", pname);
    }
    wlink *l = calloc(1, sizeof *l);
    memcpy(l->tx.enc, okm, 16), memcpy(l->tx.mac, okm + 16, 32);
    memcpy(l->rx.enc, okm + 48, 16), memcpy(l->rx.mac, okm + 64, 32);
    memset(okm, 0, sizeof okm);
    struct timeval tv = {0, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    return l;
}

static int matches(const char *name, const char *id)
{
    if (!W.device[0])
        return 1;
    const size_t n = strlen(W.device);
    if (!strncasecmp(id, W.device, n))
        return 1;
    for (const char *p = name; *p; ++p)
        if (!strncasecmp(p, W.device, n))
            return 1;
    return 0;
}

static int wifi_connect(void *ctx, int port, void **link, char *how, size_t howlen)
{
    bentry dev[MAXDEV];
    pthread_mutex_lock(&W.lock);
    memcpy(dev, W.dev, sizeof dev);
    char refused[33];
    snprintf(refused, sizeof refused, "%s", now_s() < W.refused_until ? W.refused_id : "");
    pthread_mutex_unlock(&W.lock);
    for (int i = 0; i < MAXDEV; ++i)
    {
        resolved r;
        if (!dev[i].present || resolve(dev[i].name, dev[i].ifindex, &r) || !r.id[0] || !matches(dev[i].name, r.id) || !strcmp(r.id, refused))
            continue;
        uint8_t k[32];
        if (!store_get(r.id, k) && !W.cfg.pair)
            continue; // (strangers' devices on the same network are never contacted)
        const int fd = tcp_connect(r.host, r.port);
        if (fd < 0)
            continue;
        wlink *l = handshake(fd, dev[i].name, r.id);
        if (!l)
        {
            close(fd);
            continue;
        }
        *link = l;
        snprintf(how, howlen, "Wi-Fi %s", dev[i].name);
        return fd;
    }
    return -1;
}

static int wifi_send(void *link, int fd, const void *msg, size_t len)
{
    wlink *l = link;
    uint8_t *out = malloc(sizeof(sv_header) + len + SVC_TAG);
    if (!out)
        return -1;
    sv_header h = {SV_MAGIC, SV_VERSION, SV_MSG_SEALED, (uint32_t)(len + SVC_TAG)};
    memcpy(out, &h, sizeof h);
    svc_seal(&l->tx, msg, len, out + sizeof h);
    const int r = write_all(fd, out, sizeof h + len + SVC_TAG);
    free(out);
    return r;
}

static long wifi_open(void *link, uint8_t *p, size_t len) { return svc_open(&((wlink *)link)->rx, p, len); }

static void wifi_close(void *link)
{
    if (link)
        memset(link, 0, sizeof(wlink));
    free(link);
}

const sv_transport *sv_wifi_transport(const sv_wifi_config *cfg)
{
    pthread_mutex_lock(&W.lock);
    if (cfg)
        W.cfg = *cfg;
    if (W.cfg.name && *W.cfg.name)
        snprintf(W.name, sizeof W.name, "%s", W.cfg.name);
    else
    {
        char h[256] = "Mac";
        gethostname(h, sizeof h);
        char *dot = strstr(h, ".local");
        if (dot)
            *dot = 0;
        snprintf(W.name, sizeof W.name, "%s", h);
    }
    snprintf(W.device, sizeof W.device, "%s", W.cfg.device ? W.cfg.device : "");
    W.cfg.name = NULL, W.cfg.device = NULL; // (copied)
    W.tr = (sv_transport){NULL, wifi_connect, wifi_send, wifi_open, wifi_close};
    if (!W.started)
    {
        W.started = 1;
        pthread_create(&W.thread, NULL, browse_thread, NULL);
        pthread_detach(W.thread);
    }
    pthread_mutex_unlock(&W.lock);
    return &W.tr;
}
