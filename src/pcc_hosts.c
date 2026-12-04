/* PCC registered-host store — see pcc_hosts.h. */
#include "pcc_hosts.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "pcc_settings.h"   /* PCC_DIR */

#define HOSTS_PATH       PCC_DIR "/hosts.dat"
#define LEGACY_REG_PATH  PCC_DIR "/registered.dat"

#define HOSTS_MAGIC   0x48434350u   /* "PCCH" */
#define HOSTS_VERSION 1u

typedef struct hosts_header {
    uint32_t magic;
    uint32_t version;
    uint32_t count;
    uint32_t reserved;
} HostsHeader;

/* Import the pre-registry single-host file, if present. */
static int import_legacy(PccHostStore *st)
{
    FILE *f = fopen(LEGACY_REG_PATH, "rb");
    if (!f) {
        return 0;
    }
    ChiakiRegisteredHost rh;
    size_t rd = fread(&rh, 1, sizeof rh, f);
    fclose(f);
    if (rd != sizeof rh) {
        return 0;
    }
    st->e[0].rh = rh;
    st->e[0].is_ps5 = chiaki_target_is_ps5(rh.target) ? 1 : 0;
    st->count = 1;
    pcc_hosts_save(st);
    return 1;
}

int pcc_hosts_load(PccHostStore *st)
{
    memset(st, 0, sizeof *st);

    FILE *f = fopen(HOSTS_PATH, "rb");
    if (!f) {
        return import_legacy(st);
    }

    HostsHeader h;
    if (fread(&h, 1, sizeof h, f) != sizeof h
        || h.magic != HOSTS_MAGIC || h.version != HOSTS_VERSION) {
        fclose(f);
        return import_legacy(st);
    }
    uint32_t n = h.count > PCC_HOSTS_MAX ? PCC_HOSTS_MAX : h.count;
    for (uint32_t i = 0; i < n; i++) {
        if (fread(&st->e[i], 1, sizeof st->e[i], f) != sizeof st->e[i]) {
            break;
        }
        st->count++;
    }
    fclose(f);
    return st->count;
}

int pcc_hosts_save(const PccHostStore *st)
{
    FILE *f = fopen(HOSTS_PATH, "wb");
    if (!f) {
        return -1;
    }
    HostsHeader h = { HOSTS_MAGIC, HOSTS_VERSION, (uint32_t)st->count, 0 };
    int ok = (fwrite(&h, sizeof h, 1, f) == 1);
    for (int i = 0; i < st->count && ok; i++) {
        ok = (fwrite(&st->e[i], sizeof st->e[i], 1, f) == 1);
    }
    fclose(f);
    return ok ? 0 : -1;
}

int pcc_hosts_find(const PccHostStore *st, const PccHost *h)
{
    if (h->have_mac) {
        for (int i = 0; i < st->count; i++) {
            if (memcmp(st->e[i].rh.server_mac, h->mac, 6) == 0) {
                return i;
            }
        }
    }
    /* No MAC in the discovery reply (or no match): fall back to the nickname,
     * which is what the console reports as its name. */
    for (int i = 0; i < st->count; i++) {
        if (st->e[i].rh.server_nickname[0]
            && strncmp(st->e[i].rh.server_nickname, h->name,
                       sizeof st->e[i].rh.server_nickname) == 0) {
            return i;
        }
    }
    return -1;
}

int pcc_hosts_put(PccHostStore *st, const ChiakiRegisteredHost *rh, int is_ps5)
{
    static const uint8_t zero_mac[6] = { 0, 0, 0, 0, 0, 0 };
    int at = -1;

    if (memcmp(rh->server_mac, zero_mac, 6) != 0) {
        for (int i = 0; i < st->count; i++) {
            if (memcmp(st->e[i].rh.server_mac, rh->server_mac, 6) == 0) {
                at = i;
                break;
            }
        }
    }
    if (at < 0) {
        for (int i = 0; i < st->count; i++) {
            if (rh->server_nickname[0]
                && strncmp(st->e[i].rh.server_nickname, rh->server_nickname,
                           sizeof rh->server_nickname) == 0) {
                at = i;
                break;
            }
        }
    }
    if (at < 0) {
        if (st->count >= PCC_HOSTS_MAX) {
            return -1;
        }
        at = st->count++;
    }
    st->e[at].rh = *rh;
    st->e[at].is_ps5 = is_ps5 ? 1 : 0;
    return at;
}

uint64_t pcc_hosts_credential(const PccHostEntry *e)
{
    /* rp_regist_key is a fixed 0x10 byte field holding hex ASCII that is not
     * guaranteed to be NUL-terminated; copy it out before parsing. */
    char key[sizeof e->rh.rp_regist_key + 1];
    memcpy(key, e->rh.rp_regist_key, sizeof e->rh.rp_regist_key);
    key[sizeof e->rh.rp_regist_key] = '\0';
    return (uint64_t)strtoull(key, NULL, 16);
}
