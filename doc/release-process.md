Release Process
====================

## Before tagging

There are no release branches. The lead maintainer
([`MAINTAINERS.md`](/MAINTAINERS.md)) tags releases from `master`, so
everything below happens on `master`.

* Set the version in [`CMakeLists.txt`](/CMakeLists.txt). Release candidates
  additionally set `CLIENT_VERSION_RC`.
* Regenerate the man pages after rebuilding the binaries, see
  [gen-manpages.py](/contrib/devtools/README.md#gen-manpagespy). They carry the
  version in their `.TH` header and body; skipping this ships man pages
  advertising the previous release.
* Regenerate the example config, see
  [gen-bitcoin-conf.sh](/contrib/devtools/README.md#gen-bitcoin-confsh). The
  generated file records the daemon's own default values, so it goes stale
  whenever a default changes.
* Update the fixed seeds if the reachable set has changed, see
  [contrib/seeds](/contrib/seeds/README.md). A fixed seed pointing at a
  renumbered host cannot be corrected without a new release.
* Update `chainTxData` for mainnet and testnet4 in
  [`src/kernel/chainparams.cpp`](/src/kernel/chainparams.cpp) from
  `getchaintxstats` on a synced node, and confirm a second node returns the
  same values for `getchaintxstats <window_block_count> <window_final_block_hash>`.
  It drives the sync progress estimate (`verificationprogress` and the GUI's
  progress bar), which drifts as the data ages; with all zeros it reads 100%
  from the first block.
* Write the release notes under `doc/release-notes/`. List breaking changes
  even when there are none, and keep known issues honest.
* Run [`contrib/devtools/check-upstream-identifiers.py`](/contrib/devtools/check-upstream-identifiers.py)
  and confirm nothing new has appeared on the shipped surface.
* Run the full local regression set, `test/truenorth/all.sh`. Four of those
  scripts are deliberately absent from CI because they execute
  `truenorth-miner` or mine enough regtest blocks to look like mining on a
  hosted runner: `local_testnet_sync.sh`, `local_testnet_multitx.sh`,
  `local_testnet_qrh.sh` and `local_testnet_seed_rotation.sh`. Nothing else
  covers the miner's template handling, the BIP141 commitment, or the
  per-epoch seed rotation, so skipping this step ships those paths untested.
* Run the functional suite once, deliberately, via `workflow_dispatch` or
  locally. It has no schedule for the same reason.
* Check that `doc/` contains no instruction that would send a reader to
  upstream Bitcoin Core infrastructure. The documentation is inherited, so this
  regresses rather than staying fixed.

This project does not use Transifex, does not maintain translations, and has no
release-candidate testing meta-issue.

### Tagging

Tags are signed. The signing subkey lives on a machine separate from the
working checkout (see [`SECURITY.md`](/SECURITY.md)), so the tag is created
there and the ref moved across rather than signed in place. GPG needs a TTY for
pinentry, so this is an interactive step.

Keep commit and tag timestamps in the project's historical timezone so the
history stays consistent.


## Building

Releases are built by GitHub Actions from the tagged source, not on a
maintainer's machine. There is no Guix build, no multi-builder signature
plurality, and no detached codesigning step. Pushing a `v*` tag triggers
`.github/workflows/release.yml`, which can also be run manually from the
Actions tab via `workflow_dispatch`.

The `build` job produces the daemon, `truenorth-cli` and the miner on three
platforms:

| Platform | Runner | Built via |
|----------|--------|-----------|
| `linux-x86_64` | `ubuntu-24.04`, in an `ubuntu:22.04` container | `depends`, `x86_64-pc-linux-gnu` |
| `macos-arm64` | `macos-latest` | native |
| `windows-x86_64` | `ubuntu-24.04` | cross-compiled, `x86_64-w64-mingw32` |

The Linux binaries run on any x86-64 Linux with glibc 2.35 or newer
(Ubuntu 22.04, Debian 12 and later) with no packages installed. They are
built against the container's glibc, which sets that floor, and libevent,
SQLite, libnuma and libstdc++ are linked statically. The smoke test fails
the job if a binary needs a newer glibc symbol or a shared library outside
the base system (`contrib/devtools/check-linux-portable.sh`), or if NUMA
support was not built in. Moving the container to a newer Ubuntu raises
the floor; change the `2.35` in the workflow only together with the README.

Each job archives `truenorth-<tag>-<platform>.tar.gz` (`.zip` on Windows)
with a `.sha256` beside it, attaches a build provenance attestation binding
the archive to the workflow run and commit, and uploads to the release.

The `gui` job builds `truenorth-qt` on the same three platforms, with Qt and
its other dependencies built from `depends` as static libraries, so the GUI
needs no Qt installed and the macOS app links only system libraries. On
Linux it is built in the same container, and needs glibc 2.35 plus the X11
and font libraries every desktop has. Each
platform gets its own archive, `truenorth-<tag>-<platform>-gui.tar.gz` on
Linux and `.zip` on macOS (an ad hoc signed `TrueNorth-Qt.app`) and Windows,
with the same `.sha256`, attestation and upload. The depends output is
cached; when `depends/` changes, the first build takes well over an hour.
A GUI failure does not stop the `build` job's archives.

### Test builds

A manual run with **publish** left unticked is a test build: it accepts a
branch as well as a tag, builds and smoke-tests everything, skips the
version-against-tag check when given a branch, and keeps the archives as
workflow artifacts for 14 days instead of uploading them. Use it before a
release that changes the workflow or `depends/`. Tick **publish** only to
rebuild and upload an existing release; tag pushes always publish.

Only the lead maintainer's account publishes. A manual run with **publish**
ticked, or a re-run of a publishing run, started by anyone else stops at the
first job, `publisher`. Test builds are open to anyone who can run workflows.
The check prevents accidents and is not a security boundary; the signature
over `SHA256SUMS` is what a downloader relies on.

**The builds are not reproducible.** Neither the provenance attestation nor
the GPG signature lets anyone recompile the tag and confirm it yields the
published bytes. Say so in the release notes rather than implying otherwise.

### Push the tag

Pushing the signed tag starts the build. Watch the workflow to green before
touching the release page.


### Sign and publish the checksums

The workflow publishes per-archive `.sha256` files, but `SHA256SUMS` and its
detached signature are produced offline and uploaded afterwards:

1. Download every release archive once the workflow is green.
2. Generate `SHA256SUMS` covering all of them.
3. Sign it with the release subkey on the signing machine, producing
   `SHA256SUMS.asc`. GPG needs a TTY for pinentry, so an interactive session
   is required rather than a piped command.
4. Upload both files to the release.

### Verify the release as a user would

Before announcing, verify the published artifacts the way a stranger will, in
a keyring containing no secret keys:

```bash
gpg --homedir "$(mktemp -d)" --import contrib/keys/septentrion-dev.asc
gpg --homedir ... --verify SHA256SUMS.asc SHA256SUMS
sha256sum -c SHA256SUMS
```

Checking that the signature validates is not the same as checking that the
published instructions lead a reader to the right conclusion. Signing is done
by a subkey, so the first fingerprint GPG prints is not the one published as
the release key; confirm the documented steps match the actual output. See
[`SECURITY.md`](/SECURITY.md).

Also run `contrib/devtools/check-upstream-identifiers.py` and confirm nothing
new has appeared on the shipped surface.

### Announce

Canonical announcement is a GitHub Discussion, with the IRC topic carrying the
release key fingerprint. Do not claim reproducible builds, and do not state a
hashrate the project cannot measure.


## Additional information

#### <a name="how-to-calculate-assumed-blockchain-and-chain-state-size"></a>How to calculate `m_assumed_blockchain_size` and `m_assumed_chain_state_size`

Both variables are used as a guideline for how much space the user needs on their drive in total, not just strictly for the blockchain.
Note that all values should be taken from a **fully synced** node and have an overhead of 5-10% added on top of its base value.

To calculate `m_assumed_blockchain_size`, take the size in GiB of these directories:
- For `mainnet` -> the data directory, excluding the `/testnet3`, `/testnet4`, `/signet`, and `/regtest` directories and any overly large files, e.g. a huge `debug.log`
- For `testnet` -> `/testnet3`
- For `testnet4` -> `/testnet4`
- For `signet` -> `/signet`

To calculate `m_assumed_chain_state_size`, take the size in GiB of these directories:
- For `mainnet` -> `/chainstate`
- For `testnet` -> `/testnet3/chainstate`
- For `testnet4` -> `/testnet4/chainstate`
- For `signet` -> `/signet/chainstate`

Notes:
- When taking the size for `m_assumed_blockchain_size`, there's no need to exclude the `/chainstate` directory since it's a guideline value and an overhead will be added anyway.
- The expected overhead for growth may change over time. Consider whether the percentage needs to be changed in response; if so, update it here in this section.
