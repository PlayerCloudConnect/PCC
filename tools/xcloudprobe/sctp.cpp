/* sctpprobe - where does usrsctp die on this console?
 *
 * The session probe gets a real encrypted WebRTC connection to Microsoft now:
 * ICE completes, the DTLS handshake finishes, SRTP keys are derived. Then the
 * payload ends, with its last line being libdatachannel's
 *
 *     SCTP connecting (local port=5000, remote port=5000)
 *
 * which is the PLOG_DEBUG at the top of SctpTransport::connect(). Nothing is
 * printed after it and no exception is caught, so it is a hard crash inside
 * usrsctp_bind() or usrsctp_connect(). This console delivers no SIGSEGV to a
 * handler, so there is no trace to read: the way to find it is to print either
 * side of every call and see which line is last.
 *
 * usrsctp over WebRTC uses AF_CONN, which means it never touches a socket -
 * every packet it would send comes back to a callback instead. So this probe
 * needs no network, no sign-in and no cloud session, and runs in seconds. It
 * mirrors what libdatachannel does, in its order, so that a crash here is the
 * same crash.
 *
 * Nothing is sent anywhere and nothing is written to the filesystem.
 */
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include <unistd.h>

#include <usrsctp.h>

/* The PS5's libc is FreeBSD-derived but does not ship timingsafe_bcmp, and
 * usrsctp wants it. Deliberately NOT memcmp: memcmp may return as soon as it
 * finds a difference, and the timing of that leaks how much of a value was
 * correct. This compares every byte whatever it finds. */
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

#define SAY(...)                      \
    do {                              \
        std::printf("[sctpprobe] ");  \
        std::printf(__VA_ARGS__);     \
        std::printf("\n");            \
    } while (0)

static int g_writes = 0;

/* What usrsctp would have put on the wire. libdatachannel hands this to DTLS;
 * the probe only counts it, which is enough to prove the association started
 * talking. */
static int write_cb(void *addr, void *data, size_t len, uint8_t tos,
                    uint8_t set_df)
{
    (void)addr;
    (void)data;
    (void)tos;
    (void)set_df;
    g_writes++;
    SAY("  write callback: %zu bytes (total %d)", len, g_writes);
    return 0;
}

static void debug_cb(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    std::printf("[sctpprobe]   usrsctp: ");
    std::vprintf(fmt, ap);
    va_end(ap);
}

static int recv_cb(struct socket *sock, union sctp_sockstore addr, void *data,
                   size_t len, struct sctp_rcvinfo recv_info, int flags,
                   void *user_data)
{
    (void)sock;
    (void)addr;
    (void)recv_info;
    (void)user_data;
    SAY("  recv callback: %zu bytes, flags 0x%x", len, (unsigned)flags);
    if (data) {
        free(data);
    }
    return 1;
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    SAY("start");

    /* ---- init ---- */
    SAY("1. usrsctp_init(0, write_cb, debug_cb)");
    usrsctp_init(0, write_cb, debug_cb);
    SAY("   returned");

    /* The same sysctls libdatachannel sets, in its order. Any one of them
     * could be the thing that trips: they write into usrsctp's globals. */
    SAY("2. sysctls");
    usrsctp_sysctl_set_sctp_pr_enable(1);
    usrsctp_sysctl_set_sctp_ecn_enable(0);
    usrsctp_sysctl_set_sctp_recvspace(1024 * 1024);
    usrsctp_sysctl_set_sctp_sendspace(1024 * 1024);
    usrsctp_sysctl_set_sctp_max_chunks_on_queue(10 * 1024);
    usrsctp_sysctl_set_sctp_initial_cwnd(10);
    usrsctp_sysctl_set_sctp_max_burst_default(10);
    usrsctp_sysctl_set_sctp_default_cc_module(0);
    usrsctp_sysctl_set_sctp_delayed_sack_time_default(200);
    usrsctp_sysctl_set_sctp_rto_min_default(1000);
    usrsctp_sysctl_set_sctp_rto_max_default(10000);
    usrsctp_sysctl_set_sctp_init_rto_max_default(10000);
    usrsctp_sysctl_set_sctp_rto_initial_default(1000);
    usrsctp_sysctl_set_sctp_init_rtx_max_default(5);
    usrsctp_sysctl_set_sctp_assoc_rtx_max_default(5);
    usrsctp_sysctl_set_sctp_path_rtx_max_default(5);
    usrsctp_sysctl_set_sctp_heartbeat_interval_default(10000);
    SAY("   done");

    /* ---- socket ---- */
    SAY("3. usrsctp_socket(AF_CONN, SOCK_STREAM, IPPROTO_SCTP)");
    struct socket *sock = usrsctp_socket(AF_CONN, SOCK_STREAM, IPPROTO_SCTP,
                                         recv_cb, nullptr, 0, nullptr);
    if (!sock) {
        SAY("RESULT: usrsctp_socket failed, errno=%d", errno);
        return 1;
    }
    SAY("   got a socket");

    /* libdatachannel does this FIRST, and it is the difference that matters:
     * a non-blocking socket makes usrsctp_connect return EINPROGRESS instead
     * of blocking until the association times out. libdatachannel throws for
     * any other errno, and it does so on its own transport thread, where an
     * uncaught exception is std::terminate and the process dies without
     * printing anything. That is what the session probe looked like. */
    SAY("3b. usrsctp_set_non_blocking(sock, 1)");
    if (usrsctp_set_non_blocking(sock, 1)) {
        SAY("   FAILED, errno=%d - libdatachannel throws here", errno);
    } else {
        SAY("   non-blocking");
    }

    /* libdatachannel passes `this`; anything unique will do. The pointer is
     * the "address" usrsctp associates the connection with. It registers at
     * the END of its constructor, after every option, so do the same - order
     * is one of the few things that differs between this probe and the real
     * thing, and the real thing is what crashes. */
    void *me = (void *)&sock;

    /* ---- the options libdatachannel sets ---- */
    /* Every option libdatachannel sets, in its order and with its values, so
     * that a fault here is the same fault. Announced one at a time: this
     * console reports no SIGSEGV, so the last line printed is the diagnosis. */
#define OPT(label, level, name, valp, len)                              \
    do {                                                                \
        SAY("   -> %s", label);                                         \
        if (usrsctp_setsockopt(sock, level, name, valp, len)) {         \
            SAY("      failed, errno=%d", errno);                       \
        }                                                               \
    } while (0)

    SAY("5. setsockopts (libdatachannel's set, in its order)");
    {
        struct linger sol;
        sol.l_onoff = 1;
        sol.l_linger = 0;
        OPT("SO_LINGER", SOL_SOCKET, SO_LINGER, &sol, sizeof sol);

        struct sctp_assoc_value av = {};
        av.assoc_id = SCTP_ALL_ASSOC;
        av.assoc_value = 1;
        OPT("SCTP_ENABLE_STREAM_RESET", IPPROTO_SCTP, SCTP_ENABLE_STREAM_RESET,
            &av, sizeof av);

        int on = 1;
        OPT("SCTP_RECVRCVINFO", IPPROTO_SCTP, SCTP_RECVRCVINFO, &on, sizeof on);

        struct sctp_event se = {};
        se.se_assoc_id = SCTP_ALL_ASSOC;
        se.se_on = 1;
        se.se_type = SCTP_ASSOC_CHANGE;
        OPT("SCTP_EVENT assoc_change", IPPROTO_SCTP, SCTP_EVENT, &se, sizeof se);
        se.se_type = SCTP_SENDER_DRY_EVENT;
        OPT("SCTP_EVENT sender_dry", IPPROTO_SCTP, SCTP_EVENT, &se, sizeof se);
        se.se_type = SCTP_STREAM_RESET_EVENT;
        OPT("SCTP_EVENT stream_reset", IPPROTO_SCTP, SCTP_EVENT, &se, sizeof se);

        int nodelay = 1;
        OPT("SCTP_NODELAY", IPPROTO_SCTP, SCTP_NODELAY, &nodelay,
            sizeof nodelay);

        /* Heartbeats on, path MTU discovery off with a safe value, exactly as
         * libdatachannel computes it: DEFAULT_MTU less SCTP/DTLS/UDP/IPv6
         * headers. RTC_DEFAULT_MTU is 1280 unless overridden. */
        struct sctp_paddrparams spp = {};
        spp.spp_flags = SPP_HB_ENABLE | SPP_PMTUD_DISABLE;
        spp.spp_pathmtu = 1280 - 12 - 48 - 8 - 40;
        OPT("SCTP_PEER_ADDR_PARAMS", IPPROTO_SCTP, SCTP_PEER_ADDR_PARAMS, &spp,
            sizeof spp);

        /* 1024, not 65535: libdatachannel lowers it because usrsctp allocates
         * stream state tables up front. */
        struct sctp_initmsg sinit = {};
        sinit.sinit_num_ostreams = 1024;
        sinit.sinit_max_instreams = 1024;
        OPT("SCTP_INITMSG (1024 streams)", IPPROTO_SCTP, SCTP_INITMSG, &sinit,
            sizeof sinit);

        int level = 0;
        OPT("SCTP_FRAGMENT_INTERLEAVE", IPPROTO_SCTP, SCTP_FRAGMENT_INTERLEAVE,
            &level, sizeof level);

#ifdef SCTP_ACCEPT_ZERO_CHECKSUM
        int edmid = SCTP_EDMID_LOWER_LAYER_DTLS;
        OPT("SCTP_ACCEPT_ZERO_CHECKSUM", IPPROTO_SCTP,
            SCTP_ACCEPT_ZERO_CHECKSUM, &edmid, sizeof edmid);
#else
        SAY("   -> SCTP_ACCEPT_ZERO_CHECKSUM not in this usrsctp");
#endif

        /* get then set, as libdatachannel does. getsockopt on a console libc
         * is as worth watching as the rest. */
        int rcvBuf = 0, sndBuf = 0;
        socklen_t rcvLen = sizeof rcvBuf, sndLen = sizeof sndBuf;
        SAY("   -> getsockopt SO_RCVBUF");
        if (usrsctp_getsockopt(sock, SOL_SOCKET, SO_RCVBUF, &rcvBuf, &rcvLen)) {
            SAY("      failed, errno=%d", errno);
        } else {
            SAY("      %d", rcvBuf);
        }
        SAY("   -> getsockopt SO_SNDBUF");
        if (usrsctp_getsockopt(sock, SOL_SOCKET, SO_SNDBUF, &sndBuf, &sndLen)) {
            SAY("      failed, errno=%d", errno);
        } else {
            SAY("      %d", sndBuf);
        }
        /* libdatachannel raises both to at least its max message size, which
         * defaults to 256 KiB. */
        const int minBuf = 256 * 1024;
        if (rcvBuf < minBuf) {
            rcvBuf = minBuf;
        }
        if (sndBuf < minBuf) {
            sndBuf = minBuf;
        }
        OPT("SO_RCVBUF", SOL_SOCKET, SO_RCVBUF, &rcvBuf, sizeof rcvBuf);
        OPT("SO_SNDBUF", SOL_SOCKET, SO_SNDBUF, &sndBuf, sizeof sndBuf);
    }
    SAY("   done");

    SAY("5b. usrsctp_register_address (last, as libdatachannel does)");
    usrsctp_register_address(me);
    SAY("    registered");

    /* ---- the two calls the session probe died between ---- */
    struct sockaddr_conn local = {};
    local.sconn_family = AF_CONN;
    local.sconn_port = htons(5000);
    local.sconn_addr = me;
#ifdef HAVE_SCONN_LEN
    local.sconn_len = sizeof local;
#endif

    SAY("6. usrsctp_bind(port 5000)");
    if (usrsctp_bind(sock, (struct sockaddr *)&local, sizeof local)) {
        SAY("RESULT: bind failed, errno=%d - which is at least an error "
            "rather than a crash", errno);
        return 1;
    }
    SAY("   bound");

    struct sockaddr_conn remote = local;

    SAY("7. usrsctp_connect(port 5000) - this is where the session probe ended");
    errno = 0;
    int rc = usrsctp_connect(sock, (struct sockaddr *)&remote, sizeof remote);
    int err = errno;
    SAY("   returned %d, errno=%d", rc, err);
    if (rc == 0) {
        SAY("   connected outright");
    } else if (err == EINPROGRESS) {
        SAY("   EINPROGRESS - which is what libdatachannel expects, so this "
            "is not where it dies");
    } else {
        SAY("   *** errno is NOT EINPROGRESS (%d). libdatachannel throws for "
            "anything else, on its own transport thread, where there is no "
            "catch - so the process terminates silently. THIS is the crash. ***",
            err);
    }

    /* An association talking to itself through the write callback will not
     * complete, but it should at least try: a non-zero count proves usrsctp
     * got far enough to emit an INIT. */
    SAY("8. waiting a moment for usrsctp to emit something");
    for (int i = 0; i < 30 && g_writes == 0; i++) {
        usleep(100 * 1000);
    }

    SAY("--- result ---");
    SAY("  write callbacks: %d", g_writes);
    if (g_writes > 0) {
        SAY("*** usrsctp RUNS ON THIS CONSOLE - it emitted an INIT ***");
        SAY("So the crash in the session probe is not usrsctp itself; look at "
            "how libdatachannel drives it.");
    } else {
        SAY("RESULT: no packet was emitted. usrsctp started but will not talk.");
    }

    usrsctp_close(sock);
    usrsctp_deregister_address(me);
    SAY("done");
    return 0;
}
