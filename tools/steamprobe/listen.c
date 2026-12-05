/* steamlisten - is the network path to Steam open at all?
 *
 * steamprobe sends discovery broadcasts and nothing answers, even with Steam
 * running and listening on 27036 on the same subnet. That leaves two very
 * different causes, and this separates them:
 *
 *   - If packets from the PC arrive here, the path is open in both directions
 *     and Steam is choosing not to answer what we send. That points at the
 *     protocol: this ihslib predates Steam's newer handshake.
 *   - If nothing arrives at all, the traffic is being stopped - a firewall on
 *     the PC, or the console not seeing broadcast traffic - and the library is
 *     not the problem.
 *
 * Steam announces itself on the discovery port periodically, so a passive
 * listener is enough; nothing needs to be sent. Binds UDP 27036, prints
 * whatever turns up for 30 seconds, writes nothing.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define STEAM_DISCOVERY_PORT 27036
#define LISTEN_SECONDS 30

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("[steamlisten] binding UDP %d for %d seconds\n",
           STEAM_DISCOVERY_PORT, LISTEN_SECONDS);

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        printf("[steamlisten] socket failed: %s\n", strerror(errno));
        return 1;
    }

    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    /* Broadcast traffic is the point of the exercise. */
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(STEAM_DISCOVERY_PORT);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        printf("[steamlisten] bind failed: %s\n", strerror(errno));
        close(fd);
        return 1;
    }

    /* Wake up once a second so the loop can count down rather than block. */
    struct timeval tv = { 1, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    int packets = 0;
    for (int sec = 0; sec < LISTEN_SECONDS; sec++) {
        unsigned char buf[2048];
        struct sockaddr_in from;
        socklen_t fromlen = sizeof from;
        ssize_t n = recvfrom(fd, buf, sizeof buf, 0,
                             (struct sockaddr *)&from, &fromlen);
        if (n <= 0) {
            continue;
        }
        packets++;
        printf("[steamlisten] %zd bytes from %s:%u\n", n,
               inet_ntoa(from.sin_addr), (unsigned)ntohs(from.sin_port));
        int show = (int)(n < 48 ? n : 48);
        printf("[steamlisten]   ");
        for (int i = 0; i < show; i++) {
            printf("%02x ", buf[i]);
        }
        printf("%s\n", n > show ? "..." : "");
    }

    close(fd);
    if (packets) {
        printf("[steamlisten] RESULT: %d packet(s) arrived. The path is open, "
               "so Steam is declining to answer what we send - suspect the "
               "protocol version, not the network.\n", packets);
    } else {
        printf("[steamlisten] RESULT: nothing arrived in %d seconds. The "
               "traffic is being stopped before it reaches this console, so "
               "the library is not at fault.\n", LISTEN_SECONDS);
    }
    return packets ? 0 : 2;
}
