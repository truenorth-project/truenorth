# TrueNorth Core v30.5.6

The first release with the GUI, `truenorth-qt`, as release binaries, for
Linux, macOS and Windows. It also makes the Linux binaries run on older
systems with nothing installed, gives the sync progress estimate real data,
stops the node's peer list blocking during a headers sync, and adds mainnet
checkpoints at heights 30,000 and 35,000. Upgrading is recommended for
everyone, and especially for anyone running a Linux distribution older than
Ubuntu 24.04.

Binaries for linux-x86_64, macos-arm64 and windows-x86_64 are attached, each
as the node, `truenorth-cli` and the miner, and separately as the GUI, with
`SHA256SUMS` and `SHA256SUMS.asc`.

## GUI

This release is the first with the GUI as release binaries: one archive per
platform, `truenorth-<tag>-<platform>-gui`. The GUI runs its own node and
wallet, so it does not need a separate `truenorthd`. The binaries are not
signed with an Apple or Microsoft certificate; README.md says how to open them
on macOS and Windows after checking them against `SHA256SUMS`. The macOS GUI
needs macOS 13 or later. The Linux GUI needs glibc 2.35 or later and an X11 or
XWayland session, and links Qt statically, so no Qt packages are needed.

The GUI identity, wording, icons, Windows installer and the P2QRH receive
default are by Ironfist-2000.

- **Settings moved to TrueNorth's own location** (`bde44d5`). The GUI kept
  its settings under Bitcoin Core's name, `Bitcoin/Bitcoin-Qt`, so on a
  machine that also runs Bitcoin Core the two shared one settings store. They
  now live under `TrueNorth/TrueNorth-Qt`. The first time the new GUI starts,
  it shows the first-run dialog again. Choose the same data directory as
  before and the node and wallets come back as they were; GUI preferences
  stored with the old settings, such as display options, start from their
  defaults.
- **TrueNorth wording** (`503e99c`, `dd0396f`). The GUI refers to TrueNorth
  addresses, the TrueNorth network and NORTH where it said Bitcoin and
  bitcoins, and the first-run dialog describes TrueNorth's block chain, which
  starts in 2026. The prune setting no longer estimates days of backups from
  Bitcoin's block size. The GUI's single-instance name changed, so a Bitcoin
  Core GUI running on the same machine no longer receives TrueNorth's payment
  links.
- **NORTH units** (`03deae9`). The display units are NORTH (the default),
  mNORTH, µNORTH and mie, in place of Bitcoin's BTC, mBTC, µBTC and satoshi.
  A saved unit choice carries over to its counterpart.
- **`truenorth:` payment links** (`69825c5`). Payment requests and QR codes
  use `truenorth:` links, and the GUI opens them, following
  `doc/payment-uri.md`: amounts are in NORTH with at most 8 decimals, and a
  link with a malformed amount, a repeated parameter or an unknown required
  parameter is refused rather than guessed at. A `bitcoin:` link is refused
  with a message saying it is for Bitcoin.
- **P2QRH is the default in the receive dialog** (`67f8a1b`, `16fad3d`). The
  dialog's address-type list did not include P2QRH, the wallet's default
  type, so it fell back to its first entry and handed out legacy addresses.
  P2QRH is now listed first and selected, for wallets that have a P2QRH
  descriptor; external-signer and imported watch-only wallets without one
  keep the other types. The address-field examples are TrueNorth addresses
  with a deliberately invalid checksum.
- **The status bar counts blocks** (`c5543dd`). While the node downloads
  blocks, the status bar reads "Syncing Blocks (N of M)…" instead of
  "Synchronizing with network…". The progress bar beside it carries its own
  text, but the macOS style does not draw it, so on macOS nothing said how far
  the download had come.
- **English only for now** (`05e5139`). The bundled translations carried
  Bitcoin Core's strings, so they are no longer compiled or shipped. They come
  back once they are translated for TrueNorth.
- **TrueNorth icons and Windows installer** (`aacc25c`, `edb5d73`,
  `1fed866`). The application, testnet and signet icons and the installer
  images use the TrueNorth maple leaf. The Windows installer installs to
  `Program Files\TrueNorth`, ships `truenorth.conf`, and registers itself for
  `truenorth:` links. It no longer registers for `bitcoin:` links or removes
  that registration on uninstall, which could break an installed Bitcoin
  Core.
- **Manual page** (`1fed866`). `truenorth-qt(1)` is new, so installing the
  GUI with manual pages enabled no longer fails.
- **Building on macOS** (`664f3c7`, `2c1b674`). Command Line Tools 15.1 or
  later are required, `depends/README.md` explains why the depends build
  needs Homebrew's `gmake`, and the depends Qt builds with Xcode 26's clang.

### The first start

A new node checks the proof of work of every block header with RandomX, and
during the first sync it checks each header twice, once to confirm the chain
has enough work and once as it stores it. On a single core that takes between
about 20 minutes and an hour before the first block downloads, and the status
bar shows "Pre-syncing Headers" and then "Syncing Headers" with a percentage
meanwhile. Through Tor, finding the first peers can add several minutes.
Later starts take seconds.

### Port mapping

As in Bitcoin Core, the GUI and `truenorthd` ask the router to forward the
P2P port, 9555, using PCP or NAT-PMP, so that other nodes can connect to
yours. Reachable nodes are what new nodes sync from, so this helps the
network. It also means your IP address is visible to the network as a
TrueNorth node. To turn it off, untick Settings → Options → Network → "Map
port using PCP or NAT-PMP", or set `natpmp=0` in `truenorth.conf`. Running
through Tor with `-proxy` turns it off automatically. The GUI connects directly
unless a proxy is set, and to run it through Tor you set
`proxy=127.0.0.1:9050` (plus `listen=0`) in `truenorth.conf` or in Options →
Network.

## Linux binaries run on older systems

`9419efd`, `f456101`. The Linux archive is built from `depends` in an Ubuntu
22.04 environment, with libevent, SQLite, libnuma and libstdc++ linked in. It
runs on any x86-64 Linux with glibc 2.35 or newer (Ubuntu 22.04, Debian 12
and later) with nothing else installed; until now it needed glibc 2.38 and the
libevent, libnuma and SQLite packages. NUMA support is unchanged. The release
workflow now fails if a Linux binary needs a newer glibc or a library outside
the base system.

## Sync progress

- **The progress estimate has data** (`76878cc`). The data the node uses to
  estimate sync progress was all zeros, which made the estimate 100% at every
  height: `verificationprogress` read 1 during the whole initial sync, and
  the GUI showed 100% and a full progress bar from the first block. It now
  comes from `getchaintxstats` on two synced nodes, and a fresh node starts
  near 0.
- **The peer list no longer blocks during a headers sync** (`165f0b6`). The
  node held a per-peer lock while it hashed each batch of headers, which takes
  tens of seconds for a full batch of 2,000. `getpeerinfo` waits on the same
  lock, so it could take that long to answer during a fresh node's headers
  sync, and the GUI froze whenever its peer list refreshed, which it does
  every second while the console window is open. The lock is now released
  before hashing.

## P2QRH documentation

- `doc/p2qrh.md` now describes witness version 2 as it is: a key-path spend
  with scheme id `0x01` and nothing else. A soft fork can only tighten the
  rules, so v2 cannot gain script paths or new signature schemes without a
  hard fork. Those are planned for a new output type, witness version 3,
  activated by soft fork; v2 outputs stay valid and spendable (`04a294b`).
  `doc/design/p2qrh-upgrade-path.md` records the options considered.
- `doc/p2qrh-v3.md` is a draft specification for witness version 3, with
  script paths and Taproot-style upgrade hooks (`e586085`, `2b5ba74`).
  Activation is not scheduled, and nothing in this release implements it.

## Checkpoints

Mainnet adds checkpoints at heights 30,000 and 35,000 (`d2d21e4`),
alongside 5,000, 10,000, 15,000, 20,000 and 25,000. Minimum chain work and
assumevalid move to block 35,000. The values were read from independently
synced nodes, which agreed. The current chain matches every checkpoint, so
upgrading does not change which chain any node follows. Before the tag, a
fresh node built from this release synced mainnet headers from genesis on one
core with three onion peers in 47 minutes, in a single headers sync.

## Breaking changes

- **GUI settings location.** Settings saved by a GUI built from source before
  this release are not read; the first-run dialog appears again, as described
  above.
- **`bitcoin:` links** are refused by the GUI.

Wallets, the P2P protocol, the on-disk format and the consensus rules are
unchanged from v30.5.5, apart from the new checkpoints.

## Verification

Verify both the checksums and the signature before running anything:

```bash
sha256sum --ignore-missing -c SHA256SUMS
gpg --verify SHA256SUMS.asc SHA256SUMS
```

On macOS, `shasum -a 256 --ignore-missing -c SHA256SUMS` replaces the first
line.

The release key's primary fingerprint is

    3F0BAE04 5861 5427 B8CA 935E 3E24 2DF5 E447 8AE5

and the public key is in the repository at `contrib/keys/septentrion-dev.asc`.
Verification tools report the **signing subkey**, not the primary fingerprint
above; check the primary with `gpg --fingerprint` after importing.
