/* PCC LAN console discovery (Phase 3 step 2b-i) — see pcc_discovery.h. */
#include "pcc_discovery.h"

#include <chiaki/discovery.h>

#include <string.h>
#include <stdio.h>

#include <SDL.h>              /* SDL_mutex / SDL_Delay */
#include <netinet/in.h>
#include <arpa/inet.h>

typedef struct scan_ctx {
    PccHost  *hosts;
    int       max;
    int       count;
    SDL_mutex *lock;
} ScanCtx;

/* The reply's host-id is the console's MAC as hex (with or without
 * separators). Parse it so a registration can be keyed to the console rather
 * than to an IP address that DHCP can move. Returns 1 on success. */
static int parse_mac(const char *id, uint8_t *out6)
{
    if (!id) {
        return 0;
    }
    int nib = 0;
    uint8_t acc = 0;
    for (const char *p = id; *p; p++) {
        int v;
        if (*p >= '0' && *p <= '9')      v = *p - '0';
        else if (*p >= 'a' && *p <= 'f') v = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'F') v = *p - 'A' + 10;
        else if (*p == ':' || *p == '-') continue;
        else return 0;

        acc = (uint8_t)((acc << 4) | v);
        if (++nib % 2 == 0) {
            if (nib / 2 > 6) {
                return 0;
            }
            out6[nib / 2 - 1] = acc;
            acc = 0;
        }
    }
    return nib == 12;
}

/* Called (on the discovery thread) for every console that answers a SRCH. */
static void host_cb(ChiakiDiscoveryHost *h, void *user)
{
    ScanCtx *c = (ScanCtx *)user;
    const char *addr = h->host_addr ? h->host_addr : "?";

    SDL_LockMutex(c->lock);
    for (int i = 0; i < c->count; i++) {          /* dedupe by address */
        if (strcmp(c->hosts[i].addr, addr) == 0) {
            SDL_UnlockMutex(c->lock);
            return;
        }
    }
    if (c->count < c->max) {
        PccHost *p = &c->hosts[c->count++];
        memset(p, 0, sizeof *p);
        snprintf(p->name, sizeof p->name, "%s", h->host_name ? h->host_name : "(unnamed)");
        snprintf(p->addr, sizeof p->addr, "%s", addr);
        if (h->running_app_name) {
            snprintf(p->app, sizeof p->app, "%s", h->running_app_name);
        }
        p->is_ps5 = chiaki_discovery_host_is_ps5(h) ? 1 : 0;
        p->ready  = (h->state == CHIAKI_DISCOVERY_HOST_STATE_READY) ? 1 : 0;
        p->have_mac = parse_mac(h->host_id, p->mac);
    }
    SDL_UnlockMutex(c->lock);
}

/* Broadcast one SRCH packet of the given protocol to the subnet on `port`. */
static void send_srch(ChiakiDiscovery *d, const char *proto, uint16_t port)
{
    ChiakiDiscoveryPacket pkt;
    memset(&pkt, 0, sizeof pkt);
    pkt.cmd = CHIAKI_DISCOVERY_CMD_SRCH;
    pkt.protocol_version = (char *)proto;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_BROADCAST);

    chiaki_discovery_send(d, &pkt, (struct sockaddr *)&addr, sizeof addr);
}

int pcc_discover(ChiakiLog *log, PccHost *hosts, int max_hosts, int scan_ms)
{
    ChiakiDiscovery discovery;
    if (chiaki_discovery_init(&discovery, log, AF_INET) != CHIAKI_ERR_SUCCESS)
        return -1;

    ScanCtx ctx = { hosts, max_hosts, 0, SDL_CreateMutex() };

    ChiakiDiscoveryThread thr;
    if (chiaki_discovery_thread_start(&thr, &discovery, host_cb, &ctx) != CHIAKI_ERR_SUCCESS) {
        SDL_DestroyMutex(ctx.lock);
        chiaki_discovery_fini(&discovery);
        return -1;
    }

    for (int elapsed = 0; elapsed < scan_ms; elapsed += 500) {
        send_srch(&discovery, CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS5, CHIAKI_DISCOVERY_PORT_PS5);
        send_srch(&discovery, CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS4, CHIAKI_DISCOVERY_PORT_PS4);
        SDL_Delay(500);
    }

    chiaki_discovery_thread_stop(&thr);
    chiaki_discovery_fini(&discovery);

    SDL_LockMutex(ctx.lock);
    int n = ctx.count;
    SDL_UnlockMutex(ctx.lock);
    SDL_DestroyMutex(ctx.lock);
    return n;
}

int pcc_wake(ChiakiLog *log, const PccHost *host, uint64_t credential,
             char *status, int status_sz)
{
    if (credential == 0) {
        snprintf(status, status_sz, "Can't wake '%s' - register it first", host->name);
        return -1;
    }
    /* NULL discovery: chiaki opens a temporary socket for the one packet. */
    ChiakiErrorCode err = chiaki_discovery_wakeup(log, NULL, host->addr,
                                                  credential, host->is_ps5 ? true : false);
    if (err != CHIAKI_ERR_SUCCESS) {
        snprintf(status, status_sz, "Wake failed: %s", chiaki_error_string(err));
        return -1;
    }
    snprintf(status, status_sz, "Wake sent to '%s' - rescan in a few seconds", host->name);
    return 0;
}
