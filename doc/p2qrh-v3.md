# P2QRH v3: script paths and upgradable signature schemes

**Status:** Draft for review. Not active on any network.
**Requirements:** [`doc/design/p2qrh-upgrade-path.md`](design/p2qrh-upgrade-path.md)
**Base output type:** [`doc/p2qrh.md`](p2qrh.md) (witness v2)

## Summary

Witness version 3 is a second P2QRH output type. Like v2, its 32-byte program
is a hash commitment to a signature scheme, a public key and a script tree, so
no public key appears on chain until the output is spent. Unlike v2, it can be
spent two ways:

- **Key path:** one signature from the committed key.
- **Script path:** a script from the committed tree, executed as tapscript
  (BIP-342), with a Merkle proof that it belongs to the tree (BIP-341). A
  script-path spend reveals only a hash of the committed key, never the key.

And it can be extended without a hard fork. Eight `scheme_id` values and seven
leaf versions are kept for upgrades. A spend through one of them succeeds once
the commitment and, for a script path, the Merkle proof check out, the way
Taproot treats unknown leaf versions. Both are committed in the output, so
only its owner can choose them. Consensus can then give each of them a meaning
later by soft fork, and policy refuses them until it does. Every other
inactive `scheme_id` and every other leaf version fails, so that an output
committed to a wrong value by mistake is locked, and is not open to whoever
knows its opening.

v2 is unchanged and stays valid permanently.

Throughout, "BIP-341" and "BIP-342" mean the Taproot and tapscript rules as
TrueNorth Core already implements them for witness v1.

## Output format

```
scriptPubKey: OP_3 <32-byte commitment>
```

A witness v3 program of any length other than 32 bytes, or one wrapped in
P2SH, is not P2QRH v3. It stays an unencumbered upgradable witness program: consensus accepts any spend
of it and policy refuses one, as BIP-141 and v2 already do.

## Address encoding

Bech32m (BIP-350), witness version 3, so the character after the separator is
`r`:

| Chain    | HRP       | Form          | Length |
|----------|-----------|---------------|--------|
| Mainnet  | `north`   | `north1r…`    | 65     |
| Testnet  | `tnorth`  | `tnorth1r…`   | 66     |
| Testnet4 | `tnorth4` | `tnorth41r…`  | 67     |
| Signet   | `snorth`  | `snorth1r…`   | 66     |
| Regtest  | `rnorth`  | `rnorth1r…`   | 66     |

Today's nodes and wallets already decode these as valid destinations (BIP-350
treats unknown witness versions that way), and creating such an output is
standard. See [No mainnet use before activation](#no-mainnet-use-before-activation).

Wallets should show both v2 and v3 as "P2QRH"; where the difference matters
(for example in coin control), "P2QRH v3".

## Commitment

```
key_hash   = TaggedHash("TrueNorth/QRH/v3/Key", pubkey)
commitment = TaggedHash("TrueNorth/QRH/v3", scheme_id || script_root || key_hash)
```

- `TaggedHash(tag, m) = SHA256(SHA256(tag) || SHA256(tag) || m)`, as defined in
  BIP-340.
- `scheme_id`: 1 byte, from the [scheme registry](#scheme-registry).
- `script_root`: 32 bytes, the root of the script tree. An output with no
  script tree commits to a value derived from its key instead
  ([No-tree outputs](#no-tree-outputs)).
- `pubkey`: the scheme's public key encoding, of any length. For
  `scheme_id=0x01` it is a 32-byte BIP-340 x-only key.
- `key_hash`: 32 bytes.

The commitment is made over a hash of the key, not the key (decided
2026-12-11), so that a script-path spend can open it without publishing the
key:

- A spend through a script leaves the key path closed to anyone who only saw
  that spend. That matters most for a post-quantum leaf: if the opening
  carried the key, such a spend would expose the elliptic-curve key while the
  transaction waits for confirmation, and for as long as the address holds
  other coins.
- A script-path opening is 66 bytes under every scheme, including schemes
  whose keys are kilobytes long.

Every committed field has a fixed size, so the encoding is unambiguous.

The tag differs from v2's `"TrueNorth/QRH/v1"` and the construction differs too
(tagged hash, field order), so a v2 and a v3 commitment can never be the same
value, and knowing one tells nothing about the other.

## Witness format

The top element of every v3 witness, after removing an optional annex, is the
**opening**:

```
opening = scheme_id (1 byte) || spend_type (1 byte) || script_root (32 bytes) || key_data (rest)
```

`key_data` is the 32-byte `key_hash` when `spend_type = 0x01` (script path),
and `pubkey` for every other `spend_type`.

The opening is at least 34 bytes, and exactly 66 on the script path. It
carries everything needed to recompute the commitment, in a layout fixed for
every present and future scheme and spend type. `spend_type` is not part of
the commitment: the spender chooses it, and so can anyone who has seen the
opening. That is why an unknown `spend_type` is invalid rather than a hook
(step 5). It does decide how `key_data` is read, so an opening made for one
path does not open the commitment on the other: a key read as a key hash, or
a key hash read as a key, gives a different commitment. Someone who saw a
key-path opening can compute the script-path one, and still needs a script
from the tree, its proof and its inputs. Someone who saw a script-path opening
cannot compute the key-path one.

**Key path** (`spend_type = 0x00`), bottom to top:

```
[signature]
[opening]
```

**Script path** (`spend_type = 0x01`), bottom to top:

```
[script inputs …]
[script]
[control]          leaf_version (1 byte) || path (32·m bytes), 0 ≤ m ≤ 128
[opening]
```

`path` is the Merkle path from the script's leaf to `script_root`, each 32-byte
node as in BIP-341's control block. v3's control block has no internal key and
no parity bit: the opening stands for the key, and nothing is tweaked. Without the
parity bit, `leaf_version` is a full byte: the leaf hash takes all eight bits,
and a leaf under `0xc1` is not the leaf under `0xc0`. Tapscript is `0xc0`, the
leaf versions kept for upgrades are even (step 7.4), and every other value
fails, `0xc1` included. Even values are also all that TrueNorth Core's wallet
expresses: it builds trees with `TaprootBuilder`, which requires an even
value, the BIP-371 tree field of a PSBT refuses an odd one, and a v3 control
block is made from a BIP-341 one with the low bit cleared.

**Annex.** As in BIP-341 and v2: if the witness has at least two elements and
the top one starts with `0x50`, it is an annex, removed first and committed in
the signature hash. Because the opening's first byte is `scheme_id`,
`scheme_id=0x50` stays excluded from the registry, as in v2.

## Consensus validation

Applied to a witness v3 program of exactly 32 bytes, when v3 is active. Before
activation, and for programs of other lengths, any spend is valid at consensus.

1. Remove an annex, if present.
2. The witness must have at least one element. Take the top one as the opening.
   It must be at least 34 bytes. Read `scheme_id`, `spend_type`, `script_root`
   and `key_data` from it.
3. Determine `key_hash`. If `spend_type` is `0x01`, `key_data` must be exactly
   32 bytes and is `key_hash`. Otherwise `key_hash` is
   `TaggedHash("TrueNorth/QRH/v3/Key", key_data)`. Recompute the commitment
   from `scheme_id`, `script_root` and `key_hash`. It must equal the program.
4. If `scheme_id` is not an active scheme:
   1. It must be one of the values kept for upgrades, `0xa0` to `0xa7`.
   2. **Hook:** succeed.
5. `spend_type` must be `0x00` or `0x01`.
6. **Key path** (`spend_type = 0x00`):
   1. `key_data` is the public key and must have the scheme's key size. For
      `scheme_id=0x01` that is 32 bytes.
   2. Exactly one element must remain, the signature.
   3. The scheme verifies it. For `scheme_id=0x01` the signature must be a
      valid BIP-340 Schnorr signature over the BIP-341 key-path signature hash
      ([Sighash](#sighash)). Signature size and hash type rules are BIP-341's.
7. **Script path** (`spend_type = 0x01`):
   1. At least two elements must remain. Take the top one as the control
      block and the next as the script.
   2. The control block must be `1 + 32·m` bytes with `0 ≤ m ≤ 128`.
      `leaf_version` is its first byte.
   3. Compute the leaf hash `TaggedHash("TapLeaf", leaf_version ||
      compact_size(len(script)) || script)` and fold the path into it with
      `TapBranch` exactly as BIP-341 does. The result must equal
      `script_root`.
   4. If `leaf_version` is not `0xc0`:
      1. It must be one of the values kept for upgrades, the even values
         `0xc2` to `0xce`.
      2. **Hook:** succeed.
   5. Execute the script as tapscript (BIP-342) with the remaining elements as
      its initial stack, including BIP-342's `OP_SUCCESSx`, unknown public key
      types and validation weight budget. The budget is 50 plus the serialized
      size of the whole witness, opening and annex included.

Steps 2, 3, 4.1, 5, 7.1 to 7.3 and 7.4.1 can only fail. Steps 2 and 3 run
before every hook, and 7.1 to 7.3 before the leaf-version hook: nothing
succeeds without opening the output's own commitment, and for a script path
without proving the script is in its tree. Steps 6 and 7.5 fail or succeed on
the rules of an active scheme.

An output committed to a `scheme_id` that step 4.1 refuses can never be spent.
A leaf whose version step 7.4.1 refuses can never be spent either; the
output's other leaves and its key path are not affected. See
[Rationale](#rationale) for why these values fail and how the kept ones were
chosen.

Every hook fires only on a value the output committed to: `scheme_id` is in
the commitment, and `leaf_version` is in the leaf hash that the Merkle proof
ties to `script_root`. An opening becomes public as soon as its owner
broadcasts a spend, and stays public if the address is reused. A hook on
anything the spender alone chooses, such as `spend_type`, would let whoever
saw that opening spend the output, or any other output at the same address,
without a signature. Knowing an output's opening must never be enough to
spend it.

For an active scheme the script path does not depend on the scheme: the script
runs as tapscript, and the committed key is neither used nor revealed. Post-quantum signatures
inside scripts need a new leaf version or an `OP_SUCCESSx` opcode, not
`scheme_id`. Tapscript's unknown public key types cannot carry them: tapscript
keeps the 520-byte limit on every stack element, and every NIST post-quantum
signature is larger (2,420 bytes for ML-DSA-44, about 666 for Falcon-512,
7,856 for SLH-DSA-128s). A new leaf version defines its own limits, and a soft
fork that gives an `OP_SUCCESSx` opcode a meaning can lift the limit for the
scripts that contain it, which today succeed before the limit is checked.

### Script errors

New errors, in the style of v2's:

| Script error                | Meaning                                                     |
|-----------------------------|-------------------------------------------------------------|
| `QRH3_OPENING_SIZE`         | Opening shorter than 34 bytes, or a script-path opening that is not 66 bytes |
| `QRH3_SPEND_TYPE`           | `spend_type` other than `0x00` or `0x01` for an active scheme |
| `WITNESS_PROGRAM_MISMATCH`  | Commitment does not match the program                       |
| `QRH_SCHEME_UNKNOWN`        | `scheme_id` is neither active nor kept for upgrades         |
| `QRH3_KEYPATH_WITNESS_SIZE` | Key path: anything but exactly one element under the opening |
| `QRH_PUBKEY_SIZE`           | Key path: public key has the wrong size for its scheme      |
| `QRH3_SCRIPTPATH_WITNESS_SIZE` | Script path: fewer than two elements under the opening   |
| `TAPROOT_WRONG_CONTROL_SIZE`| Control block size is not `1 + 32·m`, `m ≤ 128`             |
| `QRH3_SCRIPT_ROOT_MISMATCH` | Merkle path does not lead to `script_root`                  |
| `QRH3_LEAF_VERSION`         | Leaf version is neither `0xc0` nor kept for upgrades        |

Signature and script execution errors are BIP-340/341/342's.

## Sighash

For `scheme_id=0x01`, key path and script path use BIP-341's signature message
unchanged:

- key path: `ext_flag = 0`;
- script path: `ext_flag = 1`, with BIP-342's extension (`tapleaf_hash`,
  `key_version = 0x00`, `codesep_pos`), where `tapleaf_hash` is the leaf hash
  computed in step 7.3.

The message commits to every spent output's scriptPubKey, so a signature for a
v3 input is bound to that output's commitment and through it to its
`scheme_id`, key and script tree. It cannot be reused for a v2 or Taproot
output with the same key, and the scheme cannot be swapped without changing the
output.

A later scheme defines its own signature message and binds its `scheme_id`
into it.

## Scheme registry

| scheme_id         | Scheme                       | v3 status at activation                  |
|-------------------|------------------------------|------------------------------------------|
| `0x01`            | secp256k1 Schnorr (BIP-340)  | **active**                               |
| `0xa0`–`0xa7`     | none assigned                | kept for schemes a soft fork adds: hooks |
| every other value | none                         | fails                                    |

A `scheme_id` kept for upgrades succeeds at consensus once its commitment
checks out (step 4) and is refused by policy. Activating a scheme later is a
soft fork: it gives the scheme one of these eight values and replaces
"succeed" with that scheme's rules, which are its key size, its key-path
signature check and its signature message. Its script path is tapscript, as
for every active scheme.

No post-quantum scheme has a number yet. Which scheme comes first is decided
when one is activated, and it takes the lowest free value. v2's registry
listed `0x02` to `0x04` for ML-DSA-44, Falcon-512 and SLH-DSA-128s; those
values were never valid in v2 and fail in v3. `0x00`, the annex tag `0x50` and
`0xff` are never assigned, as in v2.

## Key path or not

v3 keeps a key path (decided 2026-11-28), for these reasons:

- **Cost and privacy of the common case.** When every party agrees, a spend is
  one signature, and with MuSig2 a shared output spends like any single-key
  one. Without a key path, every spend reveals a script and a Merkle proof.
- **MuSig2 needs it.** n-of-n multisig works on v2 today through key
  aggregation; dropping the key path would make v3 worse than v2 for it.
- **No cost to quantum resistance.** The commitment hides the key until the
  output is spent by key path, and a script-path spend never reveals it
  ([Commitment](#commitment)). BIP-360 reaches the same end by having no key
  path at all; v3 keeps the key path and keeps the key out of script-path
  spends.
- **Script-only outputs remain possible.** Commit to a key nobody can sign
  for. For `scheme_id=0x01`, use BIP-341's provably unspendable point
  `H` (x-only `0x50929b74c1a04954b78b4b6035e97a5e078a5a0f28ec96d547bfee9ace803ac0`),
  or a key derived from it as BIP-341 suggests if the output should not reveal
  that it is script-only: a script-path spend shows the hash of the key, and
  the hash of `H` is as recognizable as `H`. That hash is
  `TaggedHash("TrueNorth/QRH/v3/Key", H)`, which is
  `0x644b94ec50032d29073fcde3f8743f782e7fee2ffd588a164b701514dc9cdb5c`. A
  script-path opening that carries this value shows that the output's key
  path cannot be used.

### No-tree outputs

Unlike Taproot, where a tweak hides the tree entirely, a v3 key-path spend
reveals `script_root`. If every output without a tree used `0x00…00`, as v2
does, each key-path spend would show whether the output had a tree. So a
wallet gives an output with no tree a root that looks like any other
(decided 2026-11-28):

```
script_root = TaggedHash("TrueNorth/QRH/v3/NoTree", chaincode || pubkey)
```

`chaincode` is the BIP-32 chain code produced with `pubkey` by its last
derivation step. Anyone holding the extended public key can compute the root,
a watch-only wallet included, so there is nothing new to back up; an observer
who sees only the spend cannot. It is a tagged hash of its own, so no script
can be proven against it.

That holds for the extended key, not for one key taken out of it. A private
key exported alone does not carry the chain code, so the root cannot be
recomputed from it: `qrh3(KEY)` with that key alone is the raw-key case
below and describes a different output. A single key of a no-tree output is
exported and imported with its root, as `rawqrh3(KEY,ROOT)` (see
[Wallet and descriptor support](#wallet-and-descriptor-support)). A tool
that sweeps one key needs the root as well, or it will not find the coins.

A key that no derivation step produced has no such chain code and uses
`0x00…00`, and so gains nothing: a raw public key, and a MuSig2 aggregate
that is not derived from. (BIP-328 gives an aggregate a chain code for
deriving from it, but that constant is public, so hashing it would hide
nothing.) An extended key used as it is uses its own chain code. Keys derived
from a MuSig2 aggregate have chain codes like any other derived key.
Consensus treats all of these alike,
since `script_root` is 32 bytes either way: this is a wallet rule. Co-signers
of a shared output check the root by recomputing it, as they check the rest
of the commitment, so no participant can hide a script tree.

## Standardness / mempool policy

Policy refuses, until a soft fork gives them a meaning:

- a v3 spend through an upgrade hook, that is with a `scheme_id` or a
  `leaf_version` kept for upgrades;
- any annex;
- v3 programs other than 32 bytes, as for every upgradable witness program;
- before activation, any v3 spend.

For `scheme_id=0x01`, policy also requires an opening of exactly 66 bytes
(1 + 1 + 32 + 32) on either path, and applies BIP-342's script-path policy limits (stack item
size and the rest) as for Taproot.

The mempool checks every v3 spend against the v3 rules on every chain, active
or not, as Bitcoin Core did for Taproot before its activation. A node that
relays non-standard transactions therefore still accepts only v3 spends that
are valid both with and without v3.

## Upgradability

For each rule, what a later soft fork can add on top of it. A rule that fails
on every unknown case closes that door; one that leaves unknown cases valid at
consensus and refused by policy keeps it open. The values kept for upgrades
are a fixed supply, eight schemes and seven script languages. A scheme or a
language can version itself inside its own rules, so the last value need not
be the last upgrade.

| Rule | Unknown cases at consensus | What a soft fork can add |
|------|----------------------------|--------------------------|
| Program length 32 | other lengths: succeed | new output types in v3 |
| Opening at least 34 bytes, commitment matches | fail | nothing: this is the security of every hook |
| `scheme_id` | inactive, `0xa0` to `0xa7`: succeed; any other inactive value: fail | eight new signature schemes (post-quantum), each with its own key encoding and sighash, for both spend types |
| `spend_type` | other than `0x00`/`0x01`, for an active scheme: fail | nothing: it is not committed, so a hook on it would let anyone who saw the opening spend. A new scheme defines its own rules from step 5 on |
| Key path, scheme `0x01` | none: one BIP-340 signature | nothing (as Taproot's key path); add a new scheme instead |
| Control block size and Merkle proof | fail | nothing: this is the security of the leaf-version hook |
| `leaf_version` | even, `0xc2` to `0xce`: succeed; any other value than `0xc0`: fail | seven new script languages |
| Tapscript (`0xc0`) | `OP_SUCCESSx`, unknown key types: succeed | new opcodes, as in Taproot, and new key types whose signatures fit the 520-byte element limit, which no NIST post-quantum signature does; those need an `OP_SUCCESSx` opcode or a new leaf version |
| Annex | accepted, committed in the sighash | new per-input data |

## No mainnet use before activation

Until v3 activates, consensus does not protect v3 outputs: any miner can spend
one. Wallets must not create v3 outputs on mainnet before activation, whether
by handing out an address or by paying to one, and must not create an address
for an inactive scheme on any chain.

TrueNorth Core's wallet refuses both on mainnet until v3 is active for the
next block: importing a descriptor for v3 outputs, and creating a transaction
that pays to a v3 address. A raw transaction made by hand is not checked.

Multisig, timelocks and escrow are for regtest and testnet4 until mainnet
activation. n-of-n multisig on mainnet works today through MuSig2 on v2, with
the signing session run outside the wallet ([`doc/p2qrh.md`](p2qrh.md),
"Signature aggregation").

## Activation

v3 activates at a fixed block height, without miner signalling, under the
process in [`doc/consensus-changes.md`](consensus-changes.md):

- a release sets a testnet4 height, and v3 is active there for at least 14
  days before a mainnet height is chosen;
- the mainnet height ships in a release at least 20,160 blocks, four weeks at
  the target spacing, before it is reached;
- 10,080 blocks before the height, a public count shows how many of the last
  5,040 blocks were found by miners that have confirmed they run the
  enforcing release. The height does not depend on the count.

No height is set yet, on testnet4 or on mainnet.

The implementation activates v3 at a per-chain height (`QRH3Height`), unset
on every network. Regtest sets one with
`-testactivationheight=qrh3@<height>`, and `getdeploymentinfo` lists `qrh3`
on any chain where a height is set.

## Wallet and descriptor support

- A descriptor `qrh3(KEY)` for key-path outputs and `qrh3(KEY,TREE)` with
  script trees, `TREE` written as in `tr()`. `qrh3(KEY)` uses the no-tree root
  from [No-tree outputs](#no-tree-outputs). `KEY` may be a MuSig2 aggregate
  where descriptors support it; the wallet derives its addresses and does not
  sign for it yet.
- A descriptor `rawqrh3(KEY,ROOT)` for an output whose `script_root` is known
  only as a value: `ROOT` is its 32 bytes in hex, in the byte order of the
  opening. It can be spent by key path only. A no-tree root cannot be
  recomputed from a key without its chain code, so this is the form in which
  the wallet describes a single such output, for example in `getaddressinfo`.
- Signing: by key path when the committed key can sign, otherwise through the
  smallest leaf that can be satisfied. Signatures use `SIGHASH_DEFAULT` unless
  another hash type is asked for.
- Default address type: v2. A `qrh3()` descriptor has the same address type
  as `qrh()` (`bech32m-qrh`), so importing a pair as active makes a wallet's
  P2QRH addresses v3 addresses; new wallets create `qrh()`. Changing the
  default is a separate decision (see the decision record's open questions).
- A wallet refuses to import a descriptor for v3 outputs, and to pay to a v3
  address or send change to one, on mainnet until v3 is active for the next
  block
  (see [No mainnet use before activation](#no-mainnet-use-before-activation)).
- PSBT: a signer that holds the descriptor signs a v3 input, and a script-path
  spend records its signatures in the BIP-371 script signature field. Fields
  for passing the opening and the script tree to a signer without the
  descriptor, where v3 differs from BIP-371 (the opening instead of the
  internal key and Merkle root), are still to be specified.

## Test vectors and tests

`src/test/data/p2qrh3_wallet_vectors.json` covers what a wallet implementing
v3 needs to match, in the format of the v2 vectors
(`src/test/data/p2qrh_wallet_vectors.json`):

- key hash, commitment, scriptPubKey, address on every chain and both
  openings, for raw keys, a derived no-tree root, the `0x00…00` fallback, and
  a 1,312-byte key under an inactive scheme;
- addresses a wallet must reject, and addresses that are valid but are not
  P2QRH v3;
- script trees of one to four leaves, with leaf hashes, script roots and the
  control block of every leaf;
- BIP32 derivation from the standard BIP39 test mnemonic, for mainnet and
  testnet4: `qrh3()` descriptors, and for the first receive and change keys
  the chain code, no-tree root, commitment and address. No derivation path is
  defined for v3 yet, and the vectors' account path is an example;
- the other descriptor forms: a raw key, an extended key used as it is, a
  ranged script tree and `rawqrh3()`;
- signed key-path spends, one with `SIGHASH_DEFAULT` and one with every
  sighash type, and a script-path spend of two inputs, each with the BIP-341
  intermediate hashes, the signature message, the sighash, the witness and
  the final transaction;
- witnesses consensus must reject on either path, with the script error for
  each;
- outputs committed to a `scheme_id` or a leaf version that has no rules:
  through the values kept for upgrades, which consensus accepts and policy
  refuses, and through the values next to them and the likeliest mistakes
  (`0x00`, `0x02`, `0xff`, leaf version `0xc1`), which consensus refuses
  although the opening and the proof are right.

Signatures use 32 zero bytes as BIP-340 `aux_rand`, as TrueNorth Core does, so
a wallet that does the same reproduces them byte for byte.

`contrib/testgen/gen_p2qrh3_vectors.py` generates the file from the functional
test framework's Python implementation; `src/test/p2qrh3_vector_tests.cpp`
checks every value against TrueNorth Core's descriptor, signing and script
code. The format can still change until v3 activates, and the vectors change
with it.

Tests:

- Spending an existing output through every other `scheme_id` fails (needs a
  commitment preimage).
- Wrong pubkey, wrong `script_root`, wrong Merkle path, wrong tag, and a v2
  commitment presented as v3 each fail.
- An inactive `scheme_id` and an unknown leaf version kept for upgrades, with
  a matching commitment (and proof), succeed under consensus rules and are
  refused by policy. Every other inactive `scheme_id` and every other leaf
  version fails with a matching commitment and proof: all 256 values of each
  are tried. A leaf that fails this way leaves the output's key path and its
  other leaves spendable.
- For an active scheme, a witness made of a revealed opening alone fails with
  every `spend_type` value, and so does any unknown `spend_type` whatever lies
  beneath the opening: knowing an output's opening is never enough to spend it.
- For `scheme_id=0x01`, a key other than 32 bytes fails on the key path. The
  script path never sees the key.
- An opening made for one path does not open the commitment on the other, and
  no element of a script-path witness contains the committed key.
- Signing and verifying v3 inputs, alone and mixed with v0 inputs in one
  transaction. `PrecomputedTransactionData` (`src/script/interpreter.cpp`)
  prepares the BIP-341 hashes only for `OP_1` and `OP_2` programs today; a v3
  input must be added there, or it hits the `HandleMissingData` assert.
- v2 behaviour is unchanged: the existing P2QRH vectors still pass.
- Before activation, v3 spends are accepted by consensus and refused by
  policy, on every chain.
- Tapscript behaviour matches Taproot's script path for the same scripts
  (reusing the Taproot script tests where possible).

## Rationale

**One opening element at the top.** The hook has to find `scheme_id`,
`script_root` and the key, or its hash, in the same place for every scheme
that will ever exist, including kilobyte-sized post-quantum keys. Putting them in one
fixed-layout element read before anything else means a future scheme changes
only what lies beneath the opening.

**An explicit `script_root`, also on the script path.** Taproot recomputes the
root from the Merkle proof and never sends it. Sending it in the opening costs
32 bytes on a script-path spend, and lets step 3 check the commitment the same
way for every spend type, before any hook. The Merkle proof is then checked
against it.

**`spend_type` outside the commitment.** It describes how this spend opens the
output, not what the output is. The same output can be spent by key path or
script path. Because it is not committed, it cannot carry a hook: an unknown
value fails. New ways to spend come with a new `scheme_id` or leaf version,
both of which the owner commits to.

**Few upgrade values, away from every other constant.** A hook is a spend
without a signature. If a wallet commits to a wrong `scheme_id`, or builds a
leaf under a wrong version, and that value is a hook, then anyone who knows
the opening and can get a transaction mined takes the coins: a cosigner, a
watch-only server, or whoever receives the wallet's own attempt to spend.
Nothing warns the owner first: a leaf under a wrong version sits unused while
the rest of the output spends normally. If the value fails, the coins are
locked and nobody else can take them. So only a few values are hooks, and
none of them is a value a mistake is likely to produce. Every byte that means
something else in this protocol fails as a `scheme_id`: `0x00`, the witness
versions `0x02` and `0x03` (also the first byte of a compressed public key),
the other point prefixes `0x04` to `0x07`, the annex tag `0x50`, the leaf
versions, and `0xff`. `0xa0` to `0xa7` are none of these. As a leaf version,
`0xc1` fails: it is what tapscript's `0xc0` becomes in code that sets
BIP-341's parity bit. The kept leaf versions `0xc2` to `0xce` are even, as
BIP-341's are, so that existing tree-building code can express them. No
upgrade is lost: a soft fork gives a new scheme or script language one of the
kept values. Tapscript's own hooks inside a `0xc0` leaf, `OP_SUCCESSx` and
unknown public key types, are BIP-342's and are not changed.

**Tagged hash, and Taproot's leaf and branch hashes.** BIP-340 tagged hashes
are what Taproot uses, the code exists, and they allow precomputed midstates.
Reusing `TapLeaf` and `TapBranch` means v3 trees are built and proven with the
existing Taproot code. Domain separation from Taproot comes from v3's own
commitment tag and from the signature message, which commits to the spent
scriptPubKey.

**No tweak.** Taproot hides the tree by tweaking the key, which works only for
elliptic-curve keys. A hash commitment works for any scheme, which is the point
of P2QRH, at the cost described in [Key path or not](#key-path-or-not).

## References

- [`doc/p2qrh.md`](p2qrh.md): P2QRH witness v2
- [`doc/design/p2qrh-upgrade-path.md`](design/p2qrh-upgrade-path.md): decision record and requirements
- BIP-141 (Segregated Witness), BIP-340 (Schnorr signatures), BIP-341 (Taproot),
  BIP-342 (Tapscript), BIP-350 (Bech32m), BIP-371 (Taproot PSBT fields),
  BIP-327 (MuSig2)
