/* pccput - one-shot file receiver for deploying PCC to the console.
 *
 * The console here runs websrv (read-only /fs) and elfldr, and no FTP server,
 * so there is no way to push a build onto it. This is that way: a small
 * payload sent over elfldr (port 9021) that listens once on port 9123,
 * receives a set of files, writes them under /data/homebrew/, and exits.
 *
 *   make -C tools/pccput deploy PS5_HOST=<console ip>   # start the receiver
 *   python3 scripts/deploy.py <console ip> dist/PCC     # push the build
 *
 * Writing into /data needs more privilege than a payload starts with, so the
 * process escalates its own credentials first (the same authid/caps dance the
 * SDK's test_privileges sample uses) and drops them again before exiting.
 *
 * Paths are accepted only under /data/homebrew/ and may not contain "..", so a
 * mistake at the other end cannot write outside the homebrew tree.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <strings.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

#include <ps5/kernel.h>

#define PCC_PORT      9123
#define PCC_MAGIC     "PCCPUT01"
#define ALLOWED_ROOT  "/data/homebrew/"
#define MAX_PATH_LEN  1024
#define MAX_FILE_SIZE (256ull * 1024 * 1024)

/* System notification (hand-declared; not in the SDK headers). */
typedef struct notify_request {
    char useless1[45];
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

static void notify(const char *msg)
{
    notify_request_t req;
    bzero(&req, sizeof req);
    strncpy(req.message, msg, sizeof req.message - 1);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

/* ----- privilege escalation (restored before exit) ---------------------- */

static uint64_t saved_authid;
static uint8_t  saved_caps[16];
static int      escalated;

static int escalate(void)
{
    static const uint8_t privcaps[16] = {
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
    };
    pid_t pid = getpid();

    if (!(saved_authid = kernel_get_ucred_authid(pid))) {
        return -1;
    }
    if (kernel_get_ucred_caps(pid, saved_caps)) {
        return -1;
    }
    if (kernel_set_ucred_authid(pid, 0x4800000000010003l)) {
        return -1;
    }
    if (kernel_set_ucred_caps(pid, privcaps)) {
        kernel_set_ucred_authid(pid, saved_authid);
        return -1;
    }
    escalated = 1;
    return 0;
}

static void restore(void)
{
    if (!escalated) {
        return;
    }
    pid_t pid = getpid();
    kernel_set_ucred_authid(pid, saved_authid);
    kernel_set_ucred_caps(pid, saved_caps);
    escalated = 0;
}

/* ----- socket helpers --------------------------------------------------- */

static int read_all(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    while (len) {
        ssize_t n = read(fd, p, len);
        if (n <= 0) {
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int read_u32(int fd, uint32_t *out)
{
    uint8_t b[4];
    if (read_all(fd, b, 4)) {
        return -1;
    }
    *out = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16)
         | ((uint32_t)b[2] << 8)  | (uint32_t)b[3];
    return 0;
}

static int read_u64(int fd, uint64_t *out)
{
    uint8_t b[8];
    if (read_all(fd, b, 8)) {
        return -1;
    }
    *out = 0;
    for (int i = 0; i < 8; i++) {
        *out = (*out << 8) | b[i];
    }
    return 0;
}

static int write_u32(int fd, uint32_t v)
{
    uint8_t b[4] = {
        (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v
    };
    return (write(fd, b, 4) == 4) ? 0 : -1;
}

/* ----- file writing ----------------------------------------------------- */

/* Reject anything that isn't a plain path under the homebrew tree. */
static int path_ok(const char *path)
{
    if (strncmp(path, ALLOWED_ROOT, strlen(ALLOWED_ROOT)) != 0) {
        return 0;
    }
    if (strstr(path, "..") || strstr(path, "//")) {
        return 0;
    }
    return 1;
}

/* mkdir -p for every parent directory of `path`. */
static int make_parents(const char *path)
{
    char tmp[MAX_PATH_LEN];
    snprintf(tmp, sizeof tmp, "%s", path);

    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
            return -1;
        }
        *p = '/';
    }
    return 0;
}

/* Receive data_len bytes from fd into path. Returns 0 or an errno. */
static int recv_file(int fd, const char *path, uint64_t data_len)
{
    if (make_parents(path) != 0) {
        return errno ? errno : EIO;
    }
    /* Write beside the target and rename, so a half-sent file never replaces a
     * working one (and an ELF being overwritten in place can't be launched). */
    char tmp[MAX_PATH_LEN];
    snprintf(tmp, sizeof tmp, "%s.pccput", path);

    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (out < 0) {
        return errno ? errno : EIO;
    }

    static uint8_t buf[256 * 1024];
    uint64_t left = data_len;
    int err = 0;
    while (left) {
        size_t want = (left < sizeof buf) ? (size_t)left : sizeof buf;
        ssize_t n = read(fd, buf, want);
        if (n <= 0) {
            err = ECONNRESET;
            break;
        }
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w <= 0) {
                err = errno ? errno : EIO;
                break;
            }
            off += w;
        }
        if (err) {
            break;
        }
        left -= (uint64_t)n;
    }
    close(out);

    if (err) {
        unlink(tmp);
        return err;
    }
    if (rename(tmp, path) != 0) {
        err = errno ? errno : EIO;
        unlink(tmp);
        return err;
    }
    return 0;
}

int main(void)
{
    printf("[pccput] starting\n");

    if (escalate() != 0) {
        printf("[pccput] privilege escalation failed - writes may be denied\n");
    }

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) {
        perror("socket");
        restore();
        return 1;
    }
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PCC_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(srv, (struct sockaddr *)&addr, sizeof addr) != 0) {
        perror("bind");
        close(srv);
        restore();
        notify("pccput: port 9123 busy - reboot and retry");
        return 1;
    }
    if (listen(srv, 1) != 0) {
        perror("listen");
        close(srv);
        restore();
        return 1;
    }

    char msg[128];
    snprintf(msg, sizeof msg, "pccput: waiting on port %d", PCC_PORT);
    printf("[pccput] %s\n", msg);
    notify(msg);

    int fd = accept(srv, NULL, NULL);
    close(srv);
    if (fd < 0) {
        perror("accept");
        restore();
        return 1;
    }
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

    char magic[sizeof PCC_MAGIC - 1];
    if (read_all(fd, magic, sizeof magic)
        || memcmp(magic, PCC_MAGIC, sizeof magic) != 0) {
        printf("[pccput] bad magic\n");
        close(fd);
        restore();
        notify("pccput: unexpected client, aborted");
        return 1;
    }

    int files = 0, failed = 0;
    for (;;) {
        uint32_t path_len;
        if (read_u32(fd, &path_len)) {
            failed++;
            break;
        }
        if (path_len == 0) {
            break;               /* end of stream */
        }
        if (path_len >= MAX_PATH_LEN) {
            failed++;
            break;
        }
        char path[MAX_PATH_LEN];
        if (read_all(fd, path, path_len)) {
            failed++;
            break;
        }
        path[path_len] = '\0';

        uint64_t data_len;
        if (read_u64(fd, &data_len) || data_len > MAX_FILE_SIZE) {
            failed++;
            break;
        }

        int err;
        if (!path_ok(path)) {
            printf("[pccput] refused %s\n", path);
            err = EPERM;
            /* Still drain the payload so the stream stays in sync. */
            static uint8_t sink[64 * 1024];
            uint64_t left = data_len;
            while (left) {
                size_t want = (left < sizeof sink) ? (size_t)left : sizeof sink;
                ssize_t n = read(fd, sink, want);
                if (n <= 0) {
                    break;
                }
                left -= (uint64_t)n;
            }
        } else {
            err = recv_file(fd, path, data_len);
            printf("[pccput] %s %s (%llu bytes)\n", err ? "FAIL" : "ok", path,
                   (unsigned long long)data_len);
        }
        if (err) {
            failed++;
        } else {
            files++;
        }
        if (write_u32(fd, (uint32_t)err)) {
            break;
        }
    }

    write_u32(fd, 0);
    close(fd);
    restore();

    snprintf(msg, sizeof msg, "pccput: %d file(s) written, %d failed", files, failed);
    printf("[pccput] %s\n", msg);
    notify(msg);
    return failed ? 1 : 0;
}
