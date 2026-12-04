#!/usr/bin/env python3
"""Push a built homebrew folder to the console's pccput receiver.

The console has websrv (read-only /fs) and elfldr but no FTP, so deploying is
two steps:

    make -C tools/pccput deploy PS5_HOST=<ip>    # receiver waits on 9123
    python3 scripts/deploy.py <ip> dist/PCC      # this script pushes

Every file under the given folder is sent to /data/homebrew/<folder name>/...
The receiver writes to a temporary name and renames, so an interrupted push
cannot leave a half-written ELF in place.
"""
import os
import socket
import struct
import sys

PORT = 9123
MAGIC = b"PCCPUT01"
DEST_ROOT = "/data/homebrew"


def collect(root):
    """(relative posix path, absolute path, size) for every file under root."""
    out = []
    for dirpath, _dirnames, filenames in os.walk(root):
        for name in sorted(filenames):
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, root).replace(os.sep, "/")
            out.append((rel, full, os.path.getsize(full)))
    return sorted(out)


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    host, local = argv[1], argv[2].rstrip("/\\")
    if not os.path.isdir(local):
        print("not a directory: %s" % local)
        return 2

    app = os.path.basename(local)
    files = collect(local)
    if not files:
        print("nothing to send in %s" % local)
        return 2

    total = sum(size for _rel, _full, size in files)
    print("%s -> %s:%d  %s/%s/  (%d files, %.1f MiB)"
          % (local, host, PORT, DEST_ROOT, app, len(files), total / 1048576.0))

    with socket.create_connection((host, PORT), timeout=20) as sock:
        sock.settimeout(120)
        sock.sendall(MAGIC)

        failed = 0
        for rel, full, size in files:
            dest = "%s/%s/%s" % (DEST_ROOT, app, rel)
            path = dest.encode("utf-8")
            sock.sendall(struct.pack(">I", len(path)) + path)
            sock.sendall(struct.pack(">Q", size))
            with open(full, "rb") as fh:
                sent = 0
                while sent < size:
                    chunk = fh.read(256 * 1024)
                    if not chunk:
                        break
                    sock.sendall(chunk)
                    sent += len(chunk)
            err = struct.unpack(">I", recv_exact(sock, 4))[0]
            print("  %-10s %-44s %9d  %s"
                  % ("ok" if err == 0 else "FAILED", rel, size,
                     "" if err == 0 else "errno %d" % err))
            if err:
                failed += 1

        sock.sendall(struct.pack(">I", 0))
        try:
            recv_exact(sock, 4)
        except EOFError:
            pass

    print("done - %d sent, %d failed" % (len(files) - failed, failed))
    return 1 if failed else 0


def recv_exact(sock, n):
    buf = b""
    while len(buf) < n:
        part = sock.recv(n - len(buf))
        if not part:
            raise EOFError("connection closed")
        buf += part
    return buf


if __name__ == "__main__":
    sys.exit(main(sys.argv))
