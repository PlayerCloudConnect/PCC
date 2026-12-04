/* PCC Remote Play registration (Phase 3 step 2b-ii).
 *
 * Pairs with a host console using the 8-digit "Link Device" PIN from the
 * host's own Remote Play settings plus the user's PSN Account ID. Both are
 * supplied by the caller (typed on-screen or from settings.cfg) — nothing is
 * read out of a hand-placed file and no credential is stored in the binary.
 *
 * On success the caller receives the ChiakiRegisteredHost record to put in the
 * host store (see pcc_hosts.h); the RP keys it holds are what later sessions
 * authenticate with. */
#ifndef PCC_REGIST_H
#define PCC_REGIST_H

#include <stdint.h>

#include <chiaki/log.h>
#include <chiaki/regist.h>

#include "pcc_discovery.h"

/* Register `host` using `account_b64` (base64 PSN Account ID) and `pin`.
 * Blocking, up to ~30s. On success fills `out`. Writes a human-readable result
 * into status[status_sz]. Returns 0 on success. */
int pcc_register(ChiakiLog *log, const PccHost *host, const char *account_b64,
                 uint32_t pin, ChiakiRegisteredHost *out, char *status, int status_sz);

#endif /* PCC_REGIST_H */
