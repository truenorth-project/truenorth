// Copyright (c) 2026 The TrueNorth developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <addresstype.h>
#include <coins.h>
#include <crypto/sha256.h>
#include <hash.h>
#include <key.h>
#include <policy/policy.h>
#include <primitives/transaction.h>
#include <pubkey.h>
#include <script/interpreter.h>
#include <script/script.h>
#include <script/script_error.h>
#include <test/fuzz/FuzzedDataProvider.h>
#include <test/fuzz/fuzz.h>
#include <test/fuzz/util.h>
#include <test/util/random.h>
#include <test/util/script.h>
#include <uint256.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {

using valtype = std::vector<unsigned char>;

constexpr unsigned int CONSENSUS_FLAGS{
    SCRIPT_VERIFY_P2SH | SCRIPT_VERIFY_DERSIG | SCRIPT_VERIFY_NULLDUMMY | SCRIPT_VERIFY_CHECKLOCKTIMEVERIFY |
    SCRIPT_VERIFY_CHECKSEQUENCEVERIFY | SCRIPT_VERIFY_WITNESS | SCRIPT_VERIFY_TAPROOT | SCRIPT_VERIFY_QRH |
    SCRIPT_VERIFY_QRH3};

// The hashes below are written from doc/p2qrh.md and doc/p2qrh-v3.md and use
// none of the node's P2QRH code, so that a mistake there is not repeated here.

uint256 Tagged(const std::string& tag, std::initializer_list<std::span<const unsigned char>> parts)
{
    uint256 tag_hash, out;
    CSHA256().Write(UCharCast(tag.data()), tag.size()).Finalize(tag_hash.begin());
    CSHA256 hasher;
    hasher.Write(tag_hash.begin(), 32).Write(tag_hash.begin(), 32);
    for (const auto& part : parts) hasher.Write(part.data(), part.size());
    hasher.Finalize(out.begin());
    return out;
}

uint256 ProgramV2(uint8_t scheme, std::span<const unsigned char> key)
{
    const std::string tag{"TrueNorth/QRH/v1"};
    const uint256 no_script{};
    uint256 out;
    CSHA256().Write(UCharCast(tag.data()), tag.size()).Write(&scheme, 1).Write(key.data(), key.size()).Write(no_script.begin(), 32).Finalize(out.begin());
    return out;
}

uint256 ProgramV3(uint8_t scheme, std::span<const unsigned char> root, std::span<const unsigned char> key_hash)
{
    return Tagged("TrueNorth/QRH/v3", {{&scheme, 1}, root, key_hash});
}

uint256 LeafHash(uint8_t leaf_version, const valtype& script)
{
    valtype size;
    const size_t n{script.size()};
    if (n < 253) {
        size = {uint8_t(n)};
    } else if (n <= 0xffff) {
        size = {253, uint8_t(n), uint8_t(n >> 8)};
    } else {
        size = {254, uint8_t(n), uint8_t(n >> 8), uint8_t(n >> 16), uint8_t(n >> 24)};
    }
    return Tagged("TapLeaf", {{&leaf_version, 1}, size, script});
}

// The values a soft fork may give rules to. Every other scheme or leaf version
// without rules fails.
bool SchemeSlot(uint8_t scheme) { return scheme >= 0xa0 && scheme <= 0xa7; }
bool LeafSlot(uint8_t leaf_version) { return leaf_version >= 0xc2 && leaf_version <= 0xce && leaf_version % 2 == 0; }

uint256 Fold(uint256 node, std::span<const unsigned char> path)
{
    for (; !path.empty(); path = path.subspan(32)) {
        const auto sibling{path.first(32)};
        node = std::lexicographical_compare(node.begin(), node.end(), sibling.begin(), sibling.end()) ?
                   Tagged("TapBranch", {node, sibling}) :
                   Tagged("TapBranch", {sibling, node});
    }
    return node;
}

/** What the specifications say about a spend with consensus flags. Nothing when it is up to a tapscript. */
std::optional<bool> Expected(int version, std::span<const unsigned char> program, std::vector<valtype> stack, const BaseSignatureChecker& checker)
{
    if (stack.empty()) return false;
    ScriptExecutionData execdata;
    execdata.m_annex_init = true;
    execdata.m_annex_present = stack.size() >= 2 && !stack.back().empty() && stack.back()[0] == 0x50;
    if (execdata.m_annex_present) {
        execdata.m_annex_hash = (HashWriter{} << stack.back()).GetSHA256();
        stack.pop_back();
    }
    const auto signed_by = [&](const valtype& sig, std::span<const unsigned char> key) {
        return checker.CheckSchnorrSignature(sig, key, SigVersion::TAPROOT, execdata, nullptr);
    };

    if (version == 2) {
        if (stack.size() != 3 || stack[2] != valtype{1} || stack[1].size() != 32) return false;
        if (!std::ranges::equal(ProgramV2(1, stack[1]), program)) return false;
        return signed_by(stack[0], stack[1]);
    }

    const valtype opening{stack.back()};
    stack.pop_back();
    if (opening.size() < 34) return false;
    const uint8_t scheme{opening[0]}, spend_type{opening[1]};
    const auto root{std::span{opening}.subspan(2, 32)};
    const auto key_data{std::span{opening}.subspan(34)};
    if (spend_type == 1 && key_data.size() != 32) return false;
    const uint256 key_hash{spend_type == 1 ? uint256{key_data} : Tagged("TrueNorth/QRH/v3/Key", {key_data})};
    if (!std::ranges::equal(ProgramV3(scheme, root, key_hash), program)) return false;
    if (scheme != 1) return SchemeSlot(scheme);
    if (spend_type == 0) return key_data.size() == 32 && stack.size() == 1 && signed_by(stack[0], key_data);
    if (spend_type != 1 || stack.size() < 2) return false;
    const valtype control{stack.back()};
    const valtype script{stack[stack.size() - 2]};
    if (control.empty() || control.size() > 1 + 32 * 128 || control.size() % 32 != 1) return false;
    if (!std::ranges::equal(Fold(LeafHash(control[0], script), std::span{control}.subspan(1)), root)) return false;
    if (control[0] != 0xc0) return LeafSlot(control[0]);
    return std::nullopt;
}

struct Spend {
    CMutableTransaction tx;
    std::vector<CTxOut> spent;
    unsigned int in{0};

    bool operator==(const Spend& o) const
    {
        return CTransaction{tx}.GetWitnessHash() == CTransaction{o.tx}.GetWitnessHash() && spent == o.spent;
    }
};

/** Verify one input, and check the answer against Expected() and the soft fork rule for flags */
bool Check(const Spend& spend, unsigned int other_flags)
{
    const CTransaction tx{spend.tx};
    const CTxOut& prevout{spend.spent[spend.in]};
    const CTxIn& txin{tx.vin[spend.in]};
    PrecomputedTransactionData txdata;
    txdata.Init(tx, std::vector<CTxOut>{spend.spent});
    const TransactionSignatureChecker checker{&tx, spend.in, prevout.nValue, txdata, MissingDataBehavior::ASSERT_FAIL};
    const auto verify = [&](unsigned int flags) {
        ScriptError error;
        const bool ok{VerifyScript(txin.scriptSig, prevout.scriptPubKey, &txin.scriptWitness, flags, checker, &error)};
        assert(ok == (error == SCRIPT_ERR_OK));
        return ok;
    };

    const bool ok{verify(CONSENSUS_FLAGS)};
    int version;
    valtype program;
    if (prevout.scriptPubKey.IsWitnessProgram(version, program) && program.size() == 32 && (version == 2 || version == 3)) {
        if (!txin.scriptSig.empty()) {
            assert(!ok);
        } else if (const auto expected{Expected(version, program, txin.scriptWitness.stack, checker)}) {
            assert(ok == *expected);
        }
        // Without its flag an output is not yet restricted
        if (txin.scriptSig.empty()) {
            assert(verify(CONSENSUS_FLAGS & ~(version == 2 ? SCRIPT_VERIFY_QRH : SCRIPT_VERIFY_QRH3)));
        }
    }

    // Taking flags away never makes a good spend fail, and adding some never makes a bad one pass
    const unsigned int flags{ok ? CONSENSUS_FLAGS & ~other_flags : CONSENSUS_FLAGS | other_flags};
    if (IsValidFlagCombination(flags)) assert(verify(flags) == ok);
    return ok;
}

void initialize_qrh()
{
    static ECC_Context ecc_context{};
}

} // namespace

/**
 * Makes a valid P2QRH v2 or v3 spend, which random bytes would never do
 * because the output is a hash, and then changes it.
 */
FUZZ_TARGET(qrh_spend, .init = initialize_qrh)
{
    SeedRandomStateForTest(SeedRand::ZEROS);
    FuzzedDataProvider provider{buffer.data(), buffer.size()};

    const int version{provider.ConsumeBool() ? 3 : 2};
    const bool script_path{version == 3 && provider.ConsumeBool()};
    const CKey key{ConsumePrivateKey(provider, /*compressed=*/true)};
    if (!key.IsValid()) return;
    const XOnlyPubKey pubkey{key.GetPubKey()};
    const valtype key_bytes{pubkey.begin(), pubkey.end()};

    // The output
    const uint8_t scheme{provider.ConsumeBool() ? uint8_t{1} : provider.PickValueInArray<uint8_t>({0, 1, 2, 3, 0x81, 0x9f, 0xa0, 0xa7, 0xa8, 0xff})};
    const uint8_t leaf_version{provider.ConsumeBool() ? uint8_t{0xc0} : provider.PickValueInArray<uint8_t>({0, 0x50, 0xbe, 0xc0, 0xc1, 0xc2, 0xc3, 0xce, 0xd0, 0xff})};
    const bool own_script{provider.ConsumeBool()};
    CScript leaf{CScript{} << key_bytes << OP_CHECKSIG};
    if (own_script) leaf = ConsumeScript(provider);
    const valtype script{leaf.begin(), leaf.end()};
    valtype control{leaf_version};
    const auto depth{provider.PickValueInArray<size_t>({0, 0, 1, 1, 2, 3, 128, 129})};
    const valtype node{ConsumeFixedLengthByteVector(provider, 32)};
    for (size_t i{0}; i < depth; ++i) control.insert(control.end(), node.begin(), node.end());
    const uint256 leaf_hash{LeafHash(leaf_version, script)};
    const uint256 root{script_path ? Fold(leaf_hash, std::span{control}.subspan(1)) : ConsumeUInt256(provider)};
    const uint256 key_hash{Tagged("TrueNorth/QRH/v3/Key", {key_bytes})};
    uint256 program{version == 2 ? ProgramV2(scheme, key_bytes) : ProgramV3(scheme, root, key_hash)};
    // Or somebody else's output, which the spender signs for with a key of their own
    const bool stolen{provider.ConsumeBool()};
    if (stolen) program.begin()[provider.PickValueInArray<size_t>({0, 1, 15, 30, 31})] ^= provider.ConsumeIntegralInRange<uint8_t>(1, 255);

    // A transaction that spends it, among others
    Spend spend;
    spend.tx.version = provider.ConsumeIntegral<uint32_t>();
    spend.tx.nLockTime = provider.ConsumeIntegral<uint32_t>();
    const auto inputs{provider.ConsumeIntegralInRange<unsigned int>(1, 3)};
    spend.in = provider.ConsumeIntegralInRange<unsigned int>(0, inputs - 1);
    for (unsigned int i{0}; i < inputs; ++i) {
        spend.tx.vin.emplace_back(Txid::FromUint256(ConsumeUInt256(provider)), i, CScript{}, provider.ConsumeIntegral<uint32_t>());
        spend.spent.emplace_back(ConsumeMoney(provider), i == spend.in ?
            CScript{} << CScript::EncodeOP_N(version) << ToByteVector(program) : ConsumeScript(provider));
    }
    const auto outputs{provider.ConsumeIntegralInRange<unsigned int>(1, 3)};
    for (unsigned int i{0}; i < outputs; ++i) spend.tx.vout.emplace_back(ConsumeMoney(provider), ConsumeScript(provider));

    // The signature
    const auto hash_type{provider.PickValueInArray<uint8_t>({0, 1, 2, 3, 0x81, 0x82, 0x83})};
    if ((hash_type & 3) == 3 && spend.in >= outputs) return;
    valtype annex;
    if (provider.ConsumeBool()) {
        annex = ConsumeRandomLengthByteVector(provider, 100);
        annex.insert(annex.begin(), 0x50);
    }
    ScriptExecutionData execdata;
    execdata.m_annex_init = true;
    execdata.m_annex_present = !annex.empty();
    if (!annex.empty()) execdata.m_annex_hash = (HashWriter{} << annex).GetSHA256();
    execdata.m_tapleaf_hash_init = execdata.m_codeseparator_pos_init = true;
    execdata.m_tapleaf_hash = leaf_hash;
    execdata.m_codeseparator_pos = 0xffffffff;
    uint256 sighash;
    valtype signature(64);
    {
        const CTransaction tx{spend.tx};
        PrecomputedTransactionData txdata;
        txdata.Init(tx, std::vector<CTxOut>{spend.spent}, /*force=*/true);
        assert(SignatureHashSchnorr(sighash, execdata, tx, spend.in, hash_type, script_path ? SigVersion::TAPSCRIPT : SigVersion::TAPROOT, txdata, MissingDataBehavior::ASSERT_FAIL));
    }
    assert(key.SignSchnorr(sighash, signature, /*merkle_root=*/nullptr, /*aux=*/uint256{}));
    if (hash_type) signature.push_back(hash_type);

    auto& stack{spend.tx.vin[spend.in].scriptWitness.stack};
    stack = {signature};
    if (version == 2) {
        stack.push_back(key_bytes);
        stack.push_back({scheme});
    } else {
        if (script_path) {
            stack.push_back(script);
            stack.push_back(control);
        }
        valtype opening{scheme, uint8_t(script_path)};
        opening.insert(opening.end(), root.begin(), root.end());
        if (script_path) {
            opening.insert(opening.end(), key_hash.begin(), key_hash.end());
        } else {
            opening.insert(opening.end(), key_bytes.begin(), key_bytes.end());
        }
        stack.push_back(opening);
    }
    if (!annex.empty()) stack.push_back(annex);

    const auto other_flags{provider.ConsumeIntegral<unsigned int>() & ((1U << 23) - 1)};
    const bool honest{Check(spend, other_flags)};
    const bool scheme_usable{scheme == 1 || (version == 3 && SchemeSlot(scheme))};
    if (stolen || !scheme_usable) {
        assert(!honest);
    } else if (script_path && scheme == 1 && (depth > 128 || (leaf_version != 0xc0 && !LeafSlot(leaf_version)))) {
        assert(!honest);
    } else if (!script_path || !own_script || scheme != 1) {
        assert(honest);
    }

    // The node must not relay or mine v3 spends before v3 is active
    {
        CCoinsView base;
        CCoinsViewCache coins{&base, /*deterministic=*/true};
        for (unsigned int i{0}; i < inputs; ++i) {
            coins.AddCoin(spend.tx.vin[i].prevout, Coin{spend.spent[i], 1, false}, /*possible_overwrite=*/true);
        }
        const CTransaction tx{spend.tx};
        if (version == 3) assert(!AreInputsStandard(tx, coins, /*qrh3_active=*/false));
        const bool active{provider.ConsumeBool()};
        const bool standard{IsWitnessStandard(tx, coins, active)};
        if (!annex.empty() || (version == 3 && !active)) assert(!standard);
    }

    // Change it
    const Spend original{spend};
    LIMITED_WHILE(provider.ConsumeBool(), 8)
    {
        const auto pick = [&]() -> valtype& { return stack[provider.ConsumeIntegralInRange<size_t>(0, stack.size() - 1)]; };
        CallOneOf(
            provider,
            // Changes near what the rules look at
            [&] {
                if (version == 3 && !stack.empty() && stack.back().size() > 1) stack.back()[1] = provider.PickValueInArray<uint8_t>({0, 1, 2, 0x80, 0xff});
            },
            [&] { stack.insert(stack.begin() + std::min<size_t>(1, stack.size()), valtype(provider.PickValueInArray<size_t>({0, 1, 32, 64}))); },
            [&] { stack.insert(stack.begin(), valtype(provider.PickValueInArray<size_t>({0, 1, 32, 64}))); },
            [&] { stack.push_back({0x50}); },
            // And anywhere
            [&] {
                if (stack.empty()) return;
                if (auto& item{pick()}; !item.empty()) item[provider.ConsumeIntegralInRange<size_t>(0, item.size() - 1)] ^= provider.ConsumeIntegral<uint8_t>();
            },
            [&] { if (!stack.empty()) pick().push_back(provider.ConsumeIntegral<uint8_t>()); },
            [&] { if (!stack.empty()) if (auto& item{pick()}; !item.empty()) item.pop_back(); },
            [&] { if (!stack.empty()) pick() = ConsumeRandomLengthByteVector(provider, 200); },
            [&] { if (!stack.empty()) stack.erase(stack.begin() + provider.ConsumeIntegralInRange<size_t>(0, stack.size() - 1)); },
            [&] { stack.insert(stack.begin() + provider.ConsumeIntegralInRange<size_t>(0, stack.size()), ConsumeRandomLengthByteVector(provider, 200)); },
            [&] { if (!stack.empty()) std::swap(pick(), pick()); },
            [&] { spend.spent[provider.ConsumeIntegralInRange<size_t>(0, inputs - 1)].nValue = ConsumeMoney(provider); },
            [&] { spend.spent[provider.ConsumeIntegralInRange<size_t>(0, inputs - 1)].scriptPubKey = ConsumeScript(provider); },
            [&] { spend.spent[spend.in].scriptPubKey[provider.ConsumeIntegralInRange<size_t>(0, spend.spent[spend.in].scriptPubKey.size() - 1)] ^= provider.ConsumeIntegral<uint8_t>(); },
            [&] { spend.tx.vin[provider.ConsumeIntegralInRange<size_t>(0, inputs - 1)].nSequence = provider.ConsumeIntegral<uint32_t>(); },
            [&] { PickValue(provider, spend.tx.vout).nValue = ConsumeMoney(provider); },
            [&] { spend.tx.nLockTime = provider.ConsumeIntegral<uint32_t>(); },
            [&] { spend.tx.vin[spend.in].scriptSig = ConsumeScript(provider); });
        if (spend.spent[spend.in].scriptPubKey.empty()) return;
    }
    const bool changed{Check(spend, other_flags)};

    // A key-path signature that covers everything stands for this spend and no other,
    // as long as the output is still the same kind
    int now;
    valtype now_program;
    if (scheme == 1 && !stolen && !script_path && hash_type <= 1 && !(spend == original) &&
        spend.spent[spend.in].scriptPubKey.IsWitnessProgram(now, now_program) && now == version && now_program.size() == 32) {
        assert(!changed);
    }
}
