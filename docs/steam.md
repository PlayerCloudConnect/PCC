# Steam Remote Play on the PS5 (ihslib)

Steam's streaming protocol is Valve's own and undocumented, but it has been
reverse engineered: [ihslib](https://github.com/mariotaku/ihslib) (LGPL-3.0)
does discovery, authorization and streaming, derived from work on the Steam
Link hardware. It is plain C11, needs no desktop facilities — no dbus, udev,
X11, systemd or dynamic loading — and, like libchiaki, hands the application
**encoded** video and audio buffers. That last point is what makes it a good
fit: PCC already has somewhere to put encoded frames.

## Status

**Discovery works.** The library cross-compiles for the PS5, runs on the
console, and finds a Steam host on the LAN — but only when built from the
`cnapolit/ihslib` `satelight` fork. Upstream finds nothing. Authorization
(pairing) and streaming have not been tried yet.

| | |
|---|---|
| `libihslib.a` | builds, 304 KB |
| `libihs-platforms.a` | builds — POSIX UDP + SDL threads |
| `libihs-protobuf.a` | builds |
| `libihslib-hid-sdl.a` | builds — the gamepad path |
| `tools/steamprobe` | links (2.3 MB) and runs on the console |
| On-console behaviour | client starts, threads run, UDP socket opens, broadcasts send |
| Discovery (fork) | **works** — host found on the broadcast in under 8 seconds |
| Discovery (upstream) | finds nothing on the same network, with the same Steam |

## Building it

`scripts/setup-steam.sh` then `scripts/build-steam.sh`. Things that were not
obvious:

- **mbedTLS is required, not optional.** ihslib's CMake offers mbedTLS *or*
  OpenSSL, but `src/session/frame_crypto.c` includes `<mbedtls/md.h>`
  unconditionally, so the OpenSSL path does not build at all. mbedTLS 3.6.4 is
  built from the release tarball using the recipe in the pacbrew PKGBUILD for
  this SDK — including its checksum, so the download is verified — because that
  version and those config switches are already proven here.
- **ihslib expects a `FindMbedTLS` module it does not ship.** mbedTLS's own
  CMake package exports different variable names. Its `CMakeLists.txt` only
  searches when `MBEDTLS_FOUND` is false, so the build passes `MBEDTLS_FOUND`,
  `MBEDTLS_INCLUDE_DIRS` and `MBEDCRYPTO_LIBRARY` directly and skips the search.
- **protobuf-c: runtime only.** ihslib ships its generated `.pb-c.c` sources, so
  the code generator is never needed. The single runtime translation unit is
  compiled directly rather than cross-building protobuf-c's own build system.
- **Two pkg-config files had to be written.** ihslib finds SDL2 and protobuf-c
  only through `pkg_check_modules`, and this sysroot's SDL2 was hand-built with
  no `.pc` at all. Without the SDL2 one there is no thread backend.
- **Build the library target, not `all`.** ihslib has no switch for its test
  targets and they are built by `all` without the protobuf-c include directory
  the library targets get, so `all` fails on tests we have no use for.
- **`-Wno-unknown-pragmas`.** `include/ihslib/hid.h` carries a CLion
  `#pragma ide`, which `-Werror` would otherwise reject in its own public
  header.
- The POSIX socket path is selected (`ihs_ip_posix.c`, `ihs_udp_posix.c`), so
  SDL2_net is not needed.

## How it would fit PCC

| ihslib gives | PCC already has |
|---|---|
| `IHS_StreamVideoCallbacks.submit` — an encoded H264/HEVC buffer | `chiaki_ffmpeg_decoder_video_sample_cb(buf, size, ...)` is public, so Steam frames go straight into the existing decoder and `pcc_video_blit` path |
| `IHS_StreamAudioCallbacks.submit` — encoded Opus | libopus is already linked; decode to PCM and queue to the same SDL audio device |
| Gamepad as HID reports via a provider | `libihslib-hid-sdl.a` plus the SDL joystick PCC already opens |
| Keyboard/mouse/touch via `IHS_SessionSend*` | the touchpad could drive the mouse |

Identity: `IHS_ClientConfig` wants a `deviceId`, a `secretKey` and a
`deviceName`, and a paired host remembers them — so they need persisting the
way `hosts.dat` persists Remote Play registrations.

## Why upstream does not work, measured

With Steam running on the LAN and `tools/steamprobe` broadcasting from the
console, nothing ever answered. That has two very different causes, so they
were separated rather than guessed at:

1. **Steam's side was fine.** `steam.exe` was listening on UDP 27036 on
   192.168.1.50 — the same subnet as the console.
2. **The network path is open in both directions.** `tools/steamlisten` binds
   UDP 27036 on the console and uses plain sockets, no ihslib, so a negative
   result could not be blamed on the library. Packets sent from the PC arrived:
   unicast, the subnet broadcast (192.168.1.255) *and* 255.255.255.255. So the
   console can receive exactly the kind of packet a discovery reply would be.

So this was never a network or PS5 problem. The first conclusion drawn here was
that Steam must be declining to answer the request — but the fork then found
the host on a plain **broadcast**, in under 8 seconds, with nothing about the
transport changed. So Steam was answering upstream too, and upstream was
discarding the reply.

The fork's own commit message says what it changed: *"Message types newer than
the library are ignored rather than treated as errors."* Upstream almost
certainly treated a message type newer than itself as an error and dropped the
response on the floor. (That is inference from the two results rather than a
packet capture of upstream's socket, but nothing else fits: same network, same
Steam, same console, same broadcast.)

Note what this means for the listener test: it proved inbound UDP reaches the
console, which was worth knowing, but it could not have detected the real fault
— Steam replies to the source port of the request, not to 27036.

The `cnapolit/ihslib` `satelight` branch contains:

| commit | |
|---|---|
| Pair with current Steam through its key exchange | the new pairing |
| Stamp pairing tickets, add a game id to stream requests, unicast discovery | also the "ignore newer message types" change — **this is what makes discovery work** |
| Reassemble data channels the way Steam's receive window does | |
| Open the socket before the worker starts, close it after it is joined | |
| hid: never drop a report | |

`scripts/setup-steam.sh` now checks that branch out, keeping upstream as a
remote for comparison. `tools/steamprobe` tries the broadcast first and then
asks one address directly, which is the combination still to be run on the
console.

## Measured result

```
[steamprobe] *** FOUND A STEAM HOST ***
[steamprobe]   hostname    P_HOST-00
[steamprobe]   address     192.168.1.50:27036
[steamprobe]   ostype      20
[steamprobe]   universe    1
[steamprobe]   in a game   no
[steamprobe] RESULT: 2 host(s) answered. The stack works on this console.
```

Found on the broadcast, so `IHS_ClientDiscoverAddress()` was not needed — it
stays in the probe as a fallback for a host a broadcast does not reach.

## Next

1. Authorization: `IHS_ClientAuthorizationRequest(client, host, pin)` with a
   PIN typed on screen. This is where the fork's key exchange gets tested, and
   it is the last unknown before the streaming path.
2. Then `src/pcc_steam.c` and a Steam screen, wiring the table above. The
   fork's `gameId` on a streaming request is how a specific game gets launched
   rather than streaming the host as it is.
