# TrueNorth Core

TrueNorth is a Canadian, CPU-mined fork of Bitcoin Core. Proof of work is **RandomNorth**, a
RandomX variant with a custom Argon2 salt and per-epoch seed-key rotation, so stock
xmrig hashpower cannot be aimed at the chain. Blocks target two minutes with
**LWMA-1** per-block retargeting, the subsidy floors at 8 NORTH instead of
terminating (tail emission), and **P2QRH** quantum-resistant addresses (`north1z...`)
are the wallet default. Ticker NORTH, SLIP-44 coin type 1867.

**Status**: Mainnet is live since **2026-10-12 00:00:00 UTC**. Mainnet genesis is
`470c8b8ae824c06575cfae0851282c495b861829211194842590dc6a2c829981`; see
[Mainnet](#mainnet) below. Public testnet4 is live and open to anyone, see
[`doc/testnet.md`](doc/testnet.md) to join.

---

## What's different from Bitcoin Core?

| | Bitcoin Core | TrueNorth |
|---|---|---|
| **Proof of work** | SHA256d | RandomX ("RandomNorth"), light-mode, with per-epoch seed-key rotation (every 2048 blocks) |
| **Difficulty adjustment** | 2016-block retarget | LWMA-1, retargets every block over a 90-block window |
| **Block time** | 10 minutes | 2 minutes |
| **Subsidy** | Halves every 210,000 blocks, dies at zero | Halves every 1,051,200 blocks, floors at 8 NORTH (tail emission, perpetual security budget) |
| **Initial reward** | 50 BTC | 512 NORTH |
| **Tickers** | BTC | NORTH (mainnet) / tNORTH (testnet) |
| **Default address type** | P2WPKH (bech32) | **P2QRH** (bech32m, witness v2, quantum-resistant hash commitment) |
| **Mainnet bech32 HRP** | `bc1...` | `north1z...` (P2QRH default) |
| **Testnet bech32 HRP** | `tb1...` (testnet4) | `tnorth41z...` (testnet4, P2QRH default) |
| **Mainnet P2P / RPC port** | 8333 / 8332 | 9555 / 9554 |
| **Testnet4 P2P / RPC port** | 48333 / 48332 | 49555 / 49554 |
| **Magic bytes (mainnet)** | `f9 be b4 d9` | `fa c4 b8 d2` |
| **Magic bytes (testnet4)** | `1c 16 3f 28` | `fa c4 b8 d4` |

A TrueNorth node and a Bitcoin node will refuse to peer with each other. The magic bytes, ports, address prefixes, and genesis block are all distinct.

---

## Pre-built binaries

Tagged releases produce binaries on GitHub Releases. See https://github.com/truenorth-project/truenorth/releases. Each release ships the node, `truenorth-cli` and the miner:

- `truenorth-<tag>-linux-x86_64.tar.gz` — Linux x86_64, glibc 2.35 or newer (Ubuntu 22.04, Debian 12 and later); nothing else to install
- `truenorth-<tag>-macos-arm64.tar.gz` — macOS Apple Silicon
- `truenorth-<tag>-windows-x86_64.zip` — Windows x86_64, cross-compiled from Linux with mingw-w64

and, from v30.5.6, the graphical wallet, `truenorth-qt`, which runs its own node:

- `truenorth-<tag>-linux-x86_64-gui.tar.gz` — Linux x86_64, glibc 2.35 or
  newer; needs an X11 or XWayland session
- `truenorth-<tag>-macos-arm64-gui.zip` — `TrueNorth-Qt.app`, macOS 13 or later
- `truenorth-<tag>-windows-x86_64-gui.zip` — `truenorth-qt.exe`

Every archive ships with a matching `.sha256` — verify before running:

```bash
sha256sum -c truenorth-<tag>-linux-x86_64.tar.gz.sha256
```

From v30.4.1 onward each release also carries a `SHA256SUMS` covering every
archive, with a detached signature `SHA256SUMS.asc` made with the release key.
The key is in this repository at
[`contrib/keys/septentrion-dev.asc`](contrib/keys/septentrion-dev.asc):

```bash
gpg --import contrib/keys/septentrion-dev.asc
gpg --verify SHA256SUMS.asc SHA256SUMS
sha256sum -c SHA256SUMS
```

Release key fingerprint:

```
3F0BAE0458615427B8CA935E3E242DF5E4478AE5
```

Signing is done by a subkey, so GPG reports two different fingerprints:

```
primary (identity, certification only)   3F0BAE0458615427B8CA935E3E242DF5E4478AE5
signing subkey (what signs releases)     895B7591E9701E99D87D58A9B932A2FBD92C626D
```

`gpg --verify` opens with `Signature made … using EDDSA key 895B…626D`. That
is the subkey and it will not match the fingerprint above — expected, not a
problem. It then prints `Good signature`, a warning that the key is not
certified with a trusted signature (which only means you have not told GPG you
trust it), and finally both fingerprints, labelled `Primary key fingerprint`
and `Subkey fingerprint`. Compare the primary against the value above.

`git verify-tag` and `git log --show-signature` report only the subkey, so
`895B7591E9701E99D87D58A9B932A2FBD92C626D` is the value to expect there.

Check the primary fingerprint against a source other than this file before
trusting it — anyone who can alter the repository can alter both the key and
the fingerprint printed next to it.


The binaries are built by GitHub Actions from the tagged source rather than on
a maintainer's machine, and each archive also carries a build provenance
attestation tying it to the workflow run and commit that produced it. The
builds are not reproducible yet, so neither the signature nor the attestation
lets you confirm the source compiles to these exact bytes.

Each package unpacks to a directory containing `bin/truenorthd`, `bin/truenorth-cli`, `bin/truenorth-miner` (or their `.exe` counterparts on Windows), a `doc/` directory with tester-relevant documentation, this `README.md`, and `COPYING`. The GUI packages hold `truenorth-qt` (`bin/truenorth-qt` on Linux), `README.md` and `COPYING`.

### Opening the GUI on macOS and Windows

The binaries are not signed with an Apple or Microsoft certificate, so both
systems warn the first time. Verify the archive against SHA256SUMS first;
that check is what the warning cannot do for you.

- **macOS:** unzip the archive and move `TrueNorth-Qt.app` to Applications.
  On macOS 13 and 14, Control-click (or right-click) TrueNorth-Qt in Finder,
  choose **Open** from the menu, then **Open** again in the warning. On
  macOS 15 or later, double-click it, and when it is blocked go to System
  Settings → Privacy & Security and choose **Open Anyway**. Either way, macOS
  remembers the choice and later starts open normally.
- **Windows:** SmartScreen shows "Windows protected your PC". Choose
  **More info**, then **Run anyway**.

The first start takes a while: the node checks every block header with
RandomX before it downloads the first block, which takes between about 20
minutes and an hour on one core. Later starts take seconds.

**Other platforms** (Intel Macs, Linux ARM64, FreeBSD, etc.) are not currently pre-built — build from source (below).

## Build from source

If you want to build yourself instead of using a pre-built binary:

Dependencies (Ubuntu / Debian):

```bash
sudo apt-get install build-essential cmake pkg-config \
                     libboost-dev libevent-dev libsqlite3-dev \
                     ccache
```

Build:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j --target truenorthd truenorth-cli truenorth-miner
```

This produces three binaries:

- `build/bin/truenorthd`: the full TrueNorth node.
- `build/bin/truenorth-cli`: RPC client for talking to a running node.
- `build/bin/truenorth-miner`: standalone solo CPU miner. Talks to `truenorthd` via RPC, hashes with the same RandomX library the node uses.

Building on macOS works too. Replace the apt line with `brew install cmake boost libevent sqlite ccache llvm` and configure with the homebrew LLVM toolchain. See [`doc/build-osx.md`](doc/build-osx.md).

Windows binaries are **cross-compiled from Linux** via mingw-w64 (see the `depends/` system and [`doc/build-windows.md`](doc/build-windows.md)). Native Windows builds are not currently supported — for a Windows build environment, use WSL2 with the Linux instructions above.

---

## Running a node

### Testnet4

The TrueNorth testnet supports both clearnet and Tor hidden-service peering. See [`doc/testnet.md`](doc/testnet.md) for seed addresses, sample tester configs (clearnet-first, Tor-first, or dual-stack), and bootstrap steps.

A bare-minimum startup once the conf is in place:

```bash
./build/bin/truenorthd -testnet4 -daemon
./build/bin/truenorth-cli -testnet4 -rpcwait getblockchaininfo
```

On Windows (from an unpacked release archive, using Command Prompt or PowerShell):

```
bin\truenorthd.exe -testnet4 -daemon
bin\truenorth-cli.exe -testnet4 -rpcwait getblockchaininfo
```

Default ports: P2P **49555**, RPC **49554**. Both bound to `127.0.0.1` by default; pass `-rpcallowip=` or set `rpcauth` if you need remote RPC.

Address example:

```bash
./build/bin/truenorth-cli -testnet4 getnewaddress
# -> tnorth41z...   (P2QRH by default; pass -addresstype=bech32 for P2WPKH)
```

### Mainnet

**Target launch: 2026-10-12.** Network parameters are finalized in
`src/kernel/chainparams.cpp` (P2P port 9555, RPC port 9554, address
prefixes: `T…` P2PKH / `T…` P2SH / `north1…` bech32 / `north1z…` P2QRH
default, `Tpub…`/`Tprv…` BIP32 extended keys). Public testnet4 has been
running since 2026-08 with multiple independent miners as the shakedown
before mainnet.

The date is a **target, not a commitment**. If a launch blocker
surfaces (consensus bug, coordination issue, network readiness) the
ceremony will slip and a revised date will be announced. Watch
`#truenorth` on OFTC IRC and this repository's tagged releases for
the final go/no-go.

Don't run anyone's "mainnet" binary that you can't trace back to this
repository's tagged releases.

### Regtest (local development)

```bash
./build/bin/truenorthd -regtest -daemon
./build/bin/truenorth-cli -regtest generatetoaddress 1 $(./build/bin/truenorth-cli -regtest getnewaddress)
```

Used by the regression scripts under [`test/truenorth/`](test/truenorth/).

---

## Mining

### Solo mining with truenorth-miner

```bash
./build/bin/truenorth-miner \
    -chain=test -datadir=<path-to-truenorthd-datadir> \
    -address=<your-tnorth1-address> \
    -threads=<N>
```

`-datadir` is required — the miner reads the RPC cookie file at
`<datadir>/<chain-subdir>/.cookie` for auth. For a remote node, use
`-rpcuser=<user> -rpcpassword=<pass>` explicitly instead (and
`-rpchost=<host> -rpcport=<port>` to point at it).

The miner talks HTTP JSON-RPC to `truenorthd` directly via libevent —
no `truenorth-cli` subprocess. If you have systemd units still passing
`-cli=<path>`, that flag now emits a deprecation warning and is
ignored; remove it at your convenience.

`-threads=N` distributes nonce-grinding across N worker threads, each holding its own RandomX VM. Hashing is lock-free on the hot path; per-thread rate holds within about 5% across 1-4 threads.

**Mode selection** (`-mode=auto|light|fast`, default `auto`):

- **light** — ~256 MiB RandomX cache only. Small footprint, ~5-30 H/s per core.
  Right choice for a Raspberry Pi or a low-RAM VM.
- **fast** — ~2 GiB dataset built at startup (~5-10 s). 5-10× throughput per
  thread. One dataset rebuild per seed-key rotation (~every 2.84 days).
- **auto** (default) — probes available memory and picks `fast` when at least
  2560 MiB is free, else `light`. Fails safe to `light` on unsupported
  platforms.

The node binary (`truenorthd`) always runs in light mode; only `truenorth-miner`
selects a mode. Full nodes keep the small memory footprint.

**Hash-rate sanity check** (no node required):

```bash
./build/bin/truenorth-miner -benchmark=1 -threads=$(nproc) -budgetseconds=10
```

Sample output on an Apple Silicon laptop:

| Threads | Light (aggr H/s) | Light per-thread | Fast (aggr H/s) | Fast per-thread | Speedup |
|---|---|---|---|---|---|
| 1 | 56 | 56 | 583 | 583 | 10.4× |
| 4 | 208 | 52 | 2237 | 559 | 10.8× |
| 8 | 321 | 40 (E-cores past 4 P-cores) | 2541 | 318 | 7.9× |

### Performance tuning: huge pages and NUMA

RandomX benefits substantially from two OS-level configurations. Both
are opt-in but recommended for serious mining rigs.

**Huge pages** (`-largepages=auto|on|off`, default `auto`) — RandomX's
~2 GiB fast-mode dataset fits in ~1024 huge pages (2 MiB each), which
sit comfortably in the CPU's TLB and avoid a page-walk on every dataset
lookup. Measured improvement: **~10-20% hashrate** in fast mode.

Linux setup (once per boot; persist across boot via `/etc/sysctl.d/`):

```bash
# Reserve 1250 huge pages of 2 MiB each (~2.5 GiB, covers dataset + cache
# + headroom for one active seed epoch).
sudo sysctl -w vm.nr_hugepages=1250
```

Verify:

```bash
grep HugePages /proc/meminfo
# HugePages_Total: 1250
# HugePages_Free:  1250   (before the miner runs)
```

Windows setup: enable "Lock pages in memory" (SeLockMemoryPrivilege) via
`gpedit.msc` → Local Computer Policy → Windows Settings → Security
Settings → Local Policies → User Rights Assignment. Add the user that
runs `truenorth-miner.exe`. Requires a re-login to take effect.

The miner's startup log shows `largepages=auto|on|off` and each Cache
constructor logs a fallback message if huge pages were requested but
unavailable — check the log to confirm the mode you expected is in
effect.

**NUMA thread pinning** (`-numa=auto|on|off`, default `auto`) — on
multi-socket systems (dual-Xeon, dual-EPYC), memory on the "wrong"
socket is 2-3× slower to access. NUMA-aware operation allocates one
cache + dataset per socket and pins worker threads to their local
socket. Measured improvement on dual-socket Xeon: **~20-40% hashrate**.

Linux setup: install libnuma (`libnuma-dev` on Debian/Ubuntu,
`numactl-devel` on RHEL/Fedora) BEFORE CONFIGURING, not merely before
compiling. CMake caches the library lookup in `CMakeCache.txt`, so
installing libnuma after a configure step and rebuilding still produces
no-op stubs. If you have already configured, delete the build directory
and configure again. Without libnuma at configure time, NUMA support
compiles as no-op stubs and `-numa=on` logs a warning.

No manual configuration otherwise — the miner detects topology at
startup, distributes worker threads across nodes round-robin, and pins
each thread to its assigned node before allocating memory. Single-
socket systems automatically skip NUMA logic.

Memory cost on dual-socket fast mode: ~2× the single-node footprint
(one dataset per node), i.e. ~5 GiB total. Check `free -h` before
enabling on a memory-constrained box.

The miner's startup log shows `numa=auto(active=yes,nodes=2)` or
similar — `active=yes` means per-node caches are in use;
`active=no` means the topology or configuration disabled it.

### Other miners

The protocol is RandomX-based, so any miner that supports RandomX with a custom seed-key derivation could be adapted. There's no stratum pool yet; that's external infrastructure not part of this repo. See [`doc/mining-policy.md`](doc/mining-policy.md) for the project's stance on pool topology (short version: solo and P2Pool preferred, centralized pools welcome but with eyes open on the tradeoffs).

---

## Quantum resistance

TrueNorth ships mainnet with **P2QRH (Pay-to-Quantum-Resistant-Hash) as the default wallet address type**. The on-chain scriptPubKey commits to a 32-byte SHA256 hash of `(scheme_id, pubkey, script_root)` rather than the pubkey itself.

- **Coins-at-rest are quantum-safe.** A cryptographically-relevant quantum computer cannot recover the pubkey from an unspent P2QRH output — the hash commitment stands between the attacker and the pubkey.
- **Signature scheme is not pre-committed in the commitment format.** Launch uses secp256k1 Schnorr under the commitment (same signature crypto as Taproot, hidden behind the hash). Post-quantum schemes — ML-DSA, Falcon, SLH-DSA — have reserved `scheme_id` bytes and fit the same 32-byte commitment.
- **Upgrades come in a new output type.** Today's P2QRH addresses (`north1z…` on mainnet, `tnorth41z…` on testnet4, `rnorth1z…` on regtest, witness version 2) accept only Schnorr key-path spends, permanently. Script paths and post-quantum schemes are planned for witness version 3, activated by soft fork; existing outputs are not disturbed, and coins move to the new type with an ordinary transaction. See [Upgrade path](doc/p2qrh.md#upgrade-path).

Bitcoin will eventually need a PQ transition and will spend years debating one because of its legacy pubkey-exposing outputs. TrueNorth launches with none of that debt: no historical P2QRH outputs to preserve, no legacy commitment format to grandfather. See [`doc/p2qrh.md`](doc/p2qrh.md) for the full protocol spec — output format, scheme registry, sighash, activation, and rationale for every design decision.

Opt out for a specific address if you need P2WPKH for interop with older tooling: `getnewaddress "" bech32`.

---

## Community

TrueNorth has **no official** Twitter or X account, Facebook group, Discord, Telegram,
Matrix room or YouTube channel, and exactly one website: <https://truenorth-project.github.io/>.
Anything claiming otherwise is not connected to this project. There has been no presale, no ICO, no airdrop and no founder allocation, and
the protocol takes no dev fee: the coinbase carries a single output paying whoever mined
the block, and consensus caps only the amount, never the recipient. The genesis reward is
an `OP_RETURN` and is unspendable by anyone. The subsidy schedule is the only way coins
come into existence.

TrueNorth is a popular name and part of the project's Canadian identity. It is also used
by unrelated schemes, including automated crypto-trading platforms and crypto trading
sites. None of them has any connection to this project. TrueNorth runs no trading
platform, takes no deposits, manages no accounts and promises no returns. If anything
using this name asks you to send it money or coins, it is not this project. This project
stands for something anyone can check: open source, signed releases, no dev fee, and
nothing to deposit.

Pools and third-party miner binaries set their own fees, which are theirs and not the
protocol's. Check what a pool takes, and what binary it asks you to run, before pointing
hashrate at it.

Nobody involved in the project will message you first, ask for a seed phrase, ask you to
validate a wallet, or offer to send coins. Download binaries from the
[releases page](https://github.com/truenorth-project/truenorth/releases) and nowhere else,
then verify the signature as described under [Pre-built binaries](#pre-built-binaries).

Who maintains the project, and what each maintainer can do, is in
[`MAINTAINERS.md`](MAINTAINERS.md).

The project communicates in these places and nowhere else:

- **Website** — <https://truenorth-project.github.io/>
- **This repository** — source, releases, issues and discussions
- **IRC** on OFTC — `#truenorth` and `#truenorth-dev`
- **Nostr** — `npub1w2kxm7jq9ynqnr0p93j5casz88pxz56jhp9zadl53f4cl59ye8tqejqyw5`

Real-time discussion happens on the OFTC IRC network:

- **`#truenorth`** — general discussion, operator questions, new-node onboarding
- **`#truenorth-dev`** — developer coordination, release cuts, bug triage

Connect via:

- **IRC over Tor** (recommended): OFTC's onion service at `ircs://oftcnet6xg6roj6d7id4y4cu6dchysacqj2ldgea73qzdagufflqxrid.onion:6697`
- **IRC over clearnet** with SSL: `ircs://irc.oftc.net:6697`

OFTC allows nick registration over Tor without prior clearnet connection (unlike some other networks). Register with NickServ (`/msg NickServ REGISTER <password> <email>`) if you want a persistent identity; anonymous participation via a random nick is fine too. See [oftc.net/UsingTor](https://www.oftc.net/UsingTor/) for Tor-specific connection guidance.

Bug reports and feature discussion also go through [GitHub Issues](https://github.com/truenorth-project/truenorth/issues). Do not report a security problem there, or in IRC. See [`SECURITY.md`](SECURITY.md), which routes vulnerability reports to GitHub private vulnerability reporting or to email.

### Community resources

Run independently by community members, not by the project. They're listed
because they're useful; the project doesn't operate them and can't vouch for their
uptime or their numbers. Check anything that matters against your own node.

- **Block explorer:** <https://tnexplore.com> ([source](https://gitlab.com/ironfist-2000/truenorth-explorer)),
  with a JSON API documented at <https://tnexplore.com/api/v1/docs>
- **Community site:** <https://www.tncoin.xyz>, with a mining guide, live network
  numbers and a pool comparison
- **Subreddit:** <https://www.reddit.com/r/TrueNorthCoin/>

---

## Documentation

| File | What |
|---|---|
| [`doc/p2qrh.md`](doc/p2qrh.md) | P2QRH (witness v2) quantum-resistant output type: spec, scheme registry, activation |
| [`doc/testnet.md`](doc/testnet.md) | Testnet4 bootstrap: seed `.onion`, sample config |
| [`doc/windows-testnet.md`](doc/windows-testnet.md) | Windows-specific testnet4 setup: Tor Expert Bundle, PowerShell paths, unattended idle-priority mining |
| [`doc/mining-policy.md`](doc/mining-policy.md) | Project stance on mining topology: solo + P2Pool preferred, centralized pools not restricted, 33% single-pool norm |
| [`doc/exchange-listing-guidance.md`](doc/exchange-listing-guidance.md) | Deposit confirmation depth for exchange operators considering NORTH; safety guide for users evaluating listing claims |
| [`doc/reorg-economics.md`](doc/reorg-economics.md) | Cost arithmetic behind the deposit-depth recommendation; how to size a deposit cap from measured hashrate |
| [`doc/notarization-design.md`](doc/notarization-design.md) | Design space for notarizing TrueNorth block hashes into Bitcoin (planned but not implemented; TRUENORTH_SPEC §9) |
| [`doc/public-seed-setup.md`](doc/public-seed-setup.md) | Operator guide for running a public dual-stack (clearnet + Tor onion) seed node |
| [`test/truenorth/`](test/truenorth/) | End-to-end regression scripts (sync, multitx, seed rotation, reorg, IBD, QRH) |
| [`doc/`](doc/) | Inherited Bitcoin Core docs. Build instructions per platform live here; consensus and RPC reference notes also apply largely unchanged |

---

## License

MIT. See [`COPYING`](COPYING). RandomX is vendored under [`src/randomx/`](src/randomx/) and licensed under the original tevador/RandomX terms (also MIT-compatible).

---

## Why does this exist?

Bitcoin's architecture isn't the only way. Block time, PoW algorithm, subsidy schedule: all of those were design choices. TrueNorth makes a few different ones and keeps the rest of the Bitcoin protocol intact. The aim:

- **CPU-mineable**: anyone with a laptop should be able to participate.
- **ASIC-resistant**: RandomX is intentionally hostile to specialized hardware.
- **Perpetual security**: tail emission keeps miners paid past the last halving.
- **Faster confirmations**: 2-minute blocks for usability without sacrificing security relative to other small PoW coins.
- **Quantum-resistant by default**: P2QRH addresses commit to a hash of the pubkey, not the pubkey itself; post-quantum signature schemes are planned for a new output type, added by soft fork without disturbing existing UTXOs.
- **Canadian**: A cryptocurrency for all of Canada.

Not a meme launch. No presale. No premined treasury. Just a CPU-mineable coin with Bitcoin-style monetary policy plus tail emission.
