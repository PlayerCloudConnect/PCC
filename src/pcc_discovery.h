/* PCC LAN console discovery (Phase 3 step 2b-i).
 *
 * Thin wrapper over chiaki's discovery API: broadcast SRCH packets on the PS5
 * and PS4 discovery ports and collect the consoles that answer. Remote Play
 * hosts (a second, non-jailbroken PS5/PS4 the user owns) show up here. */
#ifndef PCC_DISCOVERY_H
#define PCC_DISCOVERY_H

#include <stdint.h>

#include <chiaki/log.h>

#define PCC_MAX_HOSTS 8

typedef struct pcc_host {
    char name[64];     /* console nickname, e.g. "Living Room PS5" */
    char addr[64];     /* IPv4 string */
    char app[64];      /* app the console is running, "" if idle/unknown */
    uint8_t mac[6];    /* server MAC, from the reply's host-id (if present) */
    int  have_mac;     /* 1 = mac[] is valid and can key the host registry */
    int  is_ps5;       /* 1 = PS5, 0 = PS4 */
    int  ready;        /* 1 = powered/ready, 0 = standby/rest mode */
} PccHost;

/* Run a blocking LAN scan for scan_ms milliseconds, filling hosts[] (deduped
 * by address). Returns the number of hosts found, or -1 on init failure. */
int pcc_discover(ChiakiLog *log, PccHost *hosts, int max_hosts, int scan_ms);

/* Send a wakeup packet to a standby console. `credential` is the registered
 * host's regist key read as hex (see pcc_hosts_credential). Writes a result
 * line into status[status_sz]; returns 0 if the packet went out. */
int pcc_wake(ChiakiLog *log, const PccHost *host, uint64_t credential,
             char *status, int status_sz);

#endif /* PCC_DISCOVERY_H */
