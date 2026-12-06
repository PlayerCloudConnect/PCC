# What PCC is built from, and under what terms

PCC links all of this statically, so the licences below apply to the binary in
a release as much as to this source tree.

## Why PCC is AGPL-3.0

Not a preference — a requirement. PCC's Remote Play engine is **libchiaki**
from chiaki-ng, whose sources carry

```
SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
```

AGPL-3.0-**only**, with an OpenSSL linking exception. A work that links it and
is distributed has to be AGPL-3.0 too. Everything else here is compatible with
that; nothing else forces it.

In practice: anyone receiving a PCC binary is entitled to its complete
corresponding source, which is this repository, and may modify and
redistribute it under the same terms.

## The libraries

| | licence | what it does here |
|---|---|---|
| [chiaki-ng](https://github.com/tertiumndatur/chiaki-ngc) (libchiaki) | AGPL-3.0-only, OpenSSL exception | PlayStation Remote Play and PS Plus cloud |
| [ihslib](https://github.com/cnapolit/ihslib) (`satelight` branch) | LGPL-3.0 | Steam In-Home Streaming |
| [libdatachannel](https://github.com/paullouisageneau/libdatachannel) | MPL-2.0 | WebRTC, for Xbox Cloud Gaming |
| libjuice, libsrtp, usrsctp | MPL-2.0 / BSD | bundled with libdatachannel: ICE, SRTP, SCTP |
| FFmpeg (libavcodec, libswscale, libavutil) | LGPL-2.1+, **GPL-2.0+ as built** | software H.264 and HEVC decode, colour conversion |
| x264 | GPL-2.0-or-later | pulled in by the FFmpeg build in the SDK's ports |
| SDL2 | Zlib | window, input, audio |
| SDL2_ttf, FreeType | Zlib / FTL or GPL-2.0 | on-screen text |
| OpenSSL | Apache-2.0 | TLS, and the credential encryption in `pcc_secret.c` |
| Opus | BSD-3-Clause | stream audio |
| libcurl | curl (MIT-like) | every HTTPS call |
| json-c | MIT | every JSON body |
| mbedTLS | Apache-2.0 | required by ihslib |
| protobuf-c | BSD-2-Clause | ihslib's wire format |
| openlibm | MIT and others | the SDK has no libm |
| [qrcodegen](https://github.com/nayuki/QR-Code-generator) | MIT | the sign-in QR code (`third_party/qrcodegen`) |
| [stb_image](https://github.com/nothings/stb) | MIT or Unlicense | store artwork (`third_party/stb`) |
| [ps5-payload-dev SDK](https://github.com/ps5-payload-dev/sdk) | mixed, see that project | the toolchain and libc |

### Files copied verbatim from the SDK

`tools/pcclaunch/make_fself.py` and `tools/pcclaunch/eboot.x` are copied
unmodified from `samples/install_app/` in the
[ps5-payload-dev SDK](https://github.com/ps5-payload-dev/sdk), which is
**GPL-3.0-or-later, (C) John Toernblom**. They are the fake-signer and the
linker script for a native eboot, and there is no point reimplementing
either: the signature fields are what the loader accepts, not a design
decision. GPL-3.0 is compatible with AGPL-3.0 here. `tools/pcclaunch/eboot.c`
is PCC's own, but its `__syscall` helper and `_start` follow that sample's
shape closely, because a freestanding binary has only one.

### A note on x264

PCC only ever decodes. x264 is an **encoder**, and is linked only because the
prebuilt FFmpeg in the SDK's ports was configured with it. Its presence is what
makes that FFmpeg GPL rather than LGPL. Building FFmpeg without x264 would drop
that, and would be worth doing if PCC ever needed to be anything other than
AGPL — but libchiaki already requires AGPL, so it changes nothing today.

## Protocol work that is not code

The Xbox Cloud protocol in `src/pcc_xcloud.cpp` and `docs/xcloud.md` was
written from scratch against observed endpoint behaviour, with
[psbox-cloud-gaming](https://github.com/RafaelNGP/psbox-cloud-gaming) (GPL-3.0)
read as a reference for **what the service expects** — endpoint paths, JSON
field names, the shape of the input report. No code was copied from it. Where
one of its findings is relied on, the comment says so.

The same is true of the store format in `docs/store.md`, which was measured off
a console and from the public
[ps5-homebrew-catalog](https://github.com/blackbearreloaded/ps5-homebrew-catalog).

## What PCC does not do

No game is downloaded, decrypted, or installed. Nothing circumvents
copy protection. Every backend streams from hardware or a service the user
already has access to, and only video and audio come down while controller
input goes up.
