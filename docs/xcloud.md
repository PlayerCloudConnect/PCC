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

**The transport builds, links and runs on the console. ICE gathering fails on
one call, and that is the only thing standing in the way.**

| | |
|---|---|
| `libdatachannel-static.a` | builds, 5.85 MB — first attempt, no patches |
| `libusrsctp.a` | builds, 906 KB — the data channels |
| `libjuice-static.a` | builds, 378 KB — ICE |
| `libsrtp2.a` | builds, 170 KB — media/SRTP |
| `tools/xcloudprobe` | links at 11 MB and runs on the console |
| On-console | C++ runtime fine, PeerConnection created, four data channels created, H.264 recv-only track added, signalling state advanced |
| ICE gathering | **fails**: `juice: getaddrinfo for binding address failed, errno=2` |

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

## Next

1. **A numeric bind address.** `rtc::Configuration::bindAddress = "0.0.0.0"`,
   so libjuice has nothing to resolve. Already added to the probe but not yet
   run — WSL wedged before the run. If the resolver is the only thing missing,
   this may be the whole fix for ICE.
2. **Find out what `getaddrinfo` accepts here.** The probe now tries six forms
   (passive, numeric, with and without a service, NULL node) and prints each
   result. That says whether the resolver is entirely absent or merely refuses
   some forms.
3. **If it is genuinely absent**, the auth chain needs its own name resolution:
   either libcurl's (which PCC already links, and which may use its own
   resolver) or the console's `libSceNetCtl`/`sceNetResolver*` API bound by
   hand, as PCC does for other undeclared Sce calls.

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
