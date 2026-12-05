# Xbox Cloud Gaming on the PS5 (WebRTC)

xCloud is WebRTC end to end: the session is negotiated over plain HTTPS — an
SDP offer POSTed to Microsoft's GSSV service, the answer and ICE candidates
polled back — and then video, audio and controller input ride a WebRTC
connection. So the one real dependency is a WebRTC stack, and everything else
is HTTP and JSON that PCC already has libraries for.

**This does not need hardware decode.** xCloud sends H.264, which PCC's
existing software decoder already handles for Remote Play and Steam. The decode
ceiling applies the same way it does to those, and no more.

## Status

**The transport works.** libdatachannel builds, links, runs on the console and
gathers a real ICE candidate. Nothing beyond it is research — the rest of
xCloud is protocol plumbing already extracted from psbox.

| | |
|---|---|
| `libdatachannel-static.a` | builds, 5.85 MB — first attempt, no patches |
| `libusrsctp.a` | builds, 906 KB — the data channels |
| `libjuice-static.a` | builds, 378 KB — ICE |
| `libsrtp2.a` | builds, 170 KB — media/SRTP |
| `tools/xcloudprobe` | links at 11 MB and runs on the console |
| On-console | C++ runtime fine, PeerConnection created, four data channels created, H.264 recv-only track added, signalling state advanced |
| ICE gathering | **works** — one host candidate, gathering complete |
| SDP produced | H.264 recv-only track, DTLS fingerprint, SCTP data-channel section |
| HTTPS to Microsoft | **works, verified** — needs the shipped CA bundle |

That libdatachannel cross-compiled for the PS5 untouched was the part expected
to fight, and it did not. Note this is PCC's first C++ dependency; the SDK's
libc++ handles it.

## Two things the console needed

**`timingsafe_bcmp` is missing.** The PS5's libc is FreeBSD-derived but does
not ship it, and libsrtp wants it for comparing authentication tags. The shim
in `tools/xcloudprobe/main.cpp` deliberately is **not** `memcmp`: memcmp may
return as soon as it finds a difference, and that timing leaks how much of a
tag was correct. It compares every byte regardless, which is the point of the
function.

**The resolver does not work.** `getaddrinfo` fails with errno 2, and libjuice
calls it to resolve its *binding* address before creating a UDP socket. Plain
sockets are fine — `tools/steamprobe` broadcasts and receives happily — so this
is the resolver specifically, not the network.

That matters beyond xCloud: anything on this console that resolves a hostname
has the same problem. Remote Play and Steam never hit it because both work from
numeric addresses found by LAN discovery, but the xCloud auth chain talks to
named Microsoft hosts, so it will need an answer regardless of ICE.

Measured on the console, after the shim:

```
a=candidate:1 1 UDP 2114977791 192.168.1.50 51966 typ host
a=end-of-candidates
RESULT: 1 candidate(s), gathering complete
```

## Names resolve, but there are no certificates

Measured with `tools/xcloudprobe/https.c` against Microsoft's public OpenID
discovery document:

```
resolve + connect        FAILED: SSL CA cert (77)
ssl backend OpenSSL/3.5.2, default ca /user/homebrew/etc/ca-bundle.crt
verify on, default ca    FAILED: SSL CA cert (77)
verify off (diagnostic)  HTTP 200, 1775 bytes  OK     <- the transport works
verify on, bundle found  HTTP 200, 1775 bytes  OK     <- with a bundle shipped
```

So **name resolution works fine through libcurl** — it does not go through the
`getaddrinfo` path that broke ICE, which was the thing worth checking. The only
problem was trust anchors: the curl in the sysroot was built expecting
`/user/homebrew/etc/ca-bundle.crt`, which does not exist on a console, and
there is no certificate store anywhere on it.

PCC now ships `assets/ca-bundle.crt` (112 certificates, the Mozilla trust store
as packaged by the build machine's `ca-certificates`) into
`/data/homebrew/PCC/ca-bundle.crt`, and `main()` sets `CURL_CA_BUNDLE` to it
before anything can make a request. libcurl reads that variable when choosing
its default CA path, so one `setenv` covers **every** curl user in the
process — including the one inside libchiaki that fetches the PS Plus cloud
catalogue, which would have failed verification for the same reason and had
never been run.

It will need refreshing when certificates change; it is a plain PEM file, so
replacing it is a copy.

## Next

1. **Write the auth chain**: device code, XBL user token, XSTS, GSSV login.
   HTTP and JSON are both linked and the transport is now proven.
2. **The session dance**: `/v5/sessions/cloud/play`, poll state, connect, then
   the SDP and ICE exchange over HTTPS, keepalive every 30 s.
3. **The JSON handshake** on the `message` channel, then the H.264 jitter
   buffer, then the 38-byte input reports.
4. **A device-code screen** and a title list in the UI.

The one unknown left is the XSTS relying party string for xCloud, in psbox's
`auth_manager.cpp`.

## What comes after the transport

All of this is already documented from psbox-cloud-gaming's source, so it is
plumbing rather than research:

| | |
|---|---|
| Sign-in | Microsoft device code. Client id `1f907974-e22b-4810-a9de-d9647380c97e`, a public OAuth client of play.xbox.com, scope `xboxlive.signin openid profile offline_access`. No Azure registration needed |
| Tokens | `user.auth.xboxlive.com/user/authenticate` → `xsts.auth.xboxlive.com/xsts/authorize` (SandboxId RETAIL) → `xgpuweb.gssv-play-prod.xboxlive.com/v2/login/user` for a gsToken |
| Session | `/v5/sessions/cloud/play`, then poll `{path}/state`, `POST {path}/connect`, then the SDP and ICE exchange on `{path}/sdp` and `{path}/ice`, keepalive every 30 s |
| Channels | `chat`, `control`, `input` (unordered, no retransmits) and `message`, plus a JSON handshake on `message` |
| Input | 38-byte reports on the `input` channel: 14-byte header, then buttons as a uint16 bitmask, sticks as int16, triggers as uint16 |
| Video | H.264 only, and psbox wrote its own jitter buffer because libdatachannel's depacketizer hands over frames with holes. PCC would need the same |

Still unknown: the XSTS relying party string for xCloud, which lives in
psbox's `auth_manager.cpp`.
