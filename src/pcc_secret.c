/* PCC — see pcc_secret.h. */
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

/* libSceRandom, declared by hand: the SDK ships the import library but no
 * header. A key wants real randomness, not a hash of the clock. */
int sceRandomGetRandomNumber(uint8_t *buf, size_t size);

#define KEY_PATH   PCC_SECRET_DIR "/key"
#define KEY_LEN    32   /* AES-256 */
#define NONCE_LEN  12   /* 96 bits, what GCM is specified for */
#define TAG_LEN    16
#define MAGIC      "PCCSEC01"
#define MAGIC_LEN  8

/* Header on disk: magic, nonce, tag, then the ciphertext. */
#define HDR_LEN (MAGIC_LEN + NONCE_LEN + TAG_LEN)

static int ensure_dir(void)
{
    if (mkdir(PCC_SECRET_DIR, 0700) == 0 || errno == EEXIST) {
        return 0;
    }
    printf("[PCC] secret: cannot make %s: %s\n", PCC_SECRET_DIR,
           strerror(errno));
    return -1;
}

/* The key, made once and kept. */
static int load_key(uint8_t key[KEY_LEN])
{
    if (ensure_dir() != 0) {
        return -1;
    }

    int fd = open(KEY_PATH, O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, key, KEY_LEN);
        close(fd);
        if (n == KEY_LEN) {
            return 0;
        }
        /* A short key file is damaged. Starting again loses whatever was
         * encrypted with the old one, which is a sign-in and not data - so
         * say so and carry on rather than refusing to run. */
        printf("[PCC] secret: key file was %zd bytes, making a new one - "
               "stored sign-ins will need doing again\n", n);
    }

    if (sceRandomGetRandomNumber(key, KEY_LEN) != 0) {
        printf("[PCC] secret: the console's RNG refused - not storing "
               "anything rather than storing it weakly\n");
        return -1;
    }

    fd = open(KEY_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        printf("[PCC] secret: cannot write the key: %s\n", strerror(errno));
        return -1;
    }
    int ok = write(fd, key, KEY_LEN) == KEY_LEN;
    close(fd);
    return ok ? 0 : -1;
}

static void path_for(const char *name, char *out, size_t outsz)
{
    snprintf(out, outsz, "%s/%s.enc", PCC_SECRET_DIR, name);
}

int pcc_secret_write(const char *name, const void *data, size_t len)
{
    uint8_t key[KEY_LEN];
    if (load_key(key) != 0) {
        return -1;
    }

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
        && EVP_EncryptUpdate(ctx, NULL, &outl, (const uint8_t *)MAGIC,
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
    int ok = write(fd, MAGIC, MAGIC_LEN) == MAGIC_LEN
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

    uint8_t magic[MAGIC_LEN], nonce[NONCE_LEN], tag[TAG_LEN];
    if (read(fd, magic, MAGIC_LEN) != MAGIC_LEN
        || memcmp(magic, MAGIC, MAGIC_LEN) != 0
        || read(fd, nonce, NONCE_LEN) != NONCE_LEN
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
    if (load_key(key) != 0) {
        free(cipher);
        return -1;
    }

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    int outl = 0, total = 0;
    int ok = 0;

    if (ctx
        && EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, NONCE_LEN, NULL) == 1
        && EVP_DecryptInit_ex(ctx, NULL, NULL, key, nonce) == 1
        && EVP_DecryptUpdate(ctx, NULL, &outl, (const uint8_t *)MAGIC,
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
    return total;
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
