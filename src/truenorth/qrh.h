// Copyright (c) 2026 The TrueNorth developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://opensource.org/license/mit/.

#ifndef TRUENORTH_QRH_H
#define TRUENORTH_QRH_H

#include <uint256.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace truenorth {

// Domain separation tag for P2QRH commitments. Baking the tag into the
// hash prevents cross-protocol collisions with other SHA256 uses and
// lets us bump to a v2 envelope later without disturbing v1 UTXOs.
// See doc/p2qrh.md.
inline constexpr std::string_view QRH_DOMAIN_TAG{"TrueNorth/QRH/v1"};

// Registered signature schemes for the QRH envelope. Only QRH_SCHEME_SCHNORR
// is accepted at consensus at launch; PQ schemes are added via soft fork.
// See doc/p2qrh.md scheme registry.
inline constexpr uint8_t QRH_SCHEME_RESERVED_ZERO = 0x00; //!< Never valid
inline constexpr uint8_t QRH_SCHEME_SCHNORR = 0x01;       //!< secp256k1 Schnorr (BIP-340)
inline constexpr uint8_t QRH_SCHEME_INVALID = 0xFF;       //!< Sentinel; never valid

// Sentinel for "no script tree" — 32 bytes of zeros, mirroring the
// Taproot empty-tree convention.
extern const uint256 QRH_EMPTY_SCRIPT_ROOT;

// Compute the 32-byte P2QRH commitment carried in the scriptPubKey.
//
//   commitment = SHA256(QRH_DOMAIN_TAG || scheme_id || pubkey || script_root)
//
// `pubkey` bytes are scheme-defined: 32 bytes (x-only) for QRH_SCHEME_SCHNORR,
// scheme-specific sizes for future PQ schemes.
uint256 ComputeQRHCommitment(uint8_t scheme_id,
                             std::span<const unsigned char> pubkey,
                             const uint256& script_root);

// P2QRH v3 (witness v3, script paths and upgradable schemes). See
// doc/p2qrh-v3.md. Scheme 0x01 is v2's; see the scheme registry there.

//! Tag of the v3 commitment, TaggedHash(tag, scheme_id || script_root || key_hash).
inline constexpr std::string_view QRH3_COMMITMENT_TAG{"TrueNorth/QRH/v3"};
//! Tag of the key hash the commitment is made over, TaggedHash(tag, pubkey).
inline constexpr std::string_view QRH3_KEY_TAG{"TrueNorth/QRH/v3/Key"};
//! Tag of the wallet-derived script root of an output with no script tree.
inline constexpr std::string_view QRH3_NOTREE_TAG{"TrueNorth/QRH/v3/NoTree"};

//! The opening is scheme_id (1) || spend_type (1) || script_root (32) ||
//! key_data. On the key path key_data is the public key. On the script path
//! it is the 32-byte key hash, so that a script-path spend does not publish
//! the key.
inline constexpr size_t QRH3_OPENING_MIN_SIZE = 34;
inline constexpr size_t QRH3_KEY_HASH_SIZE = 32;
inline constexpr size_t QRH3_SCRIPT_PATH_OPENING_SIZE = QRH3_OPENING_MIN_SIZE + QRH3_KEY_HASH_SIZE;
inline constexpr uint8_t QRH3_SPEND_KEY_PATH = 0x00;
inline constexpr uint8_t QRH3_SPEND_SCRIPT_PATH = 0x01;

//! v3 control block: leaf_version (1 byte) || path (32 bytes per node).
inline constexpr size_t QRH3_CONTROL_BASE_SIZE = 1;
inline constexpr size_t QRH3_CONTROL_NODE_SIZE = 32;
inline constexpr size_t QRH3_CONTROL_MAX_NODE_COUNT = 128;
inline constexpr size_t QRH3_CONTROL_MAX_SIZE = QRH3_CONTROL_BASE_SIZE + QRH3_CONTROL_NODE_SIZE * QRH3_CONTROL_MAX_NODE_COUNT;
//! The only leaf version with defined rules: tapscript (BIP-342).
inline constexpr uint8_t QRH3_LEAF_TAPSCRIPT = 0xc0;

//! Whether a scheme has consensus rules in v3.
constexpr bool IsQRH3SchemeActive(uint8_t scheme_id) { return scheme_id == QRH_SCHEME_SCHNORR; }

//! The scheme ids kept for schemes a soft fork may add, 0xa0 to 0xa7. An
//! inactive one is an upgrade hook: valid once its commitment checks out,
//! refused by policy. Every other inactive scheme_id fails, so that an output
//! committed to a wrong value by mistake (a zero byte, a witness version, the
//! first byte of a compressed key) is locked and not open to anyone who knows
//! its opening. None of the eight values has another meaning in this protocol.
inline constexpr uint8_t QRH3_SCHEME_UPGRADE_FIRST = 0xa0;
inline constexpr uint8_t QRH3_SCHEME_UPGRADE_LAST = 0xa7;
constexpr bool IsQRH3SchemeUpgradeSlot(uint8_t scheme_id)
{
    return scheme_id >= QRH3_SCHEME_UPGRADE_FIRST && scheme_id <= QRH3_SCHEME_UPGRADE_LAST;
}

//! The leaf versions kept for script rules a soft fork may add, the even
//! values 0xc2 to 0xce. They are upgrade hooks: valid once the Merkle proof
//! checks out, refused by policy. Every other leaf version than tapscript
//! fails; 0xc1 among them, which is what tapscript's version becomes in code
//! that sets BIP-341's parity bit.
inline constexpr uint8_t QRH3_LEAF_UPGRADE_FIRST = 0xc2;
inline constexpr uint8_t QRH3_LEAF_UPGRADE_LAST = 0xce;
constexpr bool IsQRH3LeafVersionUpgradeSlot(uint8_t leaf_version)
{
    return leaf_version >= QRH3_LEAF_UPGRADE_FIRST && leaf_version <= QRH3_LEAF_UPGRADE_LAST && (leaf_version & 1) == 0;
}

//! Public key size of an active v3 scheme (32-byte x-only key for 0x01).
constexpr size_t QRH3SchemePubkeySize(uint8_t scheme_id) { return scheme_id == QRH_SCHEME_SCHNORR ? 32 : 0; }

//! key_hash = TaggedHash("TrueNorth/QRH/v3/Key", pubkey)
uint256 ComputeQRH3KeyHash(std::span<const unsigned char> pubkey);

//! commitment = TaggedHash("TrueNorth/QRH/v3", scheme_id || script_root || key_hash).
//! It takes the key hash, not the key: see ComputeQRH3KeyHash.
uint256 ComputeQRH3Commitment(uint8_t scheme_id,
                              const uint256& script_root,
                              const uint256& key_hash);

//! Script root a wallet gives an output with no script tree:
//! TaggedHash("TrueNorth/QRH/v3/NoTree", chaincode || pubkey). A wallet rule,
//! not a consensus one; keys without a chain code use QRH_EMPTY_SCRIPT_ROOT.
uint256 ComputeQRH3NoTreeRoot(std::span<const unsigned char> chaincode,
                              std::span<const unsigned char> pubkey);

} // namespace truenorth

#endif // TRUENORTH_QRH_H
