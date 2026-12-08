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
 * Moving them was tried first and did not work. websrv's APP SCANNING is
 * limited to /data/homebrew, which is the documented part - but its /fs route
 * is a general read-only filesystem browser rooted at /, and it serves any
 * path. Measured:
 *
 *     GET /fs/data/pcc/key       ->  200, 32 bytes
 *     GET /fs/data/pcc/xbox.enc  ->  200, 429 bytes
 *
 * So there is nowhere on the console to hide a file, and a key kept in one is
 * served next to the ciphertext it protects - which is worse than plaintext,
 * because it looks protected.
 *
 * The key is therefore not stored at all. It is derived from the console's own
 * identity (sceKernelGetOpenPsId) and a per-file salt, and the salt is the
 * only part written down. Someone reading these files over HTTP gets a salt
 * and a ciphertext and cannot do anything with either.
 *
 * What this still does not defend against: code running ON the console, which
 * can call the same syscall. That is inherent - there is no secure element
 * available to homebrew - and the threat actually being fixed is the network
 * one, which is the one that was real.
 *
 * AES-256-GCM, a fresh 96-bit nonce and salt per write, and the
 * authentication tag checked on read, so a truncated or edited file is
 * refused rather than half-believed.
 */
#ifndef PCC_SECRET_H
#define PCC_SECRET_H

#include <stddef.h>

/* Deliberately NOT under /data/homebrew: that whole tree is what websrv
 * publishes. */
#define PCC_SECRET_DIR "/data/pcc"

/* --- where PCC's mutable state lives ------------------------------------
 *
 * As a native app PCC_DIR - /data/homebrew/<titleid> - is mounted read-only,
 * so everything PCC kept beside its own binary silently fails to save. It
 * showed up as "Paired, but hosts.dat could not be written": the pairing
 * itself had worked, and would have been lost the moment the app closed.
 *
 * PCC_SECRET_DIR is writable and already created for the credential store, so
 * the rest of the mutable state goes there too. Two helpers rather than one
 * compile-time path, because reads must still find the files an older install
 * left in PCC_DIR - otherwise upgrading forgets every pairing and setting.
 */

/* Where to WRITE `name`: under PCC_SECRET_DIR, with the directory created.
 * Returns 1 on success, 0 if the directory cannot be made. */
int pcc_state_write_path(const char *name, char *out, size_t outsz);

/* Where to READ `name` from: the writable copy when it exists, otherwise
 * whatever an older install left in PCC_DIR. Always fills `out`, so a caller
 * can fopen it and read a failure as "nothing saved yet". */
void pcc_state_read_path(const char *name, char *out, size_t outsz);

/* --- the PIN ------------------------------------------------------------
 *
 * The key normally comes from sceKernelGetOpenPsId, which a native title does
 * not get - so without this, nothing can be stored and every pairing and
 * token has to be redone each launch.
 *
 * A PIN is weaker than a 16-byte console id and this says so plainly: six
 * digits is a million possibilities. What makes it worth having is that an
 * attacker needs the file first, which means read access to /data/pcc, and
 * that each guess costs 200,000 rounds of PBKDF2-HMAC-SHA-256. Keying on the
 * console's MAC address was considered and rejected: a title can read it, but
 * it is broadcast to the whole network, so anyone able to read the file
 * already knows it - that is obfuscation, not a key.
 *
 * Give it the PIN before reading or writing. Files record which key opened
 * them, so console-id files and PIN files coexist.
 */
void pcc_secret_set_pin(const char *pin);
int  pcc_secret_have_pin(void);

/* Whether a key can be derived at all right now - i.e. whether storing will
 * work. Lets a caller ask for a PIN before doing something it cannot save. */
int pcc_secret_can_store(void);

/* Whether anything already stored was written under a PIN, so a caller knows
 * to ask for one at startup rather than reporting the files as damaged. */
int pcc_secret_pin_needed(void);

/* Store `len` bytes under `name`. Returns 0 on success. */
int pcc_secret_write(const char *name, const void *data, size_t len);

/* Read `name` into `out`. Returns the number of bytes on success, 0 if there
 * is nothing stored, and -1 if the file exists but will not authenticate -
 * which means it was damaged or tampered with, and the caller should treat it
 * as absent rather than trusting part of it. */
long pcc_secret_read(const char *name, void *out, size_t outsz);

/* Remove it. Returns 1 if something was deleted. */
int pcc_secret_delete(const char *name);

/* Re-encrypt every old-format file with a derived key, then remove the key
 * file they shared. Call it once at startup, before anything reads a
 * credential.
 *
 * This exists because of a bug worth not repeating: the first version
 * re-encrypted each file as it was read and deleted the key file there and
 * then. The key was SHARED, so the first credential to migrate destroyed
 * every other old-format file on the console. Whatever deletes that key has
 * to know about all of them at once, which a read of one file cannot. */
void pcc_secret_migrate_all(void);

/* Move a plaintext file in from the old location: reads `old_path`, stores it
 * under `name`, and deletes the original only once the new copy reads back
 * correctly. Returns 1 if a migration happened.
 *
 * The verify-then-delete order matters: a half-finished migration that has
 * already deleted the original loses the user's sign-in. */
int pcc_secret_migrate_file(const char *old_path, const char *name);

#endif /* PCC_SECRET_H */
