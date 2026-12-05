# Steam Remote Play on the PS5 (ihslib)

Steam's streaming protocol is Valve's own and undocumented, but it has been
reverse engineered: [ihslib](https://github.com/mariotaku/ihslib) (LGPL-3.0)
does discovery, authorization and streaming, derived from work on the Steam
Link hardware. It is plain C11, needs no desktop facilities — no dbus, udev,
X11, systemd or dynamic loading — and, like libchiaki, hands the application
**encoded** video and audio buffers. That last point is what makes it a good
fit: PCC already has somewhere to put encoded frames.

## Status

**The library cross-compiles for the PS5 and runs on the console. Upstream's
discovery is ignored by current Steam; the build has been moved to the
`cnapolit/ihslib` `satelight` fork, whose unicast discovery and new pairing
have not yet been tried on the console.**

| | |
|---|---|
| `libihslib.a` | builds, 304 KB |
| `libihs-platforms.a` | builds — POSIX UDP + SDL threads |
| `libihs-protobuf.a` | builds |
| `libihslib-hid-sdl.a` | builds — the gamepad path |
| `tools/steamprobe` | links (2.3 MB) and runs on the console |
| On-console behaviour | client starts, threads run, UDP socket opens, broadcasts send |
| Discovery reply | none from upstream, with Steam running and reachable — see below |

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

Steam therefore receives the discovery request and declines to answer it, which
makes this a protocol-age problem rather than a network or PS5 one.

That matches what the `cnapolit/ihslib` `satelight` branch contains:

| commit | |
|---|---|
| Pair with current Steam through its key exchange | the new pairing |
| Stamp pairing tickets, add a game id to stream requests, **unicast discovery** | `IHS_ClientDiscoverAddress()`, "for hosts that broadcasts do not reach" |
| Reassemble data channels the way Steam's receive window does | |
| Open the socket before the worker starts, close it after it is joined | |
| hid: never drop a report | |

`scripts/setup-steam.sh` now checks that branch out, keeping upstream as a
remote for comparison. `tools/steamprobe` tries the broadcast first and then
asks one address directly, which is the combination still to be run on the
console.

## Next

1. Run `tools/steamprobe` built against the fork. Broadcast first, then the
   unicast request to the PC. If a host is reported, the protocol question is
   settled.
2. Then authorization (the PIN) — the fork's key exchange is the thing being
   tested at that point.
3. Then `src/pcc_steam.c` and a Steam screen, wiring the table above. The
   fork's `gameId` on a streaming request is how a specific game gets
   launched rather than streaming the host as it is.
