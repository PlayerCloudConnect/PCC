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

## Personal details: the standing rule

Nothing personal goes into a public drop. Not an address, not a host name, not
a profile name, not a handle.

### Done

The working tree is clean of it, checked rather than assumed:

- **No credentials have ever been committed.** None of the eight gitignored
  credential files - `settings.cfg`, `hosts.dat`, `registered.dat`,
  `account_id.txt`, `pin.txt`, `npsso.txt`, `steam.dat`, `xbox.dat` - appears
  anywhere in the history, nor does `assets/sce_module/`. A scan of tracked
  sources for 64-character tokens found only checksums.
- **No LAN addresses.** The development console and PC were in the docs and
  baked into eight scripts as defaults. The scripts now *require* `PS5_HOST`
  and fail with a usage message without it, which is also the right behaviour:
  a script that silently defaults to an address sends packets at a stranger's
  machine when someone else runs it. Examples use `192.168.1.50`, which is
  nobody's.
- **No host or profile names.** `steamprobe`'s output in `docs/steam.md`
  quoted the PC's real host name; it now reads `P_HOST-00`.
- **`tools/steamprobe` no longer ships a PC address.** `PROBE_UNICAST_HOST`
  defaults to empty and the probe says how to set it, instead of carrying
  someone's machine in the source.
- **No handle in the docs.** Three sentences referred to the author by
  initials; they now say what was done rather than who did it.

The remaining addresses in the tree belong to Microsoft (`13.104.x`,
`2603:1030::`) or are documentation prefixes (`2001:0::/32`, Teredo). Those
are not personal and are worth keeping - they are what the measurements were
taken against.

### The history was rewritten too

All 120 commits were rewritten with `git filter-branch` - file contents,
commit messages and the commit identity. The identity mattered most: every
commit had carried a real email address in both its author and committer
fields. It now reads

    Player Cloud Connect <365307231+PlayerCloudConnect@users.noreply.github.com>

which is the form GitHub links to the account, so the commits still count as
its contributions while publishing no address.

Verified by cloning the result fresh and auditing it, rather than by trusting
the run: 120 commits, one identity, nothing matching an address, a host name,
the handle or a mail domain in any file of any commit, and no credential file
ever present. The tip tree is byte-identical to what it was before the
rewrite, so none of this changed the code.

One trap worth knowing if this is ever done again: the first pass used
`sed -E`, where `(C)` is a capture group, so the pattern
`Copyright (C) 2026 <name>.` silently matched nothing. The addresses were
replaced and the copyright lines were not, and only re-checking every commit
afterwards caught it. Plain `sed` for anything containing parentheses.

**The repository itself was then recreated.** A force-push leaves the old
objects reachable on GitHub's servers by direct SHA URL for some time, and
only GitHub support can garbage-collect them. Rather than ask, the old
repository was renamed to `PCC-old-rewritten` and a fresh `PlayerCloudConnect/PCC`
created and pushed to, so the published repository has never held the old
objects at all. The URL is unchanged, which matters because it is in the
catalogue record, `INSTALL.txt` and the About screen.

`PCC-old-rewritten` is still there, private, holding the old history. Delete
it once there is no doubt about the new one. The local bundle
`../pcc-backup-before-rewrite.bundle` holds the pre-rewrite state if anything
needs recovering.
