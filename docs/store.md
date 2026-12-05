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

## Still unknown

- **How a submission is packaged.** The receipt proves a sha256 of *something*
  downloaded, and the install lands in `/data/homebrew/<titleId>/`, but what
  the store fetches — a zip, a tar, something else — is not visible from the
  receipts alone.
- **Who allocates a titleId.** Every homebrew app sits in `PPSA99xxx` and
  `catalogId` carries an author handle, which suggests the store maintainer
  assigns both. Twenty-four are in use on this console, which is a collision
  hint and not an allocation. Squatting a number without asking would be a
  poor way to join someone else's registry.

Both of those want a question to whoever runs the store rather than more
reading.
