# Steam Remote Play on the PS5 (ihslib)

Steam's streaming protocol is Valve's own and undocumented, but it has been
reverse engineered: [ihslib](https://github.com/mariotaku/ihslib) (LGPL-3.0)
does discovery, authorization and streaming, derived from work on the Steam
Link hardware. It is plain C11, needs no desktop facilities — no dbus, udev,
X11, systemd or dynamic loading — and, like libchiaki, hands the application
**encoded** video and audio buffers. That last point is what makes it a good
fit: PCC already has somewhere to put encoded frames.

## Status

**The library cross-compiles for the PS5 and runs on the console. No Steam host
has answered it yet, so nothing beyond discovery has been exercised.**

| | |
|---|---|
| `libihslib.a` | builds, 304 KB |
| `libihs-platforms.a` | builds — POSIX UDP + SDL threads |
| `libihs-protobuf.a` | builds |
| `libihslib-hid-sdl.a` | builds — the gamepad path |
| `tools/steamprobe` | links (2.3 MB) and runs on the console |
| On-console behaviour | client starts, threads run, UDP socket opens, broadcasts send |
| Discovery reply | none yet — needs a PC with Steam running and Remote Play enabled |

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

## The risk worth knowing about

Steam changed how it pairs devices. The forks `cnapolit/ihslib` and
`tijavo/ihslib` (the latter off the former) carry a newer PIN-masked key
exchange, and the fork lineage suggests upstream's authorization may now be
refused. Upstream is what builds here and is the canonical core, so it is what
was built first — but **if pairing is refused, that is the first place to
look**, not a bug in PCC.

## Next

1. Get a discovery reply: Steam running on a PC on the same network, with
   Settings → Remote Play → Enable Remote Play. Re-run `tools/steamprobe`.
2. Then authorization (the PIN), which is where the pairing question is
   answered either way.
3. Then `src/pcc_steam.c` and a Steam screen, wiring the table above.
