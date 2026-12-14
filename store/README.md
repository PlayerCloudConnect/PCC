# Submitting PCC to the Prospero homebrew store

Everything in this folder is for the catalogue, not for the console.

The catalogue is **[darkxex/ps5-homebrew-catalog](https://github.com/darkxex/ps5-homebrew-catalog)**
(GPL-3.0), which is what prosperostore.net serves. One JSON record per app under
`apps/<TITLEID>.json`; the catalogue stores no binaries at all, and downloads
come from the developer's own GitHub release.

`PPSA99777.json` here is PCC's record, ready to copy into a PR against that
repository.

## State, checked 2026-12-14

| | |
|---|---|
| Records in the catalogue | 294 |
| `PPSA99777` | **free** - only `PPSA99770` and `PPSA99773` are taken in that range |
| Category | `streaming` - the catalogue's own words for it are "Cloud gaming and remote play" |
| Precedent | Steam Remote Play (`PPSA99350`) and ProsperoSunshine (`PPSA47989`) are both listed under it |

The title ID was verified by listing `apps/` directly rather than by searching
the site, because one record per app means that listing is the whole answer.
It is first-come, first-served, so check it again before submitting.

## What the catalogue actually requires

Corrected against the docs on 2026-12-14. Several things recorded earlier as
requirements are recommendations, which matters because designing around a
rule that does not exist is its own kind of mistake.

| | Required? | |
|---|---|---|
| Native PS5 app, installed as its own title | **yes** | `eboot.bin` + `sce_sys/`. ELF payloads are explicitly out of scope |
| Public GitHub repository | **yes** | no detected licence means it lists as `Unlicensed` |
| Published release, not a draft | **yes** | pre-releases are fine; drafts, CI artifacts and other download sites are not |
| One `.zip`, with `<TITLEID>/` at the top | **yes** | the only accepted format; `.ffpkg` and `.ffpfsc` are refused |
| Title ID unused, and not `PPSA99999` | **yes** | `CUSA` and `NPXS` prefixes are refused; custom prefixes are allowed |
| `version` matching the release tag | **yes** | e.g. tag `v1.17.0` with `"version": "1.17.0"` |
| Asset at most 2 GiB | **yes** | GitHub's own limit; ours is 16.5 MiB |
| `contentVersion` in `01.017.000` form | *recommended* | a missing one is a CI warning, not a failure. It is how a console knows a copy is stale, so PCC sets it |
| Square icon at a stable HTTPS URL | *recommended* | 512x512 recommended, 256x256 minimum, PNG/JPEG/WebP, at most 2 MiB. Pin it to a tag or commit |
| PR from the account owning the repo | *should* | from another account it passes with a `third-party` label and waits for a maintainer |

CI verifies only that GitHub's SHA-256 digest of the asset matches the record
and that it is under 2 GiB. **The catalogue never downloads, opens or runs the
artifact.** Everything else - publisher, provenance, distinctness, honesty,
licence, scope - is maintainer review.

## Scope, which was the old blocker and is not any more

The review policy's scope rule is the one that used to disqualify PCC:

> The app is native PS5 homebrew: built for the PS5 and installed as its own
> title (`eboot.bin`, `sce_sys/`). **ELF payloads**, PS4 packages, backports,
> emulator ROMs and web pages are out of scope.

PCC was an ELF payload. It is now a native title with its own home-screen
tile - see `docs/native-app.md` for what that took. That gap is closed.

The policy says nothing about streaming clients, Steam, Xbox Cloud or Remote
Play either way; the only refusals it names are pirated content, tools whose
main purpose is piracy, malware, and apps that exfiltrate user data. PCC
streams from hardware the user owns or rents and installs nothing on the
console, and the catalogue already lists two other streaming clients.

## Building the asset

    python3 scripts/store-release.py

Builds the title as `PPSA99777` - not the `PPSA99779` development id the
console has been running - and writes `dist/PPSA99777.zip` plus a `.sha256`.
It refuses to produce an archive whose `param.json`, required files or icon
size are wrong, because every one of those comes back as a rejection days
later rather than an error now.

The archive is reproducible: two runs of the same tree give the same digest,
which is worth having when the digest is the only thing CI checks.

## What is left, and none of it can be done from here

1. **Make the repository public.** The catalogue requires it, and it is also
   what makes `icon_url` and `source_repo` resolve.
2. **Tag `v1.17.0` and publish a release** from the owning account, with
   `PPSA99777.zip` as the only asset.
3. **Check GitHub's digest** against `dist/PPSA99777.zip.sha256` and update
   `sha256` in the record if the asset is rebuilt.
4. **Open the PR** against `darkxex/ps5-homebrew-catalog` adding
   `apps/PPSA99777.json`, from the account that owns this repository.

One per PR: the catalogue takes a single record per pull request.

## Before making the repository public

Worth a deliberate look rather than a reflex, because it cannot be undone by
making it private again - anything pushed has been published.

- `.gitignore` covers `settings.cfg`, `hosts.dat`, `registered.dat`,
  `account_id.txt`, `pin.txt`, `npsso.txt`, `steam.dat`, `xbox.dat` and
  `assets/sce_module/`. Confirm none of them is in the history, not just the
  working tree.
- The logs under `/data` on the console hold candidate addresses and tokens.
  They are not in the repository and should not be committed.
- `docs/` quotes measured values from the owner's own console, including its LAN
  address. That is in the history already.
