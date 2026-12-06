# Getting PCC into the Prospero homebrew store

Everything here was measured off a console that already has the store and two
dozen apps installed, by reading them over websrv's `/fs`. None of it is
documented anywhere I could find, and the websrv README describes a different
thing entirely — so this file is the evidence, not a guess.

The lead was the owner's: he looked in the store's own folder and found `receipts/`.

## What the store records

`/data/prosperostore/receipts/<TITLEID>.json`, written when an app installs:

```json
{"schema":1,
 "titleId":"PPSA99350",
 "location":"/data/homebrew",
 "contentVersion":"01.002.000",
 "releaseTag":"1.2.0",
 "sha256":"2d728ab455ddba3b66b713cc0f0ec5db6f2742596fda1cfaa397c4d1d0e382ec",
 "installedAt":"2026-11-29T21:08:08Z",
 "catalogId":"PPSA99008-mihawk-99"}
```

Five receipts read. What holds across them:

| field | what it is |
|---|---|
| `titleId` | `PPSA99xxx` for homebrew. The store keys everything by it |
| `location` | `/data/homebrew`, always |
| `contentVersion` | author-chosen; `01.002.000` for a `1.2.0` release |
| `releaseTag` | free-form. Seen: `1.2.0`, `1.10.00`, `vk-285-355`, `adopted` |
| `sha256` | of the downloaded artefact. One entry is all zeroes (hand-adopted) |
| `catalogId` | `<titleId>-<author>-<nn>`, present on some |

A receipt is written **after** an install, by the store client. It is not a
manifest and says nothing about what goes inside a submission — but it does
pin the install location, the titleId convention, and the fact that the
artefact is hashed.

`contentVersion` being author-chosen is worth knowing: `01.002.000` for
`1.2.0` is exactly the `%02d.%03d.%03d` that `scripts/release.py` already
produces, so that part needs no change. The app that shipped `1.10.00` as
`01.100.000` simply numbered its own differently.

## What a store app actually is

This is the part that matters, and it is not what PCC is.

```
/data/homebrew/PPSA99350/     sce_sys  assets  eboot.bin  sce_module
/data/homebrew/PPSA99008/     eboot.bin  sce_module  sce_sys  lapy.elf  ui  ...
```

Two things follow:

1. **The folder is named by titleId**, not by a friendly name. PCC installs to
   `/data/homebrew/PCC/`.
2. **They contain `eboot.bin` and `sce_module/`.** These are fake-signed
   **native apps**, launched by the title loader. PCC is an ELF payload
   launched by websrv's `/hbldr`, which is a different mechanism entirely.

Their `param.json` is the full native form, not the cut-down one PCC ships:

```json
{"applicationDrmType":"free",
 "conceptId":"99350",
 "contentId":"UP9000-PPSA99350_00-STEAMREMOTEPLAY0",
 "contentVersion":"01.002.000",
 "attribute3":524352,
 "downloadDataSize":256,
 "gameIntent":{"permittedIntents":[{"intentType":"launchActivity"}]},
 "localizedParameters":{"defaultLanguage":"en-US",
                        "en-US":{"titleName":"SteamRemotePlay"}},
 "masterVersion":"01.00", ...}
```

Note `UP9000-` and not the `IV0000-` PCC uses, the `conceptId` holding the
numeric part of the titleId, and the sixteen-character label at the end of
`contentId`.

## So Phase 5 is a conversion, not a packaging step

To be installable from this store PCC has to become a native app. The SDK can
do it — `$PS5_PAYLOAD_SDK/samples/install_app/` has `eboot.c`, a linker script
`eboot.x`, and `make_fself.py`, which fake-signs an ELF into an `eboot.bin`
with an AUTHID and an AUTHINFO blob. So the toolchain is there and the sample
is the recipe.

What the conversion means:

- link PCC with `eboot.x` and fake-sign it to `eboot.bin`
- a native `param.json`, a `PPSA99xxx` titleId and a matching `contentId`
- install to `/data/homebrew/<TITLEID>/`
- launched by the title loader rather than websrv, which also means PCC stops
  depending on websrv being installed at all

**And it may unlock hardware video decode.** `docs/hardware-decode.md` closed
that question with one structural difference left standing: psbox and
ProsperoLight are native apps and PCC is a payload, and `libSceVideodec2`'s
compute queue faults for us where it works for them. A native PCC is exactly
the experiment that was missing. Nothing promises it works — but every stream
PCC runs is decoded on the CPU today, so it is worth the attempt.

## Both unknowns, answered

The store's own cache gave up the catalogue schema:

```json
{"titleid":"PPSA01153","status":"available","name":"OliSe Player",
 "kind":"app","author":"Marice","version":"02.001.000",
 "content_version":"02.001.000","format":"zip","size":12456020,
 "icon_small":"https://blackbearreloaded.github.io/ps5-homebrew-catalog/...",
 "sandbox":"leaves"}
```

`format: "zip"`, and that URL is a public repository - so the whole process is
documented after all, just not anywhere a search for "PS5 homebrew package
format" would find it. From its README:

1. Package the app as a **`.zip` of its app folder**, the only format accepted.
2. Publish it in a **GitHub release of a public repository**, tagged with the
   app's version.
3. Open a pull request adding `apps/<TITLEID>.json`: `titleid`, `name`,
   `kind`, `author`, `source_repo`, `artifact_url`, `icon_url`.
4. Automation verifies the record, the publisher, the release and its tag, the
   sha256 from GitHub's own digest, and the icon. A daily health check
   re-verifies every listed release.

The catalogue stores no binaries: downloads come from the developer's own
release, pinned by sha256. `make release` already produces exactly that
artefact and its checksum.

**Title IDs are first come, first served** and self-reserved - add
`apps/<TITLEID>.json` and it is yours; a clash is listed as
`apps/<TITLEID>-<owner>.json`. Nobody has to allocate one, which is the
opposite of what the receipts suggested.

## The one requirement PCC does not meet

> **Native apps only.** Every listing is an application built for the PS5 that
> installs as a title with its own title ID (`eboot.bin` and `sce_sys/`). ELF
> payloads, PS4 packages, backports, emulator ROMs and web pages aren't
> listed.

That is explicit, and it rules out the middle option. A small native
`eboot.bin` that chain-loads PCC's payload would still be a payload app in
substance, and the rule names ELF payloads as excluded. So there is no
shortcut: being listed means the full native port, with everything PCC links
rebuilt against the native target rather than the payload sysroot.

What a store app actually contains, measured, is the size of that job:

```
PPSA99350 (SteamRemotePlay)
  eboot.bin     1,483,590 bytes
  sce_module/   libc.prx
```

A 1.4 MB fake-signed eboot linking the system's own libc, against PCC's 43 MB
of statically linked SDL2, FFmpeg, OpenSSL, libchiaki, libdatachannel and
ihslib - all built for the payload environment.

One other thing needed either way: a **public GitHub repository**, since the
catalogue points at a release in one and verifies the publisher. PCC's history
is local only.

## The home-screen tile: don't build a forwarder, use the one that exists

Measured on the console, 2026-12-06, after four attempts at hand-building a
native tile for PCC (`tools/pcclaunch`, `tools/pccstage`).

Every homebrew app in `/data/homebrew` that actually launches ships
`sce_module/libc.prx` next to a real native `eboot.bin`:

| app | eboot.bin | sce_module |
|---|---|---|
| PPSA99350 Steam Remote Play | 1,483,590 | libc.prx |
| PPSA99930 Forwarder Manager | 32,345,904 | libc.prx |
| PPSA99002 ProsperoLight | 59,176,476 | libc.prx |
| **PPSA99777 PCC (ours)** | **5,408** | **none** |

PCC's is a freestanding stub with no modules, and it never reaches `main` -
with per-line tracing it still leaves no log, while a payload writing to the
same directory succeeds. Closing that gap means building against the native
toolchain, which is the native port, not a stub.

Two of those apps carry a `lapy-manifest.json`:

```json
{ "mode": "elf-helper", "schema": "lapy-owned-build/1",
  "target_title": "PPSA99930", "validated_firmware": ["12.02"] }
```

**Lapy wraps an ELF payload inside a fake-signed native app** - which is
exactly what a forwarder is, and exactly what `tools/pcclaunch` was trying
to be by hand. PPSA99930 is named *Forwarder Manager* and ships
`assets/forwarder-template` and `assets/launcher`.

So the tile is not a thing to build here. Open Forwarder Manager on the
console and point it at `/data/homebrew/PCC/pcc.elf`. `tools/pcclaunch` and
`tools/pccstage` stay in the tree because what they established is written
down in their comments, but neither should be developed further.

## Submission to the Prospero Store, re-checked 2026-12-06

Read from the catalogue's own `docs/` (`submitting.md`, `artifact-formats.md`,
`review-policy.md`) rather than inferred, and cross-checked against
prosperostore.net, which agrees and adds nothing. 282 apps listed.

### What is required

| | |
|---|---|
| A **native PS5 app** | installed as its own title: `eboot.bin` + `sce_sys/param.json` |
| A **public GitHub repository** | no licence detected means the app lists as `Unlicensed` |
| A **published release** | tagged with the version; drafts, CI artifacts and other download sites are not accepted |
| One **`.zip` asset** | the folder `<TITLEID>/` at the top of the archive. The only format at the moment; `.ffpkg` and `.ffpfsc` are not accepted |
| **`contentVersion`** | raised every release, PlayStation format `01.015.000`; this is how a console knows a copy is stale |
| A **title ID** no listed app uses | not `PPSA99999` (the boilerplate default), not `CUSA`/`NPXS` |
| A **type and category** | app, game or tool, plus one of eleven shelves |
| A **square icon** | 512x512 PNG at a stable HTTPS URL, pinned to a tag or commit |
| The **PR from the owning account** | otherwise it waits for a maintainer |

CI verifies only that the asset's SHA-256 matches GitHub's own digest and that
it is under 2 GiB. **The catalogue never downloads, opens or runs artifacts.**
Everything else is maintainer review: publisher, provenance, distinctness,
honesty, licence - and scope.

### The one thing that disqualifies PCC today

From `review-policy.md`, and in the same words in `submitting.md`:

> **Scope.** The app is native PS5 homebrew: built for the PS5 and installed as
> its own title (`eboot.bin`, `sce_sys/`). **ELF payloads**, PS4 packages,
> backports, emulator ROMs and web pages are out of scope.

PCC is an ELF payload. That is the whole gap, and it is the same gap that
stops the home-screen tile working - the two problems are one problem.

### What PCC already satisfies

Title ID PPSA99777 (verified free across all 282 records); AGPL-3.0, which
allows redistribution; an original app, not a fork of anything listed; a
512x512 `sce_sys/icon0.png`; a repository owned by the submitting account;
and `scripts/release.py`, which already emits a zip plus a sha256 and keeps
`contentVersion` in step with `PCC_VERSION`. Packaging changes needed: the
folder inside the archive must be named `PPSA99777`, not `PCC`, and the asset
`PPSA99777.zip`.

### Why this is more tractable than it sounded

The SDK has **one toolchain and one sysroot**. `toolchain/prospero.mk` is what
both the payload samples and `samples/install_app` use, and the 183 static
libraries in `target/user/homebrew/lib` - SDL2, libavcodec, OpenSSL and the
rest - are built with it. A native app is therefore not a different compiler
or a different set of ports. What differs is the **link step** and the
**signature**: the sample links `--static -T eboot.x` with no libc and then
runs `make_fself.py`, while the apps that work on this console ship
`sce_module/libc.prx` beside a dynamically linked `eboot.bin`.

So the next experiment is cheap and decisive: fake-sign PCC's existing
`pcc.elf` into an `eboot.bin`, ship `sce_module/libc.prx` with it, and install
it as PPSA99777. If the loader accepts a dynamically linked, libc-using binary
signed that way, the native port is mostly packaging. If it refuses it, the
port is a real rebuild and we will know which.

### End-user path once it is native

ProsperoStore installs the `.zip` into `/data/homebrew/<TITLEID>/`,
[ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) scans that folder
and registers the title, and the tile appears. **No forwarder, and nothing for
the user to do beyond having the usual payloads running.** The forwarder work
was only ever a workaround for not being native, and a native app does not
need one.


## Resolved: the tile launches (2026-12-06)

Six rounds. Writing down what was actually true, including the two things
above and in earlier commits that were wrong.

### What the loader rejected, and it was two bytes

Every failed launch - the 35 MB dynamically linked `eboot.bin` and the 5 KB
freestanding stub alike - died before `main()`, with no notification, no
log and a generic error. The cause was `e_ident`:

| binary | `EI_OSABI` | `EI_ABIVERSION` |
| --- | --- | --- |
| PPSA99350 (launches) | 9 (FreeBSD) | 2 |
| PPSA99930 (launches) | 9 (FreeBSD) | 2 |
| PCC native (rejected) | 0 (SYSV) | 0 |
| pcclaunch (rejected) | 0 (SYSV) | 0 |

`e_ident` is read before `e_type` and before any segment, so this rejected
both binaries identically no matter what else was fixed - `e_type`, the
kernel library, `.sprx` -> `.prx`, `PT_SCE_PROCPARAM`. It is listed as the
first requirement in heydemoura/ps5-forwarder-manager's
`docs/NATIVE_TOOLING.md`, which was read before all that work and skipped
past. `scripts/set-sce-abi.py` sets it, before `make_fself`.

### What ships: stub plus payload, and it is a native app

`tools/pcclaunch` is a freestanding eboot - no libc, own `_start`, raw
syscalls, **imports nothing** - that asks websrv over loopback to launch
`pcc.elf`. With no imports there are no NIDs to resolve, which is why a
5 KB stub can be a native app and a 35 MB one cannot. Confirmed on console:

```
--- pcclaunch reached main
socket ok
connected to websrv
```

It stops there because websrv hijacks `SceSysCore` and tears the stub down
mid-request. That is the launch succeeding.

### Corrections

- **A full native PCC is not reachable by patching.** Sony's loader resolves
  imports by NID hash with SCE-specific dynamic tags and module ids; PCC's
  ELF carries ordinary ELF symbol names. `ps5-native-tool` exists to emit
  that, and its own hardware-validated baseline is a graphical Hello World.
  The paragraph above claiming the port was "mostly packaging" was wrong.
- **A stub that chain-loads a payload is not disqualified.** PPSA99930 on
  this console is Forwarder Manager - a chain-loader, catalogued, native.
  The earlier claim that the catalogue takes only self-contained native apps
  was not supported by anything, and is worth confirming with the maintainer
  rather than assumed either way.
- **A forwarder cannot launch PCC.** Its launcher works by
  `sceSystemServiceLaunchApp(TITLEID)` with argv, so it forwards only to an
  installed native app. `/data/forwarder-manager/launcher.log` has the
  attempt: `argv[1] = /data/homebrew/PCC/pcc.elf`, target `PPSA00000`,
  `0x80940031`.
- **`/data` is writable by a native app.** The missing boot log was blamed
  on a sandbox; `/data/forwarder-manager/launcher.log` disproves it. The
  binary simply never ran.
- **websrv ignores `Range`.** A ranged read returns the file from offset 0,
  which will quietly fool a byte-offset check. Download and compare instead.
  FTP on 2121 still serves stale content; verify through websrv.
