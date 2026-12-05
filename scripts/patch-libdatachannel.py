#!/usr/bin/env python3
"""Keep libdatachannel's SCTP receive buffer off the thread stack.

SctpTransport::doRecv declares

    const size_t bufferSize = 65536;
    byte buffer[bufferSize];

which is 64 KiB of stack, on one of the sixteen processor threads the library
spawns ("Spawning 16 threads" in its own log). On a PS5 that overflows the
thread's stack as the frame is set up, and the payload dies instantly:

    Handle upcall            <- logged
    <nothing, ever again>

No signal, no message. This console delivers no SIGSEGV to a handler, and
std::set_terminate never runs for a stack fault, so the only symptom is a log
that stops mid-sentence. It cost several runs and a whole investigation of
usrsctp, which turned out to be blameless - a probe mirroring libdatachannel's
exact socket setup (tools/xcloudprobe/sctp.cpp) passes every call.

thread_local rather than a member or a heap allocation: doRecv holds
mRecvMutex, so one buffer per thread is more than enough, and it costs its
64 KiB only on threads that actually receive.

With this applied, xCloud streams: 3562 video packets at 1920x1080 and 734
audio packets in a fifteen-second window, measured on the console.

Idempotent. Run it after scripts/setup-xcloud.sh and before
scripts/build-xcloud.sh; it is safe to run as often as you like.
"""
import io
import os
import sys

MARKER = "PCC: off the stack"

ANCHOR = """			const size_t bufferSize = 65536;
			byte buffer[bufferSize];"""

REPLACEMENT = """			const size_t bufferSize = 65536;
			/* """ + MARKER + """. 64 KiB of stack, on one of the
			 * sixteen processor threads this library spawns. On a PS5 that
			 * overflows the thread's stack the moment the frame is set up:
			 * the payload dies immediately after "Handle upcall" logs and
			 * enqueueRecv dispatches here, with no signal and nothing
			 * printed, because the console delivers no SIGSEGV and
			 * std::set_terminate never runs for a stack fault.
			 *
			 * thread_local rather than a member: doRecv holds mRecvMutex, so
			 * one buffer per thread is more than enough, and it costs 64 KiB
			 * of TLS only on threads that actually receive.
			 *
			 * See scripts/patch-libdatachannel.py. */
			static thread_local byte buffer[bufferSize];"""


def main():
    root = os.environ.get("PCC_XCLOUD_ROOT",
                          os.path.expanduser("~/pcc-xcloud"))
    path = os.path.join(root, "libdatachannel", "src", "impl",
                        "sctptransport.cpp")
    if not os.path.exists(path):
        sys.exit("ERROR: %s missing - run scripts/setup-xcloud.sh first" % path)

    text = io.open(path, encoding="utf-8").read()
    if MARKER in text:
        print("libdatachannel: SCTP stack patch already applied")
        return
    if text.count(ANCHOR) != 1:
        sys.exit("ERROR: doRecv does not look as expected in %s; "
                 "libdatachannel has changed and this patch needs rewriting"
                 % path)

    io.open(path, "w", encoding="utf-8", newline="\n").write(
        text.replace(ANCHOR, REPLACEMENT))
    print("libdatachannel: SCTP stack patch applied to %s" % path)


if __name__ == "__main__":
    main()
