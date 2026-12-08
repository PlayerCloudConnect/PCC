/* PCC — derive the Remote Play Account ID from an NPSSO token.
 *
 * Why this exists: PCC asked the user to type TWO long strings on the PS5's
 * on-screen keyboard - the NPSSO and the Account ID - as separate settings.
 * The second is derivable from the first, so asking for it was asking the
 * user to do a computer's job with a controller.
 *
 * Copyright (C) 2026 Player Cloud Connect.  AGPL-3.0-only, same as the rest of PCC.
 */
#ifndef PCC_PSN_H
#define PCC_PSN_H

#include <stddef.h>

/* NPSSO -> the base64 Account ID that pcc_register() wants.
 *
 * Returns 1 on success, with `out` holding the base64 of the account id's
 * eight bytes, little-endian - the form chiaki's scripts/psn-account-id.py
 * produces and chiaki_base64_decode in pcc_regist.c expects.
 *
 * Returns 0 on failure, with `err` holding a sentence fit to show the user.
 * Neither the NPSSO nor any token Sony returns is ever written to `err` or to
 * the log: the NPSSO can act as the account until it expires, and PCC is used
 * on a stream.
 */
int pcc_psn_account_id_from_npsso(const char *npsso, char *out, size_t outsz,
                                  char *err, size_t errsz);

#endif /* PCC_PSN_H */
