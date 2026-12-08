/* PCC — see pcc_secret.h. */
#include "pcc_diag.h"
#include "pcc_secret.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/evp.h>

/* Both declared by hand: the SDK ships the import libraries but no headers.
 *
 * sceKernelGetOpenPsId gives this console's own 16-byte identifier. It is not
 * a secret in any strong sense - other code on the console can ask for it too
 * - but it is not on the filesystem, which is the whole point: websrv will
 * serve any file and cannot make a syscall. */
int sceRandomGetRandomNumber(uint8_t *buf, size_t size);
int sceKernelGetOpenPsId(uint8_t psid[16]);

#define LEGACY_KEY_PATH PCC_SECRET_DIR "/key"
#define KEY_LEN    32   /* AES-256 */
#define NONCE_LEN  12   /* 96 bits, what GCM is specified for */
#define TAG_LEN    16
#define SALT_LEN   16
#define MAGIC      "PCCSEC02"
#define LEGACY_MAGIC "PCCSEC01"
#define MAGIC_LEN  8

/* Whether a path can be opened for reading. Not access(), which on the
 * native app's libkernel reports readable files as missing; see pcc_xbox.c. */
static int pcc_file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");

    if (f == NULL) {
        return 0;
    }
    fclose(f);
    return 1;
}

static int ensure_dir(void)
{
    if (mkdir(PCC_SECRET_DIR, 0700) == 0 || errno == EEXIST) {
        return 0;
    }
    printf("[PCC] secret: cannot make %s: %s\n", PCC_SECRET_DIR,
           strerror(errno));
    return -1;
}

int pcc_state_write_path(const char *name, char *out, size_t outsz)
{
    int ok = (ensure_dir() == 0);

    snprintf(out, outsz, PCC_SECRET_DIR "/%s", name);
    return ok;
}

void pcc_state_read_path(const char *name, char *out, size_t outsz)
{
    char live[512];
    FILE *f;

    snprintf(live, sizeof live, PCC_SECRET_DIR "/%s", name);

    /* fopen rather than access(): access() comes from libkernel, and a title
     * gets a different implementation from the payload - it reported a
     * readable 167 KB file as missing, which cost nine launches and is written
     * up in docs/native-app.md. Opening answers the question actually being
     * asked. */
    f = fopen(live, "rb");
    if (f != NULL) {
        fclose(f);
        snprintf(out, outsz, "%s", live);
        return;
    }
    /* Nothing saved yet, so fall back to whatever an older install left
     * beside the binary. Read-only there, but readable - and the next save
     * goes to the writable path above, which migrates it. */
    snprintf(out, outsz, PCC_DIR "/%s", name);
}

/* The key for a given salt, derived rather than stored.
 *
 * SHA-256 over the console id, the salt and a label. Not a password hash, and
 * it does not need to be: the console id is 16 bytes of high-entropy input,
 * not something guessable, so there is nothing for an iterated KDF to slow
 * down. The label keeps this key distinct from anything else that might one
 * day derive from the same id. */
/* --- the PIN, for when the console will not identify itself --------------
 *
 * As a native app sceKernelGetOpenPsId gives a title nothing, so there was no
 * key and pcc_secret refused to store anything. Correct, and it cost every
 * pairing and every token on each launch: "Paired - but not saved".
 *
 * A PIN the user chooses is the honest alternative. It is weaker than a
 * 16-byte console id and this says so rather than pretending otherwise: six
 * digits is a million possibilities. What makes it worth having is that the
 * attack needs the file, which means already being on the network with read
 * access to /data/pcc - and that PBKDF2 makes each guess expensive. 200,000
 * rounds of HMAC-SHA-256 puts a full sweep of a six-digit space in the region
 * of 2e11 hashes, which is hours of dedicated hardware for one console's
 * registration keys, not seconds.
 *
 * The alternative considered and rejected: keying on the console's MAC
 * address, which getifaddrs does give a title. It is a per-console value, but
 * it is broadcast to the whole network by design, so anyone positioned to read
 * the file already knows it. That is not a key, it is an obfuscation, and
 * calling it encryption would be a lie told in a comment.
 *
 * Files say which key opened them, by magic, so a console that starts
 * answering again reads its old files without a PIN and vice versa.
 */
#define PIN_MAGIC   "PCCSECP1"
#define PIN_ROUNDS  200000

static char g_pin[32];

void pcc_secret_set_pin(const char *pin)
{
    if (pin && *pin) {
        snprintf(g_pin, sizeof g_pin, "%s", pin);
    } else {
        memset(g_pin, 0, sizeof g_pin);
    }
}

int pcc_secret_have_pin(void)
{
    return g_pin[0] != '\0';
}

/* Is there a PIN-mode file on disk? If so a PIN must be asked for at startup,
 * and a read failing is "wrong PIN", not "damaged". Checked by reading the
 * magic of each name PCC keeps rather than scanning the directory, because
 * that is the complete list and it is three entries long. */
int pcc_secret_pin_needed(void)
{
    static const char *const names[] = { "hosts", "xbox", "steam" };

    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        char path[256];
        uint8_t magic[MAGIC_LEN];
        int fd;

        snprintf(path, sizeof path, "%s/%s.enc", PCC_SECRET_DIR, names[i]);
        fd = open(path, O_RDONLY);
        if (fd < 0) {
            continue;
        }
        if (read(fd, magic, MAGIC_LEN) == MAGIC_LEN
            && memcmp(magic, PIN_MAGIC, MAGIC_LEN) == 0) {
            close(fd);
            return 1;
        }
        close(fd);
    }
    return 0;
}

static int derive_key_from_pin(const uint8_t salt[SALT_LEN],
                               uint8_t key[KEY_LEN])
{
    if (!g_pin[0]) {
        return -1;
    }
    if (PKCS5_PBKDF2_HMAC(g_pin, (int)strlen(g_pin), salt, SALT_LEN,
                          PIN_ROUNDS, EVP_sha256(), KEY_LEN, key) != 1) {
        printf("[PCC] secret: PIN key derivation failed\n");
        return -1;
    }
    return 0;
}

/* Which derivation a write should use, and therefore which magic the file
 * gets. The console id is always preferred: it is stronger and needs nothing
 * from the user. */
static int console_id_available(void)
{
    uint8_t psid[16];
    int any = 0;

    memset(psid, 0, sizeof psid);
    if (sceKernelGetOpenPsId(psid) != 0) {
        return 0;
    }
    for (size_t i = 0; i < sizeof psid; i++) {
        any |= psid[i];
    }
    return any != 0;
}

int pcc_secret_can_store(void)
{
    return console_id_available() || g_pin[0] != '\0';
}

static int derive_key(const uint8_t salt[SALT_LEN], uint8_t key[KEY_LEN])
{
    uint8_t psid[16];
    memset(psid, 0, sizeof psid);
    pcc_diag("secret", "derive_key: asking the console for its id");
    if (sceKernelGetOpenPsId(psid) != 0) {
        pcc_diag("secret", "derive_key: console id refused - trying the PIN");
        if (derive_key_from_pin(salt, key) == 0) {
            return 0;
        }
        printf("[PCC] secret: no console id and no PIN - refusing to store "
               "credentials weakly\n");
        return -1;
    }

    /* A console that answered all zeroes is not identifying itself either,
     * and deriving from that would give every console the same key. */
    int any = 0;
    for (size_t i = 0; i < sizeof psid; i++) {
        any |= psid[i];
    }
    if (!any) {
        /* All zeroes is not an identity either: deriving from it would give
         * every console the same key. The PIN is the fallback here too. */
        if (derive_key_from_pin(salt, key) == 0) {
            return 0;
        }
        printf("[PCC] secret: console id came back empty and no PIN set - "
               "refusing\n");
        return -1;
    }

    /* EVP rather than SHA256_*: the latter is deprecated in OpenSSL 3 and
     * this builds with -Werror. */
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    if (!md) {
        return -1;
    }
    unsigned int outlen = 0;
    int ok = EVP_DigestInit_ex(md, EVP_sha256(), NULL) == 1
             && EVP_DigestUpdate(md, "PCC credential key v2", 21) == 1
             && EVP_DigestUpdate(md, psid, sizeof psid) == 1
             && EVP_DigestUpdate(md, salt, SALT_LEN) == 1
             && EVP_DigestFinal_ex(md, key, &outlen) == 1
             && outlen == KEY_LEN;
    EVP_MD_CTX_free(md);
    if (!ok) {
        printf("[PCC] secret: key derivation failed\n");
        return -1;
    }
    return 0;
}

/* The old scheme kept a key in a file, which websrv served. Read it only to
 * migrate, and never write it again. */
static int legacy_key(uint8_t key[KEY_LEN])
{
    int fd = open(LEGACY_KEY_PATH, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    ssize_t n = read(fd, key, KEY_LEN);
    close(fd);
    return n == KEY_LEN ? 0 : -1;
}

static void path_for(const char *name, char *out, size_t outsz)
{
    snprintf(out, outsz, "%s/%s.enc", PCC_SECRET_DIR, name);
}

int pcc_secret_write(const char *name, const void *data, size_t len)
{
    if (ensure_dir() != 0) {
        return -1;
    }

    /* A fresh salt per write, so two files never share a key even though they
     * derive from the same console id. */
    uint8_t salt[SALT_LEN];
    if (sceRandomGetRandomNumber(salt, sizeof salt) != 0) {
        printf("[PCC] secret: no randomness for a salt - not writing\n");
        return -1;
    }
    uint8_t key[KEY_LEN];
    if (derive_key(salt, key) != 0) {
        return -1;
    }

    /* The magic records which key opened the file, so a read never has to
     * guess - and so a console that starts answering again can still open
     * what it wrote under a PIN, and the other way round. derive_key prefers
     * the console id, so this asks the same question it did. */
    const char *magic = console_id_available() ? MAGIC : PIN_MAGIC;

    uint8_t nonce[NONCE_LEN];
    if (sceRandomGetRandomNumber(nonce, sizeof nonce) != 0) {
        /* A repeated nonce under the same key breaks GCM badly, so this is
         * not a case for falling back to the clock. */
        printf("[PCC] secret: no randomness for a nonce - not writing\n");
        return -1;
    }

    uint8_t *cipher = malloc(len ? len : 1);
    if (!cipher) {
        return -1;
    }

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    int rc = -1;
    int outl = 0, total = 0;
    uint8_t tag[TAG_LEN];

    if (ctx
        && EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, NONCE_LEN, NULL) == 1
        && EVP_EncryptInit_ex(ctx, NULL, NULL, key, nonce) == 1
        /* The magic is authenticated but not encrypted, so a file from a
         * different version is rejected by the tag rather than decrypted
         * into nonsense. */
        && EVP_EncryptUpdate(ctx, NULL, &outl, (const uint8_t *)magic,
                             MAGIC_LEN) == 1
        && EVP_EncryptUpdate(ctx, cipher, &outl, data, (int)len) == 1) {
        total = outl;
        if (EVP_EncryptFinal_ex(ctx, cipher + total, &outl) == 1) {
            total += outl;
            if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, TAG_LEN,
                                    tag) == 1) {
                rc = 0;
            }
        }
    }
    if (ctx) {
        EVP_CIPHER_CTX_free(ctx);
    }
    if (rc != 0) {
        free(cipher);
        printf("[PCC] secret: encryption failed\n");
        return -1;
    }

    char path[256];
    path_for(name, path, sizeof path);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        free(cipher);
        printf("[PCC] secret: cannot write %s: %s\n", path, strerror(errno));
        return -1;
    }
    int ok = write(fd, magic, MAGIC_LEN) == MAGIC_LEN
             && write(fd, salt, SALT_LEN) == SALT_LEN
             && write(fd, nonce, NONCE_LEN) == NONCE_LEN
             && write(fd, tag, TAG_LEN) == TAG_LEN
             && write(fd, cipher, (size_t)total) == total;
    close(fd);
    free(cipher);

    if (!ok) {
        printf("[PCC] secret: short write on %s\n", path);
        unlink(path);
        return -1;
    }
    return 0;
}

long pcc_secret_read(const char *name, void *out, size_t outsz)
{
    char path[256];
    path_for(name, path, sizeof path);

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return 0;  /* nothing stored, which is not an error */
    }

    uint8_t magic[MAGIC_LEN], salt[SALT_LEN], nonce[NONCE_LEN], tag[TAG_LEN];
    int legacy = 0;
    if (read(fd, magic, MAGIC_LEN) != MAGIC_LEN) {
        close(fd);
        printf("[PCC] secret: %s has no usable header\n", path);
        return -1;
    }
    int pin_mode = 0;
    if (memcmp(magic, MAGIC, MAGIC_LEN) == 0
        || (pin_mode = (memcmp(magic, PIN_MAGIC, MAGIC_LEN) == 0))) {
        if (read(fd, salt, SALT_LEN) != SALT_LEN) {
            close(fd);
            return -1;
        }
    } else if (memcmp(magic, LEGACY_MAGIC, MAGIC_LEN) == 0) {
        legacy = 1;   /* no salt: the key was in a file */
    } else {
        close(fd);
        printf("[PCC] secret: %s is not one of ours\n", path);
        return -1;
    }
    if (read(fd, nonce, NONCE_LEN) != NONCE_LEN
        || read(fd, tag, TAG_LEN) != TAG_LEN) {
        close(fd);
        printf("[PCC] secret: %s has no usable header\n", path);
        return -1;
    }

    /* Whatever is left is ciphertext, and plaintext is the same length. */
    uint8_t *cipher = malloc(outsz ? outsz : 1);
    if (!cipher) {
        close(fd);
        return -1;
    }
    ssize_t clen = read(fd, cipher, outsz);
    close(fd);
    if (clen < 0) {
        free(cipher);
        return -1;
    }

    uint8_t key[KEY_LEN];
    if (legacy && legacy_key(key) != 0) {
        /* An old-format file with no key file left is unrecoverable - there is
         * nothing that can ever decrypt it. Remove it rather than leave a
         * credential-shaped file sitting where websrv will serve it, and let
         * the caller treat it as absent so the user is asked to sign in. */
        printf("[PCC] secret: %s is from the old scheme and its key is gone - "
               "removing it; this sign-in needs doing again\n", path);
        unlink(path);
        free(cipher);
        return -1;
    }
    /* The file names its own key source, so this does not guess: a PIN-mode
     * file is opened with the PIN even on a console that would answer, and a
     * console-id file is opened with the id even when a PIN is set. */
    if (!legacy) {
        int kerr = pin_mode ? derive_key_from_pin(salt, key)
                            : derive_key(salt, key);

        if (kerr != 0) {
            free(cipher);
            if (pin_mode && !g_pin[0]) {
                printf("[PCC] secret: %s needs the PIN you chose\n", path);
            }
            return -1;
        }
    }

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    int outl = 0, total = 0;
    int ok = 0;

    if (ctx
        && EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, NONCE_LEN, NULL) == 1
        && EVP_DecryptInit_ex(ctx, NULL, NULL, key, nonce) == 1
        && EVP_DecryptUpdate(ctx, NULL, &outl,
                             (const uint8_t *)(legacy ? LEGACY_MAGIC
                                               : pin_mode ? PIN_MAGIC : MAGIC),
                             MAGIC_LEN) == 1
        && EVP_DecryptUpdate(ctx, out, &outl, cipher, (int)clen) == 1) {
        total = outl;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, TAG_LEN, tag) == 1
            /* This is the line that matters: a file that has been edited or
             * truncated fails here, and we return -1 rather than handing back
             * a half-decrypted credential. */
            && EVP_DecryptFinal_ex(ctx, (uint8_t *)out + total, &outl) == 1) {
            total += outl;
            ok = 1;
        }
    }
    if (ctx) {
        EVP_CIPHER_CTX_free(ctx);
    }
    free(cipher);

    if (!ok) {
        printf("[PCC] secret: %s did not authenticate - treating it as "
               "absent\n", path);
        return -1;
    }

    /* An old-format file is rewritten the moment it is read - but the key
     * file is NOT deleted here, because it is shared with every other
     * old-format file and deleting it on the first migration destroyed the
     * rest. pcc_secret_migrate_all() does that, once it has dealt with all of
     * them. */
    if (legacy) {
        printf("[PCC] secret: re-encrypting %s with a derived key\n", name);
        pcc_secret_write(name, out, (size_t)total);
    }
    return total;
}

/* Every credential PCC keeps. The list lives here so the migration cannot
 * miss one - a missed name means a file that becomes unreadable the moment
 * the shared key goes. */
static const char *ALL_SECRETS[] = { "xbox", "steam", "hosts", "npsso" };

void pcc_secret_migrate_all(void)
{
    /* fopen, not access: see the note in pcc_xbox.c. access() comes from
     * libkernel and the native app's libkernel is not the payload's - it
     * reports files missing that are not. Here that would quietly skip the
     * migration this guards. */
    if (!pcc_file_exists(LEGACY_KEY_PATH)) {
        return;   /* nothing from the old scheme */
    }

    static uint8_t buf[65536];
    int outstanding = 0;

    for (size_t i = 0; i < sizeof ALL_SECRETS / sizeof ALL_SECRETS[0]; i++) {
        const char *name = ALL_SECRETS[i];
        char path[256];
        path_for(name, path, sizeof path);
        if (!pcc_file_exists(path)) {
            continue;
        }
        /* Reading an old-format file re-encrypts it, as above. A failure here
         * is a file that cannot be recovered - count it, and keep the key so
         * at least nothing else is lost. */
        long got = pcc_secret_read(name, buf, sizeof buf);
        if (got <= 0) {
            printf("[PCC] secret: %s could not be read - leaving the key "
                   "file in place\n", name);
            outstanding++;
        }
    }

    if (outstanding == 0) {
        unlink(LEGACY_KEY_PATH);
        printf("[PCC] secret: every credential now uses a derived key; the "
               "stored key file is gone\n");
    }
}

int pcc_secret_delete(const char *name)
{
    char path[256];
    path_for(name, path, sizeof path);
    return unlink(path) == 0;
}

int pcc_secret_migrate_file(const char *old_path, const char *name)
{
    int fd = open(old_path, O_RDONLY);
    if (fd < 0) {
        return 0;
    }

    /* Big enough for anything PCC keeps: the largest is hosts.dat with a
     * handful of registration records. */
    static uint8_t buf[65536];
    ssize_t n = read(fd, buf, sizeof buf);
    close(fd);
    if (n <= 0) {
        /* An empty leftover is worth removing anyway. */
        unlink(old_path);
        return 0;
    }

    if (pcc_secret_write(name, buf, (size_t)n) != 0) {
        printf("[PCC] secret: could not move %s - leaving it where it is\n",
               old_path);
        return 0;
    }

    /* Read it back before deleting the only copy. */
    static uint8_t check[65536];
    long got = pcc_secret_read(name, check, sizeof check);
    if (got != n || memcmp(check, buf, (size_t)n) != 0) {
        printf("[PCC] secret: %s did not read back - leaving the original\n",
               name);
        return 0;
    }

    if (unlink(old_path) != 0) {
        printf("[PCC] secret: moved %s but could not delete the original: "
               "%s\n", old_path, strerror(errno));
        return 1;
    }
    printf("[PCC] secret: moved %s out of the web-served folder and "
           "encrypted it\n", old_path);
    return 1;
}
