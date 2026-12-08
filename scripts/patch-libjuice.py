#!/usr/bin/env python3
"""Make libjuice able to open its UDP socket on a PS5.

libjuice asks getaddrinfo for the address to bind to, and this console's
resolver cannot answer that question in any useful form:

    getaddrinfo("0.0.0.0", "0")   EAI_SERVICE (9) - any service string is
                                  rejected, which the force-included shim in
                                  scripts/ps5-getaddrinfo-compat.h works
                                  around by retrying with a NULL service
    getaddrinfo("::",      "0")   fails outright, errno 25
    getaddrinfo(NULL,      "0")   the shim's retry would pass NULL for both
                                  node and service, which is invalid

So "0.0.0.0" was the only string that got a socket at all - and it gets an
IPv4 one. That matters because xCloud offers two candidates, one IPv4 and one
IPv6 on port 9002, and an IPv4-only socket answers EPERM when libjuice tries
to send to the IPv6 one:

    juice: Send failed, errno=1
    juice: STUN message send failed

Measured on the console with tools/xcloudprobe/session.cpp: that network has
working IPv6, a dual-stack socket sends to an IPv4 peer happily, and the
advertised IPv4 candidate never answered a connectivity check in seven runs.

The lookup was only ever building a wildcard sockaddr, so on Prospero this
builds it directly and skips the resolver, preferring a dual-stack IPv6 socket
and falling back to IPv4. libjuice clears IPV6_V6ONLY itself, so one socket
covers both families.

Idempotent: run it as often as you like. Called by scripts/setup-xcloud.sh.
"""
import io
import os
import sys

MARKER = "__PROSPERO__ /* PCC: resolver-free bind */"

ANCHOR = """socket_t udp_create_socket(const udp_socket_config_t *config) {
	// Obtain local Address
	struct addrinfo *ai_list = NULL;"""

INSERT = """socket_t udp_create_socket(const udp_socket_config_t *config) {
#ifdef """ + MARKER + """
	// The PS5's resolver cannot produce a binding address: every service
	// string is refused with EAI_SERVICE, "::" fails outright, and a NULL
	// node with a NULL service is not a question getaddrinfo answers. This
	// lookup only ever built a wildcard sockaddr, so build one here and skip
	// the resolver entirely.
	//
	// IPv6 first, and dual-stack (create_socket_for_addrinfo clears
	// IPV6_V6ONLY), because xCloud advertises an IPv6 endpoint alongside its
	// IPv4 one and an IPv4-only socket cannot send to it - sendto returns
	// EPERM, every connectivity check on that pair dies, and ICE never
	// connects. See scripts/patch-libjuice.py for the measurements.
	{
		struct sockaddr_in6 any6;
		struct sockaddr_in any4;
		memset(&any6, 0, sizeof(any6));
		memset(&any4, 0, sizeof(any4));
		any6.sin6_family = AF_INET6;
		any4.sin_family = AF_INET;
		any4.sin_addr.s_addr = htonl(INADDR_ANY);

		int want6 = 1, want4 = 1;
		if (config->bind_address) {
			if (inet_pton(AF_INET6, config->bind_address, &any6.sin6_addr) == 1)
				want4 = 0;
			else if (inet_pton(AF_INET, config->bind_address, &any4.sin_addr) == 1)
				want6 = 0;
			else
				JLOG_WARN("Binding address %s is not numeric; binding to any",
				          config->bind_address);
		}

		struct addrinfo ai6, ai4;
		memset(&ai6, 0, sizeof(ai6));
		memset(&ai4, 0, sizeof(ai4));
		ai6.ai_family = AF_INET6;
		ai6.ai_socktype = SOCK_DGRAM;
		ai6.ai_protocol = IPPROTO_UDP;
		ai6.ai_addr = (struct sockaddr *)&any6;
		ai6.ai_addrlen = sizeof(any6);
		ai4.ai_family = AF_INET;
		ai4.ai_socktype = SOCK_DGRAM;
		ai4.ai_protocol = IPPROTO_UDP;
		ai4.ai_addr = (struct sockaddr *)&any4;
		ai4.ai_addrlen = sizeof(any4);

		if (want6) {
			socket_t sock = create_socket_for_addrinfo(config, &ai6);
			if (sock != INVALID_SOCKET) {
				JLOG_INFO("UDP socket opened dual-stack (IPv6)");
				return sock;
			}
			JLOG_WARN("Dual-stack UDP socket failed; trying IPv4");
		}
		if (want4) {
			socket_t sock = create_socket_for_addrinfo(config, &ai4);
			if (sock != INVALID_SOCKET) {
				JLOG_INFO("UDP socket opened IPv4-only");
				return sock;
			}
		}
		JLOG_ERROR("UDP socket opening failed");
		return INVALID_SOCKET;
	}
#endif
	// Obtain local Address
	struct addrinfo *ai_list = NULL;"""



# ---------------------------------------------------------------------------
# Second patch: trust the transport, not the resolver, for a candidate's
# socket type.
#
# ice_resolve_candidate asks getaddrinfo for SOCK_DGRAM when the candidate is
# a UDP one, then copies ai->ai_socktype from the answer. This console's
# resolver ignores that hint and answers SOCK_STREAM, so every UDP candidate
# arrives marked as TCP - and conn_poll_send then takes its TCP branch:
#
#     Send failed: ret=-1, dst socktype=1 (TCP branch), SOCK_STREAM=1 SOCK_DGRAM=2
#
# Not one UDP packet leaves the console, so the server never answers a
# connectivity check and ICE times out with nothing to show. tcp_ice_write's
# return code is logged by libjuice as "Send failed, errno=%d", and -1 prints
# as errno=1, which reads exactly like EPERM from the network stack - that
# cost nine runs of chasing a kernel refusal that was never happening.
#
# The candidate's transport already says what it is, so use that.
SOCKTYPE_ANCHOR = """		if (ai->ai_family == AF_INET || ai->ai_family == AF_INET6) {
			candidate->resolved.len = (socklen_t)ai->ai_addrlen;
			memcpy(&candidate->resolved.addr, ai->ai_addr, ai->ai_addrlen);
			candidate->resolved.socktype = ai->ai_socktype;
			break;
		}"""

SOCKTYPE_FIX = """		if (ai->ai_family == AF_INET || ai->ai_family == AF_INET6) {
			candidate->resolved.len = (socklen_t)ai->ai_addrlen;
			memcpy(&candidate->resolved.addr, ai->ai_addr, ai->ai_addrlen);
#ifdef __PROSPERO__ /* PCC: trust the transport, not the resolver */
			// This console's getaddrinfo ignores ai_socktype and answers
			// SOCK_STREAM for everything. A UDP candidate marked SOCK_STREAM
			// goes down conn_poll_send's TCP branch and no UDP is ever sent,
			// so ICE cannot connect. The transport is not in doubt.
			candidate->resolved.socktype =
			    candidate->transport == ICE_CANDIDATE_TRANSPORT_UDP ? SOCK_DGRAM
			                                                       : SOCK_STREAM;
#else
			candidate->resolved.socktype = ai->ai_socktype;
#endif
			break;
		}"""


# ---------------------------------------------------------------------------
# Third patch: never read the interrupt pipe without asking poll first.
#
# conn_poll_process drains the pipe that wakes its own poll loop with
#
#     char dummy;
#     while (read(interrupt_pfd->fd, &dummy, 1) > 0) { }
#
# which terminates only on a non-blocking descriptor, where the read that finds
# it empty returns EAGAIN. libjuice sets that up with
# fcntl(pipefds[i], F_SETFL, O_NONBLOCK) and does not check the result, which
# is reasonable, because that call does not fail on any other platform.
#
# On a PS5 title it does not work, and not in the way first assumed. Measured
# in this order, each line costing a launch:
#
#   F_SETFL O_NONBLOCK on a UDP socket                 -1, errno 13 (EACCES)
#   ioctl FIONBIO on the same socket                   -1, errno 13
#   F_GETFL on the same socket                          6 = O_RDWR|O_NONBLOCK
#   socketpair(..., SOCK_STREAM | SOCK_NONBLOCK, ...)   accepted
#   F_GETFL on both of its ends                         6 and 6 - flag IS set
#   read() of that empty socket                         blocked for ever
#
# So the flag can be read, cannot be written, and is not honoured even when it
# is set at creation. No arrangement of flags makes this loop exit. The
# consequence was a connections thread that stopped dead after two poll
# iterations, no connectivity check ever sent, and PCC reporting no path to a
# service that was sitting there waiting for one.
#
# poll(), by contrast, is honoured exactly: rc=0 after 151ms on an empty
# descriptor, rc=1 at 0ms on a ready one. So ask poll, and read only what poll
# says is waiting. Then the read can never be the call that blocks.
DRAIN_MARKER = "PCC: ask poll before every read"

DRAIN_ANCHOR = (
    "\t\tchar dummy;\n"
    "\t\twhile (read(interrupt_pfd->fd, &dummy, 1) > 0) {\n"
    "\t\t\t// Ignore\n"
    "\t\t}\n"
)

DRAIN_FIX = (
    "\t\t// " + DRAIN_MARKER + ".\n"
    "\t\t//\n"
    "\t\t// This loop relied on O_NONBLOCK making the read that finds the\n"
    "\t\t// pipe empty return EAGAIN. A PS5 title reports that flag as set,\n"
    "\t\t// refuses every attempt to change it, and does not honour it: the\n"
    "\t\t// read blocks, this thread never returns, and no connectivity\n"
    "\t\t// check is ever sent. poll() is honoured here, so nothing is read\n"
    "\t\t// that poll has not already said is waiting.\n"
    "\t\tchar dummy;\n"
    "\t\tstruct pollfd drain_pfd;\n"
    "\t\tdrain_pfd.fd = interrupt_pfd->fd;\n"
    "\t\tdrain_pfd.events = POLLIN;\n"
    "\t\tfor (;;) {\n"
    "\t\t\tdrain_pfd.revents = 0;\n"
    "\t\t\tif (poll(&drain_pfd, 1, 0) != 1)\n"
    "\t\t\t\tbreak;\n"
    "\t\t\tif (!(drain_pfd.revents & POLLIN))\n"
    "\t\t\t\tbreak;\n"
    "\t\t\tif (read(interrupt_pfd->fd, &dummy, 1) <= 0)\n"
    "\t\t\t\tbreak;\n"
    "\t\t}\n"
)


# ---------------------------------------------------------------------------
# Fourth patch: make agent_bookkeeping say what it sees. NOT APPLIED.
#
# Kept because it answered the question and would answer it again, and because
# what it found is worth leaving written down. It is not called from main():
# it logs once per bookkeeping pass, and bookkeeping now runs on every batch of
# arriving datagrams, which during a stream is hundreds of lines a second.
#
# What it was for: ICE reached a successful connectivity check two and a half
# seconds in:
#
#     Candidate pair check succeeded
#
# and then the agent never advanced. It stayed in "connecting", libjuice never
# logged "Changing state to connected", libdatachannel's IceState stayed
# "checking", and after the give-up timer the peer connection closed. Microsoft
# keeps sending Binding requests throughout and PCC answers every one, so the
# path works both ways; what never happens is nomination.
#
# The cause is narrowed to one variable. Both "New selected pair" (Debug) and
# the transition to connected live inside `if (selected_pair)`, and neither
# appears in the log, so selected_pair is NULL on every pass - even though the
# check that succeeded set its pair's state to SUCCEEDED, which is exactly the
# condition that should set it:
#
#     } else if (pair->state == ICE_CANDIDATE_PAIR_STATE_SUCCEEDED) {
#             if (!selected_pair)
#                     selected_pair = pair;
#
# So either the loop has nothing to iterate over - candidate_pairs_count of
# zero, or ordered_pairs not holding the pair that succeeded - or bookkeeping
# is not running at all after the success. Those are different bugs with
# different fixes, and no amount of reading the source decides between them.
#
# One Debug line per pass. Bookkeeping runs a handful of times per attempt and
# the log is buffered now, so this costs nothing.
BOOK_MARKER = "PCC: say what bookkeeping sees"

BOOK_ANCHOR = (
    "\tif (selected_pair) {\n"
    "\t\t// Change selected entry if this is a new selected pair\n"
)

BOOK_FIX = (
    "\t// " + BOOK_MARKER + ".\n"
    "\tJLOG_DEBUG(\"Bookkeeping saw: pairs=%d selected=%s nominated=%s \"\n"
    "\t           \"pending=%d first_pair_state=%d mode=%d\",\n"
    "\t           agent->candidate_pairs_count, selected_pair ? \"yes\" : \"no\",\n"
    "\t           nominated_pair ? \"yes\" : \"no\", pending_count,\n"
    "\t           agent->candidate_pairs_count > 0\n"
    "\t               ? (int)agent->ordered_pairs[0]->state : -1,\n"
    "\t           (int)agent->mode);\n"
    "\n"
    "\tif (selected_pair) {\n"
    "\t\t// Change selected entry if this is a new selected pair\n"
)


def patch_bookkeeping(root):
    path = os.path.join(root, "libdatachannel", "deps", "libjuice", "src",
                        "agent.c")
    if not os.path.exists(path):
        sys.exit("ERROR: %s missing" % path)
    text = io.open(path, encoding="utf-8").read()
    if BOOK_MARKER in text:
        print("libjuice: bookkeeping trace already applied")
        return
    if text.count(BOOK_ANCHOR) != 1:
        sys.exit("ERROR: the selected_pair block does not look as expected in "
                 "%s; libjuice has changed and this patch needs rewriting"
                 % path)
    io.open(path, "w", encoding="utf-8", newline="\n").write(
        text.replace(BOOK_ANCHOR, BOOK_FIX))
    print("libjuice: bookkeeping trace applied to %s" % path)


def patch_conn_poll(root):
    path = os.path.join(root, "libdatachannel", "deps", "libjuice", "src",
                        "conn_poll.c")
    if not os.path.exists(path):
        sys.exit("ERROR: %s missing" % path)
    text = io.open(path, encoding="utf-8").read()
    if DRAIN_MARKER in text:
        print("libjuice: interrupt-drain patch already applied")
        return
    if text.count(DRAIN_ANCHOR) != 1:
        sys.exit("ERROR: the interrupt drain loop does not look as expected "
                 "in %s; libjuice has changed and this patch needs rewriting"
                 % path)
    io.open(path, "w", encoding="utf-8", newline="\n").write(
        text.replace(DRAIN_ANCHOR, DRAIN_FIX))
    print("libjuice: interrupt-drain patch applied to %s" % path)


def patch_ice(root):
    path = os.path.join(root, "libdatachannel", "deps", "libjuice", "src",
                        "ice.c")
    if not os.path.exists(path):
        sys.exit("ERROR: %s missing" % path)
    text = io.open(path, encoding="utf-8").read()
    if "PCC: trust the transport" in text:
        print("libjuice: socktype patch already applied")
        return
    if text.count(SOCKTYPE_ANCHOR) != 1:
        sys.exit("ERROR: ice_resolve_candidate does not look as expected in "
                 "%s; libjuice has changed and this patch needs rewriting"
                 % path)
    io.open(path, "w", encoding="utf-8", newline="\n").write(
        text.replace(SOCKTYPE_ANCHOR, SOCKTYPE_FIX))
    print("libjuice: socktype patch applied to %s" % path)


def main():
    root = os.environ.get("PCC_XCLOUD_ROOT",
                          os.path.expanduser("~/pcc-xcloud"))
    path = os.path.join(root, "libdatachannel", "deps", "libjuice", "src",
                        "udp.c")
    if not os.path.exists(path):
        sys.exit("ERROR: %s missing - run the clone step first" % path)

    text = io.open(path, encoding="utf-8").read()
    if MARKER in text:
        print("libjuice: PS5 bind patch already applied")
        patch_ice(root)
        patch_conn_poll(root)
        return
    if text.count(ANCHOR) != 1:
        sys.exit("ERROR: udp_create_socket does not look as expected in %s; "
                 "libjuice has changed and this patch needs rewriting" % path)

    io.open(path, "w", encoding="utf-8", newline="\n").write(
        text.replace(ANCHOR, INSERT))
    print("libjuice: PS5 bind patch applied to %s" % path)

    patch_ice(root)
    patch_conn_poll(root)


if __name__ == "__main__":
    main()
