/* PCC registered-host store — /data/homebrew/PCC/hosts.dat
 *
 * Replaces the old single-record registered.dat: PCC now remembers several
 * consoles and picks the credentials that belong to the console you selected,
 * matched on MAC address (falling back to the console nickname). An existing
 * registered.dat is imported once on first load.
 *
 * Record layout is the chiaki ChiakiRegisteredHost blob plus the flag saying
 * whether it was a PS5, behind a magic+version header so a format change can be
 * detected instead of read as garbage. */
#ifndef PCC_HOSTS_H
#define PCC_HOSTS_H

#include <chiaki/regist.h>
#include "pcc_discovery.h"

#define PCC_HOSTS_MAX 8

typedef struct pcc_host_entry {
    ChiakiRegisteredHost rh;
    int is_ps5;
} PccHostEntry;

typedef struct pcc_host_store {
    PccHostEntry e[PCC_HOSTS_MAX];
    int count;
} PccHostStore;

/* Load hosts.dat (importing a legacy registered.dat if that is all there is).
 * Always leaves `st` valid; returns the number of records loaded. */
int  pcc_hosts_load(PccHostStore *st);

int  pcc_hosts_save(const PccHostStore *st);

/* Index of the entry registered for `h`, or -1. Matches server_mac against the
 * MAC from discovery, then the nickname against the discovered host name. */
int  pcc_hosts_find(const PccHostStore *st, const PccHost *h);

/* Insert or replace by MAC (then nickname). Returns the index used, or -1 if
 * the store is full. */
int  pcc_hosts_put(PccHostStore *st, const ChiakiRegisteredHost *rh, int is_ps5);

/* Forget the entry at `i`, closing the gap and wiping the vacated slot so its
 * keys don't linger in memory. Returns 0, or -1 if `i` is out of range. The
 * caller is responsible for saving. */
int  pcc_hosts_remove(PccHostStore *st, int i);

/* The console's nickname, NUL-terminated (the stored field need not be). */
void pcc_hosts_name(const PccHostEntry *e, char *out, int outsz);

/* One display line for a stored entry: nickname, console type, MAC. */
void pcc_hosts_label(const PccHostEntry *e, char *out, int outsz);

/* Wake credential for a registered host: its regist key read as hex. */
uint64_t pcc_hosts_credential(const PccHostEntry *e);

#endif /* PCC_HOSTS_H */
