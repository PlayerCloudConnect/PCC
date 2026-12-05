/* PCC — credentials at rest.
 *
 * Everything PCC holds that can act as the user: the Xbox refresh token (good
 * for ninety days), the Remote Play registration keys, the Steam device
 * secret, the PSN sign-in token.
 *
 * Two things are wrong with keeping those in /data/homebrew/PCC/, and only
 * one of them is about encryption:
 *
 *   1. websrv serves /data/homebrew read-only over HTTP on port 8080 with no
 *      authentication. Measured: GET /fs/data/homebrew/PCC/xbox.dat answers
 *      200 with the token in it. Anything on the network can read it. A file
 *      mode of 0600 is irrelevant, because websrv is the one reading.
 *   2. They were plaintext, so anything that did read them got the real
 *      thing.
 *
 * The first is the one that matters, and encryption does not fix it - a key
 * that has to live on the same console is obfuscation against anyone with
 * filesystem access, not protection. So this moves the files somewhere websrv
 * does not scan (PCC_SECRET_DIR, outside /data/homebrew) AND encrypts them,
 * so that if they are ever exposed again by some other route the bytes are
 * not immediately useful.
 *
 * AES-256-GCM, a fresh 96-bit nonce per write, and the authentication tag
 * checked on read, so a truncated or edited file is refused rather than
 * half-believed. The key is 32 bytes from the console's own RNG, written once
 * with mode 0600.
 */
#ifndef PCC_SECRET_H
#define PCC_SECRET_H

#include <stddef.h>

/* Deliberately NOT under /data/homebrew: that whole tree is what websrv
 * publishes. */
#define PCC_SECRET_DIR "/data/pcc"

/* Store `len` bytes under `name`. Returns 0 on success. */
int pcc_secret_write(const char *name, const void *data, size_t len);

/* Read `name` into `out`. Returns the number of bytes on success, 0 if there
 * is nothing stored, and -1 if the file exists but will not authenticate -
 * which means it was damaged or tampered with, and the caller should treat it
 * as absent rather than trusting part of it. */
long pcc_secret_read(const char *name, void *out, size_t outsz);

/* Remove it. Returns 1 if something was deleted. */
int pcc_secret_delete(const char *name);

/* Move a plaintext file in from the old location: reads `old_path`, stores it
 * under `name`, and deletes the original only once the new copy reads back
 * correctly. Returns 1 if a migration happened.
 *
 * The verify-then-delete order matters: a half-finished migration that has
 * already deleted the original loses the user's sign-in. */
int pcc_secret_migrate_file(const char *old_path, const char *name);

#endif /* PCC_SECRET_H */
