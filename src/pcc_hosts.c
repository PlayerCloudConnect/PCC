/* PCC registered-host store — see pcc_hosts.h. */
#include "pcc_hosts.h"
#include "pcc_secret.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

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

    /* Anything left at the old path moves in and is deleted. These are the
     * registration keys: with them, someone can stream from the user's own
     * console, and websrv was serving them over HTTP to the whole network. */
    pcc_secret_migrate_file(HOSTS_PATH, "hosts");

    static uint8_t blob[sizeof(HostsHeader)
                        + PCC_HOSTS_MAX * sizeof(((PccHostStore *)0)->e[0])];
    long len = pcc_secret_read("hosts", blob, sizeof blob);
    if (len < (long)sizeof(HostsHeader)) {
        return import_legacy(st);
    }

    HostsHeader h;
    memcpy(&h, blob, sizeof h);
    if (h.magic != HOSTS_MAGIC || h.version != HOSTS_VERSION) {
        return import_legacy(st);
    }
    uint32_t n = h.count > PCC_HOSTS_MAX ? PCC_HOSTS_MAX : h.count;
    size_t off = sizeof h;
    for (uint32_t i = 0; i < n; i++) {
        if (off + sizeof st->e[i] > (size_t)len) {
            break;
        }
        memcpy(&st->e[i], blob + off, sizeof st->e[i]);
        off += sizeof st->e[i];
        st->count++;
    }
    return st->count;
}

int pcc_hosts_save(const PccHostStore *st)
{
    static uint8_t blob[sizeof(HostsHeader)
                        + PCC_HOSTS_MAX * sizeof(((PccHostStore *)0)->e[0])];
    HostsHeader h = { HOSTS_MAGIC, HOSTS_VERSION, (uint32_t)st->count, 0 };
    size_t off = 0;
    memcpy(blob, &h, sizeof h);
    off += sizeof h;
    for (int i = 0; i < st->count; i++) {
        memcpy(blob + off, &st->e[i], sizeof st->e[i]);
        off += sizeof st->e[i];
    }
    int ok = pcc_secret_write("hosts", blob, off) == 0;
    if (ok) {
        /* hosts.dat is now authoritative. Drop the pre-registry file rather
         * than leave a second copy of the pairing keys on the console — it
         * would also resurrect a console the user has just unpaired. */
        unlink(LEGACY_REG_PATH);
    }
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

int pcc_hosts_remove(PccHostStore *st, int i)
{
    if (i < 0 || i >= st->count) {
        return -1;
    }
    for (int j = i; j < st->count - 1; j++) {
        st->e[j] = st->e[j + 1];
    }
    st->count--;
    /* The tail slot still holds a copy of the keys; clear it. */
    memset(&st->e[st->count], 0, sizeof st->e[st->count]);
    return 0;
}

void pcc_hosts_name(const PccHostEntry *e, char *out, int outsz)
{
    /* server_nickname is a fixed field and need not be NUL-terminated. */
    char nick[sizeof e->rh.server_nickname + 1];
    memcpy(nick, e->rh.server_nickname, sizeof e->rh.server_nickname);
    nick[sizeof e->rh.server_nickname] = '\0';
    snprintf(out, outsz, "%s", nick[0] ? nick : "(unnamed console)");
}

void pcc_hosts_label(const PccHostEntry *e, char *out, int outsz)
{
    char nick[sizeof e->rh.server_nickname + 2];
    pcc_hosts_name(e, nick, sizeof nick);
    const uint8_t *m = e->rh.server_mac;
    snprintf(out, outsz, "%s   %s   %02x:%02x:%02x:%02x:%02x:%02x",
             nick, e->is_ps5 ? "PS5" : "PS4",
             m[0], m[1], m[2], m[3], m[4], m[5]);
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
