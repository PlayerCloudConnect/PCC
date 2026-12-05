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
| Sign-in chain | **works, verified on-console** — all five steps, and the gsToken is authorised |
| Session protocol | **works** — session, SDP, ICE, DTLS, SRTP keys all negotiated |
| Data channels | **work** — control, input and message open; handshake acknowledged |
| Video | **arrives** — 3562 H.264 packets, 3.5 MB, 1920x1080, in 15 seconds |
| Audio | **arrives** — 734 Opus packets |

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

## The sign-in chain works

Measured with `tools/xcloudprobe/auth.c` on the console, signing in with a real
account that holds a Game Pass plan:

```
1/5 device code              1045 chars
2/5 signed in                access token 1951 chars
3/5 Xbox Live user token     1698 chars, user hash present
4/5 XSTS for gssv            1591 chars
5/5 GSSV login               gsToken 1236 chars, market US, valid 14400s
                             19 regions, default SOUTHCENTRALUS
GET /v2/titles?mr=5          HTTP 200, 5 titles
```

That last line is the one that matters. A gsToken that parses proves the shape
of the chain; a **200** on an authorised endpoint proves the token is accepted
and the account's plan includes cloud gaming. A 403 there would have meant the
plan does not cover it — a billing fact, not a fault in the code — so the probe
makes that call deliberately rather than stopping at the token.

The relying party that was the last unknown is **`http://gssv.xboxlive.com/`**,
with SandboxId `RETAIL` and the RpsTicket prefixed `d=`. The GSSV login wants
`offeringId` `xgpuweb`.

Region selection comes free: the login response carries all 19 with one marked
default, so PCC can use that and still offer the list.

### One bug worth remembering

The first two runs failed with `invalid_grant` on the very first poll, which
reads exactly like the user declining the sign-in. The cause was a 256-byte
buffer for `device_code`: the real one is **1045 characters**, so a truncated
code was being sent. Microsoft's `device_code` is an opaque blob, not the short
user-facing code — size the buffer in kilobytes, and print the length when
something looks like a refusal.

## One sign-in, then none

The device-code flow is fine for proving a chain works and miserable to
develop against: every run wants a code typed within fifteen minutes, and a
code that expires unentered looks like a refusal in the log.

So `xcauth.c` keeps the **refresh token** at `/data/homebrew/PCC/xbox.dat`
(mode 0600, gitignored, never printed) and trades it for a fresh access token
on the next run. A stored token that no longer works falls back to the device
code by itself, so nothing needs resetting by hand. It is also what PCC will
need anyway — nobody wants to re-sign-in to play a game.

The sign-in chain now lives in `xcauth.c` rather than inside `authprobe`,
because two probes needed it and two copies of an auth chain drift apart.

## The session probe

`tools/xcloudprobe/session.cpp` does everything between the two proven halves
and counts what arrives:

| | |
|---|---|
| 1 | `GET /v2/titles` — something the account can stream |
| 2 | `POST /v5/sessions/cloud/play` — ask for a session |
| 3 | `GET {session}/state` — wait for a server (up to 3 minutes) |
| 4 | `POST {session}/connect` — with a console-transfer token |
| 5 | `POST {session}/sdp` — the offer, plus the channel-version configuration |
| 6 | `GET {session}/sdp` — the answer, inside `exchangeResponse` |
| 7 | `POST`/`GET {session}/ice` — candidates both ways |
| 8 | `Handshake` on the `message` channel, then the web client's config sequence |
| 9 | count H.264 RTP on the video track |

Two things it does deliberately. It **deletes the session on every exit path**,
because a cloud session left running spends the account's play time, which on
the free tier is a real cost. And it sets **no media handler** on the video
track: raw RTP is all that is needed to answer "does video arrive", and a
depacketizer would add a second thing that could be wrong.

The console-transfer token at step 4 is a separate token from the sign-in one
and comes from a different host: it is a Passport *purpose* scope
(`PURPOSE_XBOX_CLOUD_CONSOLE_TRANSFER_TOKEN`), and those are issued by
`login.live.com` even for an account that signed in through the v2.0 endpoint.
Sending it to the v2.0 token endpoint gets it refused.

**Status: it streams.** Measured on the console, Fallout 3:

```
ICE/DTLS connected      yes
message handshake       yes
chat/control/input/msg  0/1/1/1 open
server video size       1920x1080
video RTP               3562 packets, 3550450 bytes
audio RTP               734 packets
*** XBOX CLOUD STREAMS TO THIS CONSOLE ***
```

The chat channel stays closed, which is expected: it carries the microphone
and nothing asks for it.

What remains is decode and display - the same software H.264 path PCC already
runs for Remote Play and Steam - plus a jitter buffer, because
libdatachannel's depacketizer hands over frames with holes.

### The last blocker was 64 KiB of stack

`SctpTransport::doRecv` declares a 65536-byte buffer as a local, and runs on
one of the sixteen processor threads the library spawns. On this console that
overflows the thread stack as the frame is set up, and the payload dies with
no signal and nothing printed - the log simply stops after

```
Handle upcall
```

because the PS5 delivers no SIGSEGV to a handler and `std::set_terminate`
never runs for a stack fault. `scripts/patch-libdatachannel.py` makes the
buffer `static thread_local`, which costs 64 KiB of TLS per receiving thread
and nothing else.

usrsctp was investigated first and is blameless: `tools/xcloudprobe/sctp.cpp`
mirrors libdatachannel's exact setup - every option, in its order, with its
values, register-at-end - and passes all of it, with `usrsctp_connect`
returning EINPROGRESS and an INIT on the wire. Two apparent platform problems
in early versions of that probe were its own bugs, both kept as comments
there: `SCTP_ENABLE_STREAM_RESET` wants a `struct sctp_assoc_value` and not an
`int`, and `connect` only returns EINPROGRESS once `usrsctp_set_non_blocking`
has been called.

**Earlier measurement, before the stack fix:**

```
session on FALLOUT3 (entitled)   session created
state ReadyToConnect -> Provisioning -> Provisioned
offer 2045 bytes  ->  answer, H.264 and Opus agreed
juice: Changing state to connected -> completed
DTLS handshake finished
Deriving SRTP keying material (OpenSSL)
SRTP profile is: SRTP_AEAD_AES_256_GCM
Initializing SCTP transport
SCTP connecting (local port=5000, remote port=5000)
                                   <- the payload ends here
```

So the whole protocol works and the connection is real and encrypted. What
fails now is **usrsctp**, which carries the data channels, and which nothing
had exercised on this console before. No video yet: the handshake that asks
for it runs on the `message` data channel.

## The bug that cost nine runs

ICE failed for a long time with one line per run:

```
juice: Send failed, errno=1
juice: STUN message send failed
```

`errno=1` is `EPERM`, so this was read as the console's network stack refusing
to send. It was not. `conn_poll_send` has two branches, and both end at

```c
JLOG_WARN("Send failed, errno=%d", -ret);
```

The TCP branch reaches it with `ret = -1` from `tcp_ice_write`, which prints as
`errno=1` and is a return code, not an errno. Instrumenting that line settled
it in one run:

```
Send failed: ret=-1, dst socktype=1 (TCP branch), SOCK_STREAM=1 SOCK_DGRAM=2
```

Every remote candidate was marked `SOCK_STREAM`, so libjuice sent every
connectivity check down its TCP path and **not one UDP packet ever left the
console**. The server was never asked anything, so it never answered.

Why: `ice_resolve_candidate` asks `getaddrinfo` for `SOCK_DGRAM` and then
copies `ai->ai_socktype` from the answer. This console's resolver ignores that
hint and answers `SOCK_STREAM`. The second hunk of `scripts/patch-libjuice.py`
takes the socket type from the candidate's own transport instead, which is not
in doubt - a candidate parsed from `a=candidate:... UDP ...` is a UDP one.

Worth keeping in mind for the next console-side mystery: **a logged "errno"
may not be one**, and the resolver here is unreliable in ways that go beyond
failing outright. It answered, and answered wrongly.

### Two process mistakes, for the record

Three runs were wasted and two conclusions published that were never measured,
because a rebuilt library did not reach the binary:

  - `tools/xcloudprobe/Makefile` listed only the sources as prerequisites, so
    `make` reported nothing to do after libjuice was patched and the probe kept
    linking the previous archive. The archives are prerequisites now.
  - CMake answered `Built target juice-static` without compiling anything, and
    that was taken as a rebuild. Verifying the archive's timestamp against the
    patch, and the binary's against the archive, is the habit; the probe has
    `--target juice-static` forced with a `touch` when in doubt.

The `getnameinfo` shim was reported as "changed nothing" on that basis. It
was wrong: with the shim genuinely linked, local candidates went from one to
two.

## Next

1. **Decode and display.** The frames are arriving; PCC's existing software
   H.264 path and blit take it from there.
2. **The H.264 jitter buffer**: libdatachannel's depacketizer hands over frames
   with holes, so psbox wrote its own and PCC needs the same.
3. **The 38-byte input reports** for the controller.
4. Done: the sign-in screen (1.6.0) and the catalogue grid (1.7.0).

Three patches are needed on this console and all three are scripted, so a
fresh clone is one command each:

| | |
|---|---|
| `scripts/patch-libjuice.py` | resolver-free dual-stack bind, and socktype from the transport |
| `scripts/patch-libdatachannel.py` | the SCTP receive buffer off the thread stack |
| `scripts/ps5-getaddrinfo-compat.h` | force-included: getaddrinfo and getnameinfo shims |

Two things ruled out along the way, so nobody looks at them again: **Teredo**
decoding (this region's candidates are real Azure IPv6, `2603:1030::`, with
nothing encoded inside) and the **socket options** libjuice sets - DF, 1 MiB
buffers, non-blocking, explicit bind - every one of which sends fine here.

## What is exposed on the LAN

websrv serves `/data/homebrew` read-only over HTTP on port 8080 with no
authentication, so every credential file PCC keeps is readable by anything on
the network:

```
GET /fs/data/homebrew/PCC/xbox.dat   ->  200, 393 bytes
```

That is the Xbox refresh token, good for ninety days. `steam.dat` and the PSN
Account ID in `settings.cfg` are the same. The `0600` mode on the file buys
nothing, because websrv is the reader.

**Open, and the user's call**: encrypt at rest with a key tied to the console,
move the credential files somewhere websrv does not scan, or accept it as a
LAN-only risk.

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

The relying party, once unknown, is measured and recorded above.

## What the probe does not print

Its output travels back over the socat stream, so it reports statuses, lengths,
region names and counts only — never a token, gamertag, XUID or game name. None
of those is needed to answer the question it exists to answer. It also writes
nothing to the console: the sign-in it performs is not kept, and PCC will need
its own when the real backend exists.
