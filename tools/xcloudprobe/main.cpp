/* xcloudprobe - does a WebRTC stack actually RUN on this console?
 *
 * libdatachannel cross-compiles for the PS5 cleanly (scripts/build-xcloud.sh),
 * but building is not running, and xCloud is WebRTC end to end. Two things
 * could fail here and only the console can say:
 *
 *   - the C++ runtime. This is PCC's first C++ dependency: libdatachannel is
 *     C++17 and leans on exceptions, threads and the standard library.
 *   - ICE gathering. libjuice has to enumerate the console's own network
 *     interfaces to produce host candidates, and getifaddrs() is exactly the
 *     sort of call a console libc may not have. Without candidates there is no
 *     connection, so this is the real question.
 *
 * So: build a PeerConnection, open a data channel, create an offer, and wait
 * for gathering to finish. If an SDP with at least one host candidate comes
 * out, the transport is viable and the rest of xCloud is protocol plumbing.
 *
 * Nothing is sent anywhere. No Microsoft endpoint is contacted, no account is
 * involved, nothing is written to the filesystem - this only talks to the
 * local network stack.
 *
 * Run it over elfldr and read the output on the socat stream.
 */
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include <cerrno>
#include <netdb.h>
#include <sys/socket.h>

#include <rtc/rtc.hpp>

/* The PS5's libc is FreeBSD-derived but does not ship timingsafe_bcmp, which
 * libsrtp wants for comparing authentication tags. Deliberately NOT memcmp:
 * memcmp may return as soon as it finds a difference, and the timing of that
 * leaks how much of a tag was correct. This compares every byte whatever it
 * finds, which is the whole point of the function. */
extern "C" int timingsafe_bcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = static_cast<const unsigned char *>(a);
    const unsigned char *q = static_cast<const unsigned char *>(b);
    unsigned char diff = 0;
    for (size_t i = 0; i < n; i++) {
        diff |= static_cast<unsigned char>(p[i] ^ q[i]);
    }
    return diff != 0;
}

/* Run 1 died here: libjuice resolves its binding address with getaddrinfo and
 * got errno 2 on this console, so no UDP socket and no candidates. Plain
 * sockets work (the Steam probe broadcasts fine), so it is the resolver that
 * is unavailable, not the network. Find out exactly which forms it accepts -
 * that decides whether a numeric bind address is enough to get past it. */
static void probe_getaddrinfo(void)
{
    struct { const char *node; const char *serv; int flags; const char *what; } cases[] = {
        { "0.0.0.0", nullptr, AI_PASSIVE,                   "0.0.0.0 passive" },
        { "0.0.0.0", nullptr, AI_PASSIVE | AI_NUMERICHOST,   "0.0.0.0 passive+numeric" },
        { "0.0.0.0", "0",     AI_PASSIVE | AI_NUMERICHOST,   "0.0.0.0:0 passive+numeric" },
        { nullptr,   "0",     AI_PASSIVE,                    "NULL:0 passive" },
        { "127.0.0.1", nullptr, AI_NUMERICHOST,              "127.0.0.1 numeric" },
        { "192.168.1.50", nullptr, AI_NUMERICHOST,          "the console's own IP" },
    };

    std::printf("[xcloudprobe] --- what getaddrinfo accepts here ---\n");
    for (auto &c : cases) {
        struct addrinfo hints;
        std::memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        hints.ai_flags = c.flags;
        struct addrinfo *res = nullptr;
        int rc = getaddrinfo(c.node, c.serv, &hints, &res);
        std::printf("[xcloudprobe]   %-28s rc=%d errno=%d%s\n", c.what, rc, errno,
                    rc == 0 ? "  OK" : "");
        if (res) {
            freeaddrinfo(res);
        }
    }
    std::printf("[xcloudprobe] --- end ---\n");
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("[xcloudprobe] start\n");

    probe_getaddrinfo();

    try {
        /* Everything libdatachannel logs, so a failure explains itself. */
        rtc::InitLogger(rtc::LogLevel::Info);
        std::printf("[xcloudprobe] logger up; libdatachannel is alive\n");

        /* No ICE servers, exactly as psbox configures it for xCloud: the
         * server supplies its candidates and we supply host ones. That also
         * means this probe needs no internet at all. */
        rtc::Configuration config;
        config.disableAutoNegotiation = true;
        /* A numeric bind address, so libjuice has nothing to resolve. If the
         * resolver is the only thing missing, this is the whole fix. */
        config.bindAddress = "0.0.0.0";
        std::printf("[xcloudprobe] bindAddress set to 0.0.0.0\n");

        auto pc = std::make_shared<rtc::PeerConnection>(config);
        std::printf("[xcloudprobe] PeerConnection created\n");

        int candidates = 0;
        bool gathered = false;

        pc->onLocalCandidate([&](rtc::Candidate c) {
            candidates++;
            std::printf("[xcloudprobe] candidate %d: %s\n", candidates,
                        std::string(c).c_str());
        });
        pc->onGatheringStateChange([&](rtc::PeerConnection::GatheringState s) {
            std::printf("[xcloudprobe] gathering state -> %d\n", (int)s);
            if (s == rtc::PeerConnection::GatheringState::Complete) {
                gathered = true;
            }
        });
        pc->onStateChange([](rtc::PeerConnection::State s) {
            std::printf("[xcloudprobe] pc state -> %d\n", (int)s);
        });

        /* The four channels xCloud opens, in its order, with the same
         * settings - input is unordered and unreliable there. Creating them
         * exercises usrsctp's stream setup. */
        auto chat = pc->createDataChannel("chat");
        auto control = pc->createDataChannel("control");
        rtc::DataChannelInit input_init;
        input_init.reliability.unordered = true;
        input_init.reliability.maxRetransmits = 0;
        auto input = pc->createDataChannel("input", input_init);
        auto message = pc->createDataChannel("message");
        std::printf("[xcloudprobe] four data channels created\n");

        /* A recv-only H.264 video track, as the real client needs. This is
         * what pulls in libsrtp. */
        rtc::Description::Video video("1", rtc::Description::Direction::RecvOnly);
        video.addH264Codec(102);
        auto track = pc->addTrack(video);
        std::printf("[xcloudprobe] H.264 recv-only track added (%s)\n",
                    track ? "ok" : "null");

        pc->setLocalDescription(rtc::Description::Type::Offer);
        std::printf("[xcloudprobe] local description set; gathering...\n");

        for (int i = 0; i < 100 && !gathered; i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        auto desc = pc->localDescription();
        if (desc) {
            std::string sdp = std::string(desc.value());
            std::printf("[xcloudprobe] --- offer SDP (%zu bytes) ---\n", sdp.size());
            std::printf("%s\n", sdp.c_str());
            std::printf("[xcloudprobe] --- end SDP ---\n");
        } else {
            std::printf("[xcloudprobe] no local description was produced\n");
        }

        std::printf("[xcloudprobe] RESULT: %d candidate(s), gathering %s\n",
                    candidates, gathered ? "complete" : "DID NOT COMPLETE");
        if (candidates > 0) {
            std::printf("[xcloudprobe] *** WebRTC works on this console ***\n");
        } else {
            std::printf("[xcloudprobe] no candidates - interface enumeration is "
                        "the thing to look at (getifaddrs on this libc)\n");
        }

        pc->close();
    } catch (const std::exception &e) {
        std::printf("[xcloudprobe] EXCEPTION: %s\n", e.what());
        return 1;
    }

    std::printf("[xcloudprobe] done\n");
    return 0;
}
