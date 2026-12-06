/* pcc_diag - a few lines of diagnosis, on disk where they can be fetched.
 *
 * WHY THIS EXISTS
 * ---------------
 * PCC launched from the home-screen tile has no stdout. printf goes nowhere,
 * the console runs no klog reader, and the in-app log ring is only readable
 * by whoever is sitting in front of the TV - which means a fault gets relayed
 * as "no video or audio", and the precise note PCC already worked out never
 * leaves the room.
 *
 * websrv serves /data read-only over HTTP, so a file here can be fetched off
 * the console directly. That is how the launcher stub's own failure was
 * finally pinned down, and it beats asking someone to read a sentence off a
 * television every time.
 *
 * NOT a general logging framework, deliberately. It is for the handful of
 * moments where a stream either starts or does not, and it holds only what
 * the UI would have said anyway.
 *
 * ON PRIVACY: this file can be read by anything that can reach websrv, so the
 * same rule as the probes applies - no tokens, no gamertags, no XUIDs, no
 * account ids, no game names. Statuses, counts and codec names only.
 */
#ifndef PCC_DIAG_H
#define PCC_DIAG_H

/* Append one line, with a tag. Never fails in a way the caller must handle:
 * diagnosis that breaks the thing it is diagnosing is worse than none. */
void pcc_diag(const char *tag, const char *fmt, ...);

#endif /* PCC_DIAG_H */
