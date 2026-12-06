# PCC — Player Cloud Connect

An original PS5 homebrew **game-streaming client** for jailbroken consoles.

Stream games to a jailbroken PS5 **without installing anything locally** — the
game runs on hardware you own (another PS5 or a PC) and only video/audio come
down while your controller input goes up. Nothing is downloaded, decrypted, or
installed on the jailbroken box, so there's no storage pressure and the
old-firmware install lock doesn't matter: the game isn't running on this console.

> This is a clean-room **original application**. It is not a fork of any existing
> homebrew app. It links an open-source protocol engine as a library (see below)
> rather than reimplementing Sony's streaming protocol by hand.

## Why streaming (the design principle)

Three problems this solves, and why streaming is the right shape for each:

| Problem | Why streaming fixes it |
|---|---|
| Library won't fit on console storage | Nothing is stored — the whole catalog is one menu away |
| Jailbroken console stuck on old firmware, can't install | The game runs on the *source* hardware, not this console — firmware is irrelevant |
| Want access to games you own | No local copy is ever made, so there's no license/redistribution question at all |

## Architecture

```
  ┌──────────────────────────┐          Remote Play protocol          ┌───────────────────────┐
  │  Source you own          │  ───────── (video down, input up) ───► │  Jailbroken PS5       │
  │  • a retail PS5, or      │                                        │  running PCC          │
  │  • a PC running the host │ ◄───────── controller input ────────── │  (this app)           │
  └──────────────────────────┘                                        └───────────────────────┘
```

- **Primary mode: Remote Play** — stream from a PS5/PC you own. Covers all your
  games. Lowest risk. This is the spine of the app.
- **Cloud services (modular, added over time):** PlayStation (PS Plus Premium /
  PS Remote Play) first, then **Steam** (Steam Link / Remote Play) and **Xbox
  Cloud Gaming** — each a pluggable backend behind one "Player Cloud Connect" UI.
  The brand and the mark are service-agnostic on purpose.

## Tech stack

- **Toolchain:** `ps5-payload-dev/sdk` (clang/LLVM-18) → builds an ELF payload.
- **Runtime on console:** launched by `websrv` from `/data/homebrew/PCC/`
  (`ps5-payload-elfldr` on port 9021 only suits non-graphical test payloads);
  packaged for the Prospero Homebrew Store for release.
- **Protocol engine:** libchiaki (the open-source Remote Play implementation),
  linked as a library. We write the app; it speaks the protocol.
- **Video:** **software decode** — libavcodec (H.264/H.265) via chiaki's
  ffmpeg decoder, converted and scaled to the display with libswscale. The PS5
  hardware decoder (VideoDec2) is *not* wired up yet; it is the next real
  performance step, which is why resolution / codec / bitrate are user settings.
- **Audio:** Opus decode (chiaki) → SDL audio queue, with the queue capped so
  latency can't drift upward.
- **Input:** ScePad read directly (`pcc_input.c`) so the whole DualSense goes
  up: buttons, analog triggers, sticks, both touchpad contacts with stable
  touch ids, and gyro / accelerometer / orientation. Rumble and lightbar
  commands coming back from the host are applied to the local pad. SDL's
  joystick view of the pad is the fallback (buttons and axes only).
  Share and PS aren't in the console's ScePad button set, so **L1+R1+Options**
  stands in for the PS button.
- **UI:** SDL2 software framebuffer at 1920×1080 with SDL2_ttf text (no GL).

## Status

Phases 0–4 are done: the payload builds, boots, draws its own UI, discovers
consoles on the LAN, pairs with them, and streams live video + audio with full
controller feedback. Current version: **1.11.0**.

| Done | |
|---|---|
| Toolchain + skeleton | SDK build → ELF → on-console launch via websrv |
| UI | menu, host list, settings, signing-in help, about, on-screen entry |
| Discovery | PS4 + PS5 SRCH broadcast, console name / IP / state / running app |
| Pairing | Link Device PIN typed on screen; several consoles remembered |
| Unpairing | Paired Devices screen; works for consoles that are offline too |
| Wake | wakeup packet to a console in rest mode |
| Stream | H.264/H.265 software decode + display, Opus audio out |
| Input | full DualSense up (touchpad + motion), rumble + lightbar down |
| Settings | resolution, fps, codec, bitrate, stats overlay, pad feedback, exit combo |
| Capability limits | 1080p60 by default, offered only within what the display and host can do |
| PS Plus cloud | catalogue + provisioning + stream, built but unproven (needs Premium) |
| Steam Remote Play | **works** - discovery, pairing and streaming, all proven on the console |

**Next, in order of payoff**

1. **Hardware decode (VideoDec2).** The software path is the ceiling on
   1080p60 HEVC; everything else is secondary to this. Measured on the console
   and written up in [docs/hardware-decode.md](docs/hardware-decode.md): the
   decoder *is* callable from homebrew and the ABI is confirmed, but creating
   one needs a GPU compute queue, and that is where it currently stops. The
   probe that establishes this is `tools/vdecprobe`.
2. **Audio/video sync.** Frames are presented as they decode; there is no
   presentation clock yet.
3. **Cloud backends.** Steam Remote Play works (see below). PS Plus cloud
   streaming is built but has never run against a Premium account, so treat it
   as unproven. Xbox Cloud Gaming remains unimplemented and the Cloud Services
   screen says so.
4. **Store packaging polish** for the Prospero Homebrew Store release.

## Deploying to the console

The console runs `websrv` (read-only `/fs`) and `elfldr`, and no FTP server, so
there is no built-in way to push a build onto it. `tools/pccput` is that way: a
small payload sent over elfldr that listens once on port 9123, writes the files
it is given under `/data/homebrew/`, and exits. It escalates its own
credentials to get write access and restores them before leaving, writes to a
temporary name and renames, and refuses any path outside `/data/homebrew/`.

```sh
make bundle                                      # build + package
make -C tools/pccput deploy PS5_HOST=<console-ip> # receiver waits on 9123
python3 scripts/deploy.py <console-ip> dist/PCC   # push
./scripts/verify-pcc.sh                           # confirm over websrv
```

Then launch **PCC** from websrv on the console. A manual install still works:
extract `dist/PCC-<version>.zip` into `/data/homebrew/`.

## Using it

Install by extracting `dist/PCC-<version>.zip` into `/data/homebrew/` on the
jailbroken console, then launch **PCC** from websrv.

First run, once per host console:

1. On the **host** console: Settings → System → Remote Play → Link Device,
   which shows an 8-digit PIN.
2. In PCC: **Remote Play** → the host → **Square** (pair). PCC asks for your
   PSN Account ID (base64, once — it is saved in `settings.cfg`) and then the
   PIN, both typed with the D-pad.
3. **Cross** streams. **Triangle** wakes a console that shows STANDBY.
   **R1** rescans.

The stream profile defaults to **1080p60 H265**, and Settings only offers
what your gear can actually deliver. Two things narrow it:

- **The display.** PCC reads the real output mode from
  `sceVideoOutGetResolutionStatus` at startup, before SDL takes the video-out
  handle - SDL's ps5 backend reports a hardcoded 1920x1080@60 and never asks
  the console, so it cannot be trusted for this. A 720p panel caps the list at
  720p; a 4K one unlocks nothing, because PCC's window is 1080p and that is the
  most Remote Play carries.
- **The host console.** HEVC is PS5 only: a PS4 host is H264 whichever model
  it is, so PCC asks for H264 from the start rather than being corrected
  mid-connect. Resolution is left on offer, because a PS4 **Pro** does stream
  1080p and only the base PS4 is held to 720p - and discovery cannot tell them
  apart, since the server type arrives later in the ctrl response. chiaki
  handles that case itself, dropping a base PS4 to 720p and keeping the frame
  rate, which is why `video_profile_auto_downgrade` is on.

The bottom of the Settings screen always states the ceiling and what is causing
it, so a missing option reads as a limit rather than a bug. A stored profile
that exceeds the limits is lowered on startup and PCC says so.

To undo a pairing, use **Paired Devices** on the main menu: it lists what is in
`hosts.dat` rather than what answered discovery, so a console that is off,
moved or sold can still be removed. **Square** unpairs the selected one after a
confirmation, and PCC deletes its keys for it; using it again needs a fresh
Link Device PIN. This only clears PCC's side - the console keeps its own list
of linked devices under Settings - System - Remote Play.

In the stream:

| Hold | |
|---|---|
| the exit combo | leave the stream |
| L1 + R1 + Options | PS button (host home screen) |

The exit combo is a Settings row: **L1+R1+Touchpad** (default), **L3+R3+Touchpad**
or **L1+R1+L3+R3**. All three are awkward on purpose - every face and menu
button is forwarded to the game, so a comfortable combo is one that fires while
you play. L1+R1+Options is not offered because it is the PS button above.

The **Signing in** screen on the main menu says what each backend needs — the
Remote Play PIN, where the NPSSO comes from and how long it lasts, and, for
Steam Remote Play and Xbox Cloud Gaming, what they *would* need if they
existed. Neither does.

Files PCC keeps in `/data/homebrew/PCC/`: `settings.cfg` (plain text,
hand-editable), `hosts.dat` (Remote Play pairing records) and `steam.dat` (the
device identity Steam hosts recognise). It also ships `ca-bundle.crt`, the
trust anchors for every HTTPS call it makes — a console has no certificate
store of its own, so without it certificate verification fails outright. Needs
replacing when certificates change; it is a plain PEM file. Side files (`registered.dat`, `account_id.txt`, `pin.txt`, and `npsso.txt`
if you use it) are imported on first run and then deleted, so a credential
lives in one place only and unpairing really removes it. A file whose value
did not survive the import is left alone rather than deleted, since it would
be the only copy.

## PlayStation Plus cloud streaming

Remote Play connects to a console you own; cloud streaming launches a title on
Sony's hardware. Two libchiaki calls do the heavy lifting, and
`src/pcc_cloud.c` wraps them:

| | |
|---|---|
| `chiaki_cloudcatalog_fetch_unified()` | your streamable titles, as JSON |
| `chiaki_cloud_provision_session()` | one title becomes a server address plus a launch spec |

The provisioning result maps field for field onto the `cloud_*` members of
`ChiakiConnectInfo`, so a provisioned session rides PCC's existing video, audio
and input path unchanged - `pcc_session_stream_cloud()` and
`pcc_session_stream()` share one stream loop that knows nothing about where the
stream came from.

To use it you need a **PS Plus Premium** plan (it is also region-limited) and an
**NPSSO**: a PlayStation sign-in token you obtain in a browser. Sign in to
PlayStation, open `https://ca.account.sony.com/api/v1/ssocookie`, and either
type the token into Settings or save the whole response to
`/data/homebrew/PCC/npsso.txt` on the console — PCC reads it on the next
launch, copies it into `settings.cfg` and deletes the file, so a 64-character
token need not be typed on a D-pad grid. The importer takes either the bare
token or the `{"npsso":"..."}` body the browser shows. Then Cloud Services →
**R1** to load your games, **Cross** to play one. Titles that report as not streamable are left out of the list, since
ownership and cloud availability are independent.

Both calls block on the network, so they repaint a progress message while they
work and give up after 60 seconds rather than freeze the UI. Cloud streaming
takes 720p or 1080p only, not PCC's full ladder, so the profile is mapped onto
whichever is closer - and since decoding is still software, a cloud 1080p60
stream meets the same ceiling Remote Play does.

**Status: built, compiles, deploys, and has never been run against a real
Premium account.** Nothing about it is proven.

## Steam Remote Play

Streams a PC running Steam, over your LAN. The protocol comes from
[ihslib](https://github.com/mariotaku/ihslib) (LGPL-3.0), a reverse
engineering of the Steam Link hardware, built by `scripts/build-steam.sh` -
from the `cnapolit` fork, because upstream discards Steam's current replies.
[docs/steam.md](docs/steam.md) has the whole story and the build details.

Why it fits: like libchiaki, ihslib hands over **encoded** video and audio. So
Steam's frames go into the same FFmpeg decoder and the same blit path PCC
already uses, its Opus into the same SDL audio device, and the DualSense goes
up as HID reports through ihslib's SDL provider.

On the PC: Steam → Settings → Remote Play → Enable Remote Play. Then in PCC,
**Steam** on the main menu:

| | |
|---|---|
| **R1** | find PCs running Steam |
| **Square** | pair. PCC shows a 4-digit PIN; type it into Steam on the PC under Settings > Remote Play > **Pair Steam Link**. Once per PC |
| **Cross** | stream it. Opens Big Picture, which is the interface a pad can drive |

Note the direction: the *pairing* code travels device to PC, which is why PCC
supplies it. Steam's other code - the security or connect code - goes the other
way, is set on the PC, and is given by the client on every connect; PCC prompts
for that one if a host asks when streaming starts. The device identity a paired host remembers lives in `steam.dat` — delete
it and every PC needs pairing again.

Hold the exit combo for a second to leave a stream, as on the Remote Play
path. One difference: those three buttons are not masked from the host
here, because the pad travels as HID reports rather than through PCC's own
ScePad read, so Steam sees them held too.

**Status: working.** Discovery, pairing and streaming have all run on the
console against a real PC.

## Privacy & credentials

- **No credentials ever live in this repo.** No PSN password, NPSSO, token or
  account ID is committed or hard-coded.
- PSN sign-in / Remote Play registration is performed **by the user**: the PIN
  comes from the host console's own screen and is typed into PCC on the TV.
- The Account ID is stored only in `settings.cfg` on the console, and the
  Settings screen shows it as "set" rather than printing it — that screen can
  end up on a stream.
- The **NPSSO** is treated the same way: typed on the console, stored only in
  `settings.cfg`, never printed, and shown only as "set". It is a sign-in
  token, so treat it like a password — anyone holding it can act as your PSN
  account until it expires.
- `.gitignore` excludes build output and any local config/token files.

## Legal posture

- Original, unofficial project. Not affiliated with, endorsed by, or sponsored by
  Sony Interactive Entertainment.
- Streams content the user is entitled to, from hardware the user owns. Performs
  no DRM circumvention and creates no redistributable copy of any game.

## Licence

AGPL-3.0-only. Not a preference: PCC links libchiaki from chiaki-ng, which is
AGPL-3.0-only, so a distributed work linking it has to be the same. Anyone
given a PCC binary is entitled to the source it was built from, which is this
repository.

Every library PCC is built from, its licence, and what it does here:
[THIRD-PARTY.md](THIRD-PARTY.md).
