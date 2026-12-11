// Copyright (c) 2026 The TrueNorth developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://opensource.org/license/mit/.

#include <truenorth/qrh.h>

#include <crypto/sha256.h>
#include <hash.h>
#include <uint256.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace truenorth {

const uint256 QRH_EMPTY_SCRIPT_ROOT{};

uint256 ComputeQRHCommitment(uint8_t scheme_id,
                             std::span<const unsigned char> pubkey,
                             const uint256& script_root)
{
    CSHA256 hasher;
    hasher.Write(reinterpret_cast<const unsigned char*>(QRH_DOMAIN_TAG.data()),
                 QRH_DOMAIN_TAG.size());
    hasher.Write(&scheme_id, 1);
    hasher.Write(pubkey.data(), pubkey.size());
    hasher.Write(script_root.data(), script_root.size());
    uint256 result;
    hasher.Finalize(result.begin());
    return result;
}

uint256 ComputeQRH3KeyHash(std::span<const unsigned char> pubkey)
{
    static const HashWriter HASHER_QRH3_KEY{TaggedHash(std::string{QRH3_KEY_TAG})};
    HashWriter hasher{HASHER_QRH3_KEY};
    hasher.write(std::as_bytes(pubkey));
    return hasher.GetSHA256();
}

uint256 ComputeQRH3Commitment(uint8_t scheme_id,
                              const uint256& script_root,
                              const uint256& key_hash)
{
    // Every field has a fixed size: the key, whose size depends on the
    // scheme, enters through its hash.
    static const HashWriter HASHER_QRH3{TaggedHash(std::string{QRH3_COMMITMENT_TAG})};
    HashWriter hasher{HASHER_QRH3};
    hasher << scheme_id << script_root << key_hash;
    return hasher.GetSHA256();
}

uint256 ComputeQRH3NoTreeRoot(std::span<const unsigned char> chaincode,
                              std::span<const unsigned char> pubkey)
{
    static const HashWriter HASHER_QRH3_NOTREE{TaggedHash(std::string{QRH3_NOTREE_TAG})};
    HashWriter hasher{HASHER_QRH3_NOTREE};
    hasher.write(std::as_bytes(chaincode));
    hasher.write(std::as_bytes(pubkey));
    return hasher.GetSHA256();
}

} // namespace truenorth
