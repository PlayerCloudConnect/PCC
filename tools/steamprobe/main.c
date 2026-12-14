/* steamprobe - does the Steam Remote Play stack work on this console?
 *
 * ihslib cross-compiles for the PS5 (see scripts/build-steam.sh), but building
 * is not working. Before PCC gets a Steam backend and a UI for it, this proves
 * the parts that could silently fail on a console:
 *
 *   - the library runs at all here: its SDL thread backend, its POSIX UDP
 *     sockets and its protobuf-c decoding;
 *   - a UDP broadcast actually leaves this console and Steam answers it;
 *   - the discovery reply parses into something sensible.
 *
 * Run it over elfldr with Steam running on a PC on the same network and read
 * the output on the socat stream. It only listens and broadcasts: no pairing,
 * no authorization, nothing stored, nothing written.
 *
 * If a host appears here, the whole foundation is sound and only PCC-side
 * plumbing is left. If nothing appears, the question is whether the broadcast
 * is leaving the console - which is worth knowing before writing a UI for it.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <ihslib.h>

/* Identity we present to Steam. A real client persists these so a host
 * remembers it; a probe does not pair, so anything consistent will do. */
#define PROBE_DEVICE_ID 0x5043435052424531ULL   /* "PCCPRBE1" */
static const uint8_t PROBE_SECRET[32] = { 0 };

/* The PC running Steam, for the unicast attempt. Broadcast discovery is tried
 * first and needs no address; this is only for the case where Steam ignores
 * broadcasts, which is what was observed here.
 *
 * Set it for your own network with -DPROBE_UNICAST_HOST=\"192.168.1.50\", or
 * leave it alone and the probe reports the broadcast result only. The default
 * is deliberately not a real address on anyone's network: a probe that ships
 * with someone's PC baked in sends packets at a stranger's machine. */
#ifndef PROBE_UNICAST_HOST
#define PROBE_UNICAST_HOST ""
#endif

static int found;

static void log_fn(IHS_LogLevel level, const char *tag, const char *message)
{
    printf("[ihs:%s] %s: %s\n", IHS_LogLevelName(level), tag ? tag : "-",
           message ? message : "");
}

static void on_discovered(IHS_Client *client, const IHS_HostInfo *host, void *context)
{
    (void)client; (void)context;
    found++;

    char *addr = IHS_IPAddressToString(&host->address.ip);
    printf("\n[steamprobe] *** FOUND A STEAM HOST ***\n");
    printf("[steamprobe]   hostname    %s\n", host->hostname);
    printf("[steamprobe]   address     %s:%u\n", addr ? addr : "?",
           (unsigned)host->address.port);
    printf("[steamprobe]   clientId    %llu\n", (unsigned long long)host->clientId);
    printf("[steamprobe]   instanceId  %llu\n", (unsigned long long)host->instanceId);
    printf("[steamprobe]   ostype      %d\n", (int)host->ostype);
    printf("[steamprobe]   universe    %d\n", (int)host->universe);
    printf("[steamprobe]   in a game   %s\n", host->gamesRunning ? "yes" : "no");
    printf("\n");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);

    printf("[steamprobe] start - looking for Steam on the LAN\n");

    IHS_Init();

    IHS_ClientConfig config;
    memset(&config, 0, sizeof config);
    config.deviceId = PROBE_DEVICE_ID;
    config.secretKey = PROBE_SECRET;
    config.deviceName = "PCC probe";

    IHS_Client *client = IHS_ClientCreate(&config);
    if (!client) {
        printf("[steamprobe] RESULT: IHS_ClientCreate failed - the library could "
               "not start here.\n");
        IHS_Quit();
        return 1;
    }
    IHS_ClientSetLogFunction(client, log_fn);

    IHS_ClientDiscoveryCallbacks dcb;
    memset(&dcb, 0, sizeof dcb);
    dcb.discovered = on_discovered;
    IHS_ClientSetDiscoveryCallbacks(client, &dcb, NULL);

    /* Re-broadcast every second rather than once, so a host that is slow to
     * answer, or a reply lost on the way back, still gets seen. */
    if (!IHS_ClientStartDiscovery(client, 1000)) {
        printf("[steamprobe] RESULT: StartDiscovery failed: %s\n",
               IHS_ClientError(client));
        IHS_ClientDestroy(client);
        IHS_Quit();
        return 1;
    }

    printf("[steamprobe] broadcasting for 8 seconds...\n");
    for (int i = 0; i < 8 && !found; i++) {
        sleep(1);
    }

    /* Current Steam appears to ignore the broadcast: a passive listener on the
     * discovery port proved that packets from the PC - unicast AND broadcast -
     * do reach this console, so the path is open and the request is being
     * declined. This fork can ask one address directly. */
    if (!found && PROBE_UNICAST_HOST[0] == '\0') {
        printf("[steamprobe] broadcast unanswered, and no unicast host is "
               "set - rebuild with -DPROBE_UNICAST_HOST=\\\"<your PC>\\\" to "
               "ask one directly\n");
    } else if (!found) {
        IHS_SocketAddress addr;
        memset(&addr, 0, sizeof addr);
        if (!IHS_IPAddressFromString(&addr.ip, PROBE_UNICAST_HOST)) {
            printf("[steamprobe] could not parse %s\n", PROBE_UNICAST_HOST);
        } else {
            addr.port = 0;      /* 0 means the default discovery port */
            printf("[steamprobe] broadcast unanswered - asking %s directly\n",
                   PROBE_UNICAST_HOST);
            if (!IHS_ClientDiscoverAddress(client, &addr)) {
                printf("[steamprobe] DiscoverAddress failed: %s\n",
                       IHS_ClientError(client));
            }
            for (int i = 0; i < 10 && !found; i++) {
                sleep(1);
            }
        }
    }

    IHS_ClientStopDiscovery(client);
    IHS_ClientStop(client);
    IHS_ClientThreadedJoin(client);
    IHS_ClientDestroy(client);
    IHS_Quit();

    if (found) {
        printf("[steamprobe] RESULT: %d host(s) answered. The stack works on "
               "this console.\n", found);
    } else {
        printf("[steamprobe] RESULT: nothing answered. Either Steam is not "
               "running on a PC on this network, or the broadcast is not "
               "leaving the console.\n");
    }
    return found ? 0 : 2;
}
