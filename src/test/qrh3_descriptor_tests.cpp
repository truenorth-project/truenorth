// Copyright (c) 2026 The TrueNorth developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://opensource.org/license/mit/.

// Wallet-side tests for P2QRH v3 (doc/p2qrh-v3.md): addresses, the qrh3() and
// rawqrh3() descriptors, the no-tree root, descriptor inference and signing.
// The consensus rules are tested in qrh3_tests.cpp.

#include <addresstype.h>
#include <chainparams.h>
#include <coins.h>
#include <consensus/amount.h>
#include <hash.h>
#include <key.h>
#include <key_io.h>
#include <musig.h>
#include <outputtype.h>
#include <primitives/transaction.h>
#include <pubkey.h>
#include <script/descriptor.h>
#include <script/interpreter.h>
#include <script/script.h>
#include <script/script_error.h>
#include <script/sign.h>
#include <script/signingprovider.h>
#include <script/solver.h>
#include <test/util/setup_common.h>
#include <truenorth/qrh.h>
#include <uint256.h>
#include <util/chaintype.h>
#include <util/strencodings.h>
#include <util/translation.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <tuple>
#include <vector>

namespace {

using Bytes = std::vector<unsigned char>;

constexpr unsigned int CONSENSUS_FLAGS{SCRIPT_VERIFY_P2SH | SCRIPT_VERIFY_WITNESS | SCRIPT_VERIFY_TAPROOT |
                                       SCRIPT_VERIFY_QRH | SCRIPT_VERIFY_QRH3};

//! Key-path witness weight a qrh3() descriptor reports: a signature of up to
//! 65 bytes and the 66-byte opening, each with its length prefix.
constexpr int64_t KEY_PATH_SATISFACTION{1 + 65 + 1 + 66};

CExtKey MasterKey(unsigned char fill)
{
    CExtKey key;
    const std::vector<std::byte> seed(32, std::byte{fill});
    key.SetSeed(seed);
    return key;
}

CKey FixedKey(unsigned char fill)
{
    CKey key;
    const Bytes secret(32, fill);
    key.Set(secret.begin(), secret.end(), /*fCompressedIn=*/true);
    return key;
}

std::string XOnlyHex(const CPubKey& pubkey) { return HexStr(XOnlyPubKey{pubkey}); }

//! The no-tree root, written out from the specification:
//! TaggedHash("TrueNorth/QRH/v3/NoTree", chaincode || pubkey).
uint256 NoTreeRoot(const CExtPubKey& key)
{
    HashWriter hasher{TaggedHash("TrueNorth/QRH/v3/NoTree")};
    hasher << key.chaincode;
    const XOnlyPubKey xonly{key.pubkey};
    hasher.write(std::as_bytes(std::span{xonly}));
    return hasher.GetSHA256();
}

//! The key hash, written out from the specification:
//! TaggedHash("TrueNorth/QRH/v3/Key", pubkey).
uint256 KeyHash(const XOnlyPubKey& key)
{
    HashWriter hasher{TaggedHash("TrueNorth/QRH/v3/Key")};
    hasher.write(std::as_bytes(std::span{key}));
    return hasher.GetSHA256();
}

CScript V3Script(const uint256& script_root, const XOnlyPubKey& key)
{
    return CScript() << OP_3 << ToByteVector(truenorth::ComputeQRH3Commitment(truenorth::QRH_SCHEME_SCHNORR, script_root, KeyHash(key)));
}

uint256 CommitmentOf(const CScript& script)
{
    BOOST_REQUIRE_EQUAL(script.size(), 34U);
    return uint256{std::span<const unsigned char>{script}.subspan(2)};
}

std::unique_ptr<Descriptor> ParseOne(const std::string& str, FlatSigningProvider& keys)
{
    std::string error;
    auto parsed{Parse(str, keys, error)};
    BOOST_REQUIRE_MESSAGE(parsed.size() == 1, str + ": " + error);
    return std::move(parsed[0]);
}

std::string ParseError(const std::string& str)
{
    FlatSigningProvider keys;
    std::string error;
    BOOST_CHECK(Parse(str, keys, error).empty());
    return error;
}

CScript ExpandAt(const Descriptor& desc, int pos, const FlatSigningProvider& keys, FlatSigningProvider& out, DescriptorCache* cache = nullptr)
{
    std::vector<CScript> scripts;
    BOOST_REQUIRE(desc.Expand(pos, keys, scripts, out, cache));
    BOOST_REQUIRE_EQUAL(scripts.size(), 1U);
    return scripts[0];
}

//! Sign a spend of an output paying to script_pubkey with the wallet's signing
//! entry point, and verify the result again under the consensus flags alone.
bool SignAndVerify(const CScript& script_pubkey, const FlatSigningProvider& provider, std::vector<Bytes>& stack)
{
    const CAmount amount{50'000};
    const COutPoint prevout{Txid::FromUint256(uint256::ONE), 0};
    CMutableTransaction tx;
    tx.vin.emplace_back(prevout);
    tx.vout.emplace_back(amount - 1'000, CScript() << OP_TRUE);
    const CTxOut spent{amount, script_pubkey};
    std::map<COutPoint, Coin> coins;
    coins.emplace(prevout, Coin{spent, 1, false});
    std::map<int, bilingual_str> errors;
    const bool complete{SignTransaction(tx, &provider, coins, SIGHASH_DEFAULT, errors)};
    stack = tx.vin[0].scriptWitness.stack;
    if (!complete) return false;

    PrecomputedTransactionData txdata;
    txdata.Init(tx, {spent}, /*force=*/true);
    ScriptError err;
    const bool valid{VerifyScript(CScript(), script_pubkey, &tx.vin[0].scriptWitness, CONSENSUS_FLAGS,
                                  MutableTransactionSignatureChecker{&tx, 0, amount, txdata, MissingDataBehavior::ASSERT_FAIL}, &err)};
    BOOST_CHECK_MESSAGE(valid, ScriptErrorString(err));
    return valid;
}

} // namespace

BOOST_FIXTURE_TEST_SUITE(qrh3_descriptor_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(qrh3_address_encoding)
{
    // The table in doc/p2qrh-v3.md "Address encoding".
    const uint256 commitment{truenorth::ComputeQRH3Commitment(truenorth::QRH_SCHEME_SCHNORR, uint256::ONE, uint256{Bytes(32, 0x42)})};
    const std::vector<std::tuple<ChainType, std::string, size_t>> chains{
        {ChainType::MAIN, "north", 65},
        {ChainType::TESTNET, "tnorth", 66},
        {ChainType::TESTNET4, "tnorth4", 67},
        {ChainType::SIGNET, "snorth", 66},
        {ChainType::REGTEST, "rnorth", 66},
    };
    for (const auto& [chain, hrp, length] : chains) {
        SelectParams(chain);
        const std::string address{EncodeDestination(WitnessV3QRH{commitment})};
        BOOST_CHECK_EQUAL(address.size(), length);
        BOOST_CHECK_MESSAGE(address.starts_with(hrp + "1r"), address);
        // The same string as before v3 had a destination type of its own.
        BOOST_CHECK_EQUAL(address, EncodeDestination(WitnessUnknown{3, ToByteVector(commitment)}));

        const CTxDestination dest{DecodeDestination(address)};
        BOOST_REQUIRE(std::holds_alternative<WitnessV3QRH>(dest));
        BOOST_CHECK(std::get<WitnessV3QRH>(dest) == WitnessV3QRH{commitment});
        BOOST_CHECK(IsValidDestination(dest));
        BOOST_CHECK(GetScriptForDestination(dest) == (CScript() << OP_3 << ToByteVector(commitment)));
        BOOST_CHECK(OutputTypeFromDestination(dest) == OutputType::BECH32M_QRH);

        // Other v3 program lengths are not P2QRH v3.
        const CTxDestination other{DecodeDestination(EncodeDestination(WitnessUnknown{3, Bytes(20, 0x11)}))};
        BOOST_CHECK(std::holds_alternative<WitnessUnknown>(other));
    }
    SelectParams(ChainType::MAIN);
}

BOOST_AUTO_TEST_CASE(qrh3_no_tree_root_from_chain_code)
{
    // qrh3(KEY) commits to TaggedHash("TrueNorth/QRH/v3/NoTree", chaincode ||
    // pubkey), with the chain code of the key's last derivation step. Derive
    // the keys here with CExtPubKey and compare.
    const CExtKey master{MasterKey(0x01)};
    const CExtPubKey xpub{master.Neuter()};
    CExtPubKey branch;
    BOOST_REQUIRE(xpub.Derive(branch, 0));

    FlatSigningProvider pub_keys, priv_keys;
    const auto pub_desc{ParseOne("qrh3(" + EncodeExtPubKey(xpub) + "/0/*)", pub_keys)};
    const auto priv_desc{ParseOne("qrh3(" + EncodeExtKey(master) + "/0/*)", priv_keys)};
    BOOST_CHECK(pub_desc->IsRange());
    BOOST_CHECK(pub_desc->GetOutputType() == OutputType::BECH32M_QRH);
    BOOST_CHECK(pub_desc->MaxSatisfactionWeight(true) == KEY_PATH_SATISFACTION);
    BOOST_CHECK(pub_desc->MaxSatisfactionElems() == 2);

    DescriptorCache cache;
    uint256 previous_root;
    for (const int pos : {0, 1, 7}) {
        CExtPubKey child;
        BOOST_REQUIRE(branch.Derive(child, pos));
        const uint256 root{NoTreeRoot(child)};
        BOOST_CHECK(!root.IsNull());
        BOOST_CHECK(root != previous_root);
        previous_root = root;
        const CScript expected{V3Script(root, XOnlyPubKey{child.pubkey})};

        FlatSigningProvider out;
        BOOST_CHECK(ExpandAt(*pub_desc, pos, pub_keys, out, &cache) == expected);
        // A watch-only wallet expands from its cache, and gets the same output.
        FlatSigningProvider cached_out;
        std::vector<CScript> cached;
        BOOST_REQUIRE(pub_desc->ExpandFromCache(pos, cache, cached, cached_out));
        BOOST_CHECK(cached == std::vector<CScript>{expected});
        // So does the private form of the descriptor.
        FlatSigningProvider priv_out;
        BOOST_CHECK(ExpandAt(*priv_desc, pos, priv_keys, priv_out) == expected);

        // The spend data carries the root, and no tree.
        QRH3SpendData spenddata;
        BOOST_REQUIRE(out.GetQRH3SpendData(CommitmentOf(expected), spenddata));
        BOOST_CHECK_EQUAL(spenddata.scheme_id, truenorth::QRH_SCHEME_SCHNORR);
        BOOST_CHECK(spenddata.pubkey == XOnlyPubKey{child.pubkey});
        BOOST_CHECK(spenddata.script_root == root);
        BOOST_CHECK(!spenddata.tree);
        BOOST_CHECK(GetKeyForDestination(out, WitnessV3QRH{CommitmentOf(expected)}) == child.pubkey.GetID());
    }

    // Hardened derivation: with the private key, and then from the cache.
    FlatSigningProvider hard_keys;
    const auto hard_desc{ParseOne("qrh3(" + EncodeExtKey(master) + "/5h/*h)", hard_keys)};
    CExtKey hard_branch, hard_child;
    BOOST_REQUIRE(master.Derive(hard_branch, 5 | 0x80000000U));
    BOOST_REQUIRE(hard_branch.Derive(hard_child, 2 | 0x80000000U));
    const CExtPubKey hard_pub{hard_child.Neuter()};
    const CScript hard_expected{V3Script(NoTreeRoot(hard_pub), XOnlyPubKey{hard_pub.pubkey})};
    DescriptorCache hard_cache;
    FlatSigningProvider hard_out, hard_cached_out;
    BOOST_CHECK(ExpandAt(*hard_desc, 2, hard_keys, hard_out, &hard_cache) == hard_expected);
    std::vector<CScript> hard_cached;
    BOOST_REQUIRE(hard_desc->ExpandFromCache(2, hard_cache, hard_cached, hard_cached_out));
    BOOST_CHECK(hard_cached == std::vector<CScript>{hard_expected});

    // An extended key used as it is: its own chain code.
    FlatSigningProvider bare_keys, bare_out;
    const auto bare_desc{ParseOne("qrh3(" + EncodeExtPubKey(xpub) + ")", bare_keys)};
    BOOST_CHECK(!bare_desc->IsRange());
    BOOST_CHECK(ExpandAt(*bare_desc, 0, bare_keys, bare_out) == V3Script(NoTreeRoot(xpub), XOnlyPubKey{xpub.pubkey}));
}

BOOST_AUTO_TEST_CASE(qrh3_chain_code_follows_the_descriptor)
{
    // Two extended keys with the same public key and different chain codes
    // give different outputs, also when both expand into one provider.
    const CExtPubKey xpub{MasterKey(0x02).Neuter()};
    CExtPubKey twin{xpub};
    twin.chaincode = uint256::ONE;
    BOOST_REQUIRE(xpub.pubkey == twin.pubkey);

    FlatSigningProvider keys, out;
    const auto desc{ParseOne("qrh3(" + EncodeExtPubKey(xpub) + ")", keys)};
    const auto twin_desc{ParseOne("qrh3(" + EncodeExtPubKey(twin) + ")", keys)};
    const CScript first{ExpandAt(*desc, 0, keys, out)};
    const CScript second{ExpandAt(*twin_desc, 0, keys, out)};
    const CScript first_again{ExpandAt(*desc, 0, keys, out)};
    BOOST_CHECK(first == V3Script(NoTreeRoot(xpub), XOnlyPubKey{xpub.pubkey}));
    BOOST_CHECK(second == V3Script(NoTreeRoot(twin), XOnlyPubKey{twin.pubkey}));
    BOOST_CHECK(first != second);
    BOOST_CHECK(first_again == first);
}

BOOST_AUTO_TEST_CASE(qrh3_keys_without_chain_code_use_zero_root)
{
    const CKey key{FixedKey(0x11)};
    const CPubKey pubkey{key.GetPubKey()};
    const CScript expected{V3Script(uint256::ZERO, XOnlyPubKey{pubkey})};
    for (const std::string& key_str : {XOnlyHex(pubkey), HexStr(pubkey), EncodeSecret(key)}) {
        FlatSigningProvider keys, out;
        const auto desc{ParseOne("qrh3(" + key_str + ")", keys)};
        BOOST_CHECK(ExpandAt(*desc, 0, keys, out) == expected);
    }

    // A MuSig2 aggregate that is not derived from has no derivation step
    // either. One that is derived from goes through BIP-328's synthetic
    // extended key, and its children have chain codes.
    const CPubKey a{FixedKey(0x21).GetPubKey()}, b{FixedKey(0x22).GetPubKey()};
    std::vector<CPubKey> participants{a, b};
    std::sort(participants.begin(), participants.end());
    const auto aggregate{MuSig2AggregatePubkeys(participants)};
    BOOST_REQUIRE(aggregate);
    const std::string musig{"musig(" + HexStr(a) + "," + HexStr(b) + ")"};

    FlatSigningProvider keys, out;
    const auto underived{ParseOne("qrh3(" + musig + ")", keys)};
    BOOST_CHECK(ExpandAt(*underived, 0, keys, out) == V3Script(uint256::ZERO, XOnlyPubKey{*aggregate}));

    // Derivation needs participants given as extended keys.
    const CExtPubKey xa{MasterKey(0x23).Neuter()}, xb{MasterKey(0x24).Neuter()};
    std::vector<CPubKey> ext_participants{xa.pubkey, xb.pubkey};
    std::sort(ext_participants.begin(), ext_participants.end());
    const auto ext_aggregate{MuSig2AggregatePubkeys(ext_participants)};
    BOOST_REQUIRE(ext_aggregate);
    CExtPubKey synthetic;
    synthetic.nDepth = 0;
    std::fill(std::begin(synthetic.vchFingerprint), std::end(synthetic.vchFingerprint), 0);
    synthetic.nChild = 0;
    synthetic.chaincode = MUSIG_CHAINCODE;
    synthetic.pubkey = *ext_aggregate;
    CExtPubKey branch, child;
    BOOST_REQUIRE(synthetic.Derive(branch, 0));
    BOOST_REQUIRE(branch.Derive(child, 4));
    FlatSigningProvider derived_keys, derived_out;
    const auto derived{ParseOne("qrh3(musig(" + EncodeExtPubKey(xa) + "," + EncodeExtPubKey(xb) + ")/0/*)", derived_keys)};
    BOOST_CHECK(ExpandAt(*derived, 4, derived_keys, derived_out) == V3Script(NoTreeRoot(child), XOnlyPubKey{child.pubkey}));
}

BOOST_AUTO_TEST_CASE(qrh3_script_tree)
{
    // qrh3(KEY,TREE) commits to the BIP-341 Merkle root of TREE.
    const CPubKey key{FixedKey(0x31).GetPubKey()};
    const CPubKey a{FixedKey(0x32).GetPubKey()}, b{FixedKey(0x33).GetPubKey()}, c{FixedKey(0x34).GetPubKey()};
    const auto leaf = [](const CPubKey& pk) { return CScript() << ToByteVector(XOnlyPubKey{pk}) << OP_CHECKSIG; };
    const auto leaf_hash = [&](const CPubKey& pk) { return ComputeTapleafHash(truenorth::QRH3_LEAF_TAPSCRIPT, leaf(pk)); };
    const std::string pk_a{"pk(" + XOnlyHex(a) + ")"}, pk_b{"pk(" + XOnlyHex(b) + ")"}, pk_c{"pk(" + XOnlyHex(c) + ")"};

    const std::vector<std::tuple<std::string, uint256, size_t>> trees{
        {pk_a, leaf_hash(a), 1},
        {"{" + pk_a + "," + pk_b + "}", ComputeTapbranchHash(leaf_hash(a), leaf_hash(b)), 2},
        {"{" + pk_a + ",{" + pk_b + "," + pk_c + "}}", ComputeTapbranchHash(leaf_hash(a), ComputeTapbranchHash(leaf_hash(b), leaf_hash(c))), 3},
    };
    for (const auto& [tree, root, leaf_count] : trees) {
        FlatSigningProvider keys, out;
        const auto desc{ParseOne("qrh3(" + XOnlyHex(key) + "," + tree + ")", keys)};
        const CScript script{ExpandAt(*desc, 0, keys, out)};
        BOOST_CHECK(script == V3Script(root, XOnlyPubKey{key}));

        QRH3SpendData spenddata;
        BOOST_REQUIRE(out.GetQRH3SpendData(CommitmentOf(script), spenddata));
        BOOST_CHECK(spenddata.script_root == root);
        BOOST_REQUIRE(spenddata.tree);
        // An output with a tree does not map to a single key.
        BOOST_CHECK(GetKeyForDestination(out, WitnessV3QRH{CommitmentOf(script)}).IsNull());

        // Every leaf's control block, converted to v3 form, proves the leaf
        // against the root with the function consensus uses.
        size_t leaves{0};
        for (const auto& [leaf_key, controls] : spenddata.tree->GetSpendData().scripts) {
            const auto& [leaf_script, leaf_version] = leaf_key;
            BOOST_CHECK_EQUAL(leaf_version, truenorth::QRH3_LEAF_TAPSCRIPT);
            for (const auto& taproot_control : controls) {
                const Bytes control{QRH3ControlBlock(taproot_control)};
                BOOST_CHECK_EQUAL(control.size(), taproot_control.size() - 32);
                BOOST_CHECK_EQUAL(control[0], truenorth::QRH3_LEAF_TAPSCRIPT);
                BOOST_CHECK(ComputeQRH3ScriptRoot(control, ComputeTapleafHash(leaf_version, leaf_script)) == root);
            }
            ++leaves;
        }
        BOOST_CHECK_EQUAL(leaves, leaf_count);
    }

    // The conversion drops BIP-341's parity bit and internal key.
    Bytes taproot_control{0xc1};
    taproot_control.insert(taproot_control.end(), 32, 0x02);
    taproot_control.insert(taproot_control.end(), 32, 0x03);
    Bytes expected_control{0xc0};
    expected_control.insert(expected_control.end(), 32, 0x03);
    BOOST_CHECK(QRH3ControlBlock(taproot_control) == expected_control);
    BOOST_CHECK(QRH3ControlBlock(Bytes(33, 0xc1)) == Bytes{0xc0});

    // With a tree, the root is the tree's, whatever chain code the key has.
    const CExtPubKey xpub{MasterKey(0x03).Neuter()};
    FlatSigningProvider keys, out;
    const auto desc{ParseOne("qrh3(" + EncodeExtPubKey(xpub) + "," + pk_a + ")", keys)};
    BOOST_CHECK(ExpandAt(*desc, 0, keys, out) == V3Script(leaf_hash(a), XOnlyPubKey{xpub.pubkey}));
}

BOOST_AUTO_TEST_CASE(qrh3_descriptor_strings)
{
    const CExtPubKey xpub{MasterKey(0x04).Neuter()};
    const std::string key{XOnlyHex(FixedKey(0x41).GetPubKey())};
    const std::string pk_a{"pk(" + XOnlyHex(FixedKey(0x42).GetPubKey()) + ")"}, pk_b{"pk(" + XOnlyHex(FixedKey(0x43).GetPubKey()) + ")"};
    const std::string root_hex{"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"};

    // Each form prints as it was written, with a checksum, and parses back to
    // the same output.
    for (const std::string& str : {
             "qrh3(" + key + ")",
             "qrh3(" + EncodeExtPubKey(xpub) + "/0/*)",
             "qrh3(" + key + "," + pk_a + ")",
             "qrh3(" + key + ",{" + pk_a + ",{" + pk_b + "," + pk_a + "}})",
             "rawqrh3(" + key + "," + root_hex + ")",
             "rawqrh3(" + EncodeExtPubKey(xpub) + "/1/*," + root_hex + ")",
         }) {
        FlatSigningProvider keys, out, keys2, out2;
        const auto desc{ParseOne(str, keys)};
        const std::string printed{desc->ToString()};
        BOOST_CHECK_EQUAL(printed.substr(0, printed.find('#')), str);
        BOOST_CHECK_EQUAL(printed.size(), str.size() + 9);
        const auto reparsed{ParseOne(printed, keys2)};
        BOOST_CHECK_EQUAL(reparsed->ToString(), printed);
        BOOST_CHECK(ExpandAt(*reparsed, 3, keys2, out2) == ExpandAt(*desc, 3, keys, out));
    }

    // rawqrh3(KEY,ROOT) commits to ROOT, read in the byte order of the opening.
    FlatSigningProvider keys, out;
    const auto raw{ParseOne("rawqrh3(" + key + "," + root_hex + ")", keys)};
    const uint256 root{ParseHex(root_hex)};
    BOOST_CHECK_EQUAL(*root.begin(), 0x00);
    const CScript script{ExpandAt(*raw, 0, keys, out)};
    BOOST_CHECK(script == V3Script(root, XOnlyPubKey{FixedKey(0x41).GetPubKey()}));
    BOOST_CHECK(raw->GetOutputType() == OutputType::BECH32M_QRH);
    BOOST_CHECK(raw->MaxSatisfactionWeight(true) == KEY_PATH_SATISFACTION);
    QRH3SpendData spenddata;
    BOOST_REQUIRE(out.GetQRH3SpendData(CommitmentOf(script), spenddata));
    BOOST_CHECK(spenddata.script_root == root);
    BOOST_CHECK(!spenddata.tree);

    // Neither form nests, and the errors name the function.
    BOOST_CHECK_EQUAL(ParseError("wsh(qrh3(" + key + "))"), "Can only have qrh3 at top level");
    BOOST_CHECK_EQUAL(ParseError("sh(rawqrh3(" + key + "," + root_hex + "))"), "Can only have rawqrh3 at top level");
    BOOST_CHECK_EQUAL(ParseError("rawqrh3(" + key + ")"), "rawqrh3(): expected a key and a 32-byte script root");
    BOOST_CHECK_EQUAL(ParseError("rawqrh3(" + key + ",0011)"), "rawqrh3(): script root is not 32 bytes of hex");
    BOOST_CHECK_EQUAL(ParseError("rawqrh3(" + key + "," + root_hex + "00)"), "rawqrh3(): script root is not 32 bytes of hex");
    BOOST_CHECK_EQUAL(ParseError("qrh3(" + key + ",{" + pk_a + "})"), "qrh3(): expected ',' after script expression");
    BOOST_CHECK_MESSAGE(ParseError("qrh3(00)").starts_with("qrh3(): "), ParseError("qrh3(00)"));
    // Nothing may follow a musig() expression but a derivation path.
    const std::string musig{"musig(" + HexStr(FixedKey(0x44).GetPubKey()) + "," + HexStr(FixedKey(0x45).GetPubKey()) + ")"};
    BOOST_CHECK_EQUAL(ParseError("qrh3(" + musig + "junk)"), "qrh3(): Unexpected characters after musig() expression");
    BOOST_CHECK_EQUAL(ParseError("qrh(" + musig + "junk)"), "qrh(): Unexpected characters after musig() expression");
    // tr() keeps its own name in the code the two share.
    BOOST_CHECK_EQUAL(ParseError("tr(" + key + ",{" + pk_a + "})"), "tr(): expected ',' after script expression");
}

BOOST_AUTO_TEST_CASE(qrh3_descriptor_inference)
{
    // The wallet infers a descriptor for each coin to learn its size and
    // whether it can be solved. The inferred descriptor must reproduce the
    // output: a no-tree root cannot be recomputed from the key alone, so it
    // is carried by rawqrh3().
    const CExtPubKey xpub{MasterKey(0x05).Neuter()};
    const std::string key{XOnlyHex(FixedKey(0x51).GetPubKey())};
    const std::string pk_a{"pk(" + XOnlyHex(FixedKey(0x52).GetPubKey()) + ")"}, pk_b{"pk(" + XOnlyHex(FixedKey(0x53).GetPubKey()) + ")"};
    const std::string root_hex(64, 'a');

    const std::vector<std::pair<std::string, std::string>> cases{
        {"qrh3(" + EncodeExtPubKey(xpub) + "/0/*)", "rawqrh3("},
        {"qrh3(" + key + ")", "qrh3("},
        {"qrh3(" + key + ",{" + pk_a + "," + pk_b + "})", "qrh3("},
        {"qrh3(" + EncodeExtPubKey(xpub) + "/0/*," + pk_a + ")", "qrh3("},
        {"rawqrh3(" + key + "," + root_hex + ")", "rawqrh3("},
    };
    for (const auto& [str, prefix] : cases) {
        FlatSigningProvider keys, out, out2;
        const auto desc{ParseOne(str, keys)};
        const CScript script{ExpandAt(*desc, 2, keys, out)};
        const auto inferred{InferDescriptor(script, out)};
        BOOST_CHECK_MESSAGE(inferred->ToString().starts_with(prefix), inferred->ToString());
        BOOST_CHECK(inferred->IsSolvable());
        BOOST_CHECK(inferred->GetOutputType() == OutputType::BECH32M_QRH);
        BOOST_CHECK(inferred->MaxSatisfactionWeight(true) == KEY_PATH_SATISFACTION);
        BOOST_CHECK(inferred->MaxSatisfactionElems() == 2);
        BOOST_CHECK(ExpandAt(*inferred, 0, out, out2) == script);
    }
    // A tree comes back as a tree. As with tr(), its leaves are ordered by
    // hash and its keys carry their origins, so only the output is compared
    // (above).
    {
        FlatSigningProvider keys, out;
        const auto desc{ParseOne("qrh3(" + key + ",{" + pk_a + "," + pk_b + "})", keys)};
        const std::string inferred{InferDescriptor(ExpandAt(*desc, 0, keys, out), out)->ToString()};
        BOOST_CHECK_MESSAGE(inferred.find(",{pk(") != std::string::npos, inferred);
    }
    // Without spend data a v3 output is only an address.
    FlatSigningProvider empty;
    const auto unknown{InferDescriptor(V3Script(uint256::ONE, XOnlyPubKey{FixedKey(0x51).GetPubKey()}), empty)};
    BOOST_CHECK_MESSAGE(unknown->ToString().starts_with("addr("), unknown->ToString());
    BOOST_CHECK(!unknown->IsSolvable());
}

BOOST_AUTO_TEST_CASE(qrh3_signing)
{
    const CExtKey master{MasterKey(0x06)};
    const std::string xprv{EncodeExtKey(master)}, xpub{EncodeExtPubKey(master.Neuter())};
    const std::string unspendable{HexStr(XOnlyPubKey::NUMS_H)};
    const std::string other{XOnlyHex(FixedKey(0x61).GetPubKey())};
    std::vector<Bytes> stack;

    // Key path: [signature] [opening].
    {
        FlatSigningProvider keys, out;
        const auto desc{ParseOne("qrh3(" + xprv + "/0/*)", keys)};
        const CScript script{ExpandAt(*desc, 3, keys, out)};
        // Without the private key nothing is signed.
        BOOST_CHECK(!SignAndVerify(script, out, stack));
        desc->ExpandPrivate(3, keys, out);
        BOOST_REQUIRE(SignAndVerify(script, out, stack));
        BOOST_REQUIRE_EQUAL(stack.size(), 2U);
        BOOST_CHECK_EQUAL(stack[0].size(), 64U);
        QRH3SpendData spenddata;
        BOOST_REQUIRE(out.GetQRH3SpendData(CommitmentOf(script), spenddata));
        BOOST_CHECK(!spenddata.script_root.IsNull());
        BOOST_CHECK(stack[1] == spenddata.Opening(truenorth::QRH3_SPEND_KEY_PATH));
        BOOST_CHECK_EQUAL(stack[1].size(), 66U);
        BOOST_CHECK_EQUAL(stack[1][0], truenorth::QRH_SCHEME_SCHNORR);
        BOOST_CHECK_EQUAL(stack[1][1], truenorth::QRH3_SPEND_KEY_PATH);
        // The size the wallet budgets for covers what it signs.
        BOOST_CHECK_LE(static_cast<int64_t>(GetSerializeSize(stack)) - 1, KEY_PATH_SATISFACTION);
    }

    // Script path: [signature] [script] [control] [opening]. The committed
    // key cannot sign, and of the two leaves only one has a private key.
    {
        FlatSigningProvider keys, out;
        const auto desc{ParseOne("qrh3(" + unspendable + ",{pk(" + other + "),pk(" + xprv + "/1/*)})", keys)};
        const CScript script{ExpandAt(*desc, 0, keys, out)};
        BOOST_CHECK(!SignAndVerify(script, out, stack));
        desc->ExpandPrivate(0, keys, out);
        BOOST_REQUIRE(SignAndVerify(script, out, stack));
        BOOST_REQUIRE_EQUAL(stack.size(), 4U);
        BOOST_CHECK_EQUAL(stack[0].size(), 64U);
        CExtKey branch, child;
        BOOST_REQUIRE(master.Derive(branch, 1));
        BOOST_REQUIRE(branch.Derive(child, 0));
        BOOST_CHECK(CScript(stack[1].begin(), stack[1].end()) == (CScript() << ToByteVector(XOnlyPubKey{child.key.GetPubKey()}) << OP_CHECKSIG));
        BOOST_CHECK_EQUAL(stack[2].size(), 33U);
        BOOST_CHECK_EQUAL(stack[2][0], truenorth::QRH3_LEAF_TAPSCRIPT);
        QRH3SpendData spenddata;
        BOOST_REQUIRE(out.GetQRH3SpendData(CommitmentOf(script), spenddata));
        BOOST_CHECK(stack[3] == spenddata.Opening(truenorth::QRH3_SPEND_SCRIPT_PATH));
        BOOST_CHECK_EQUAL(stack[3][1], truenorth::QRH3_SPEND_SCRIPT_PATH);
        // The opening carries the hash of the committed key, not the key.
        BOOST_CHECK_EQUAL(stack[3].size(), truenorth::QRH3_SCRIPT_PATH_OPENING_SIZE);
        const uint256 key_hash{KeyHash(XOnlyPubKey::NUMS_H)};
        BOOST_CHECK(Bytes(stack[3].begin() + 34, stack[3].end()) == Bytes(key_hash.begin(), key_hash.end()));
        // The size the wallet budgets for is a script path's, since nobody
        // can sign for H: a signature, the script, a control block of one
        // node and the opening, each with its length prefix.
        const int64_t budget{(1 + 65) + (1 + 34) + (1 + 33) + (1 + 66)};
        BOOST_CHECK(desc->MaxSatisfactionWeight(true) == budget);
        BOOST_CHECK(desc->MaxSatisfactionElems() == 4);
        BOOST_CHECK_LE(static_cast<int64_t>(GetSerializeSize(stack)) - 1, budget);
        BOOST_CHECK_GT(static_cast<int64_t>(GetSerializeSize(stack)) - 1, KEY_PATH_SATISFACTION);
        // The descriptor the wallet infers for the coin gives the same.
        const auto inferred{InferDescriptor(script, out)};
        BOOST_CHECK(inferred->MaxSatisfactionWeight(true) == budget);
        BOOST_CHECK(inferred->MaxSatisfactionElems() == 4);
    }

    // A leaf that needs two signatures (BIP-342's OP_CHECKSIGADD).
    {
        FlatSigningProvider keys, out;
        const auto desc{ParseOne("qrh3(" + unspendable + ",multi_a(2," + xprv + "/6/*," + xprv + "/7/*))", keys)};
        const CScript script{ExpandAt(*desc, 0, keys, out)};
        desc->ExpandPrivate(0, keys, out);
        BOOST_REQUIRE(SignAndVerify(script, out, stack));
        // Two signatures, the script, a control block without a path (the
        // tree is this one leaf) and the opening.
        BOOST_REQUIRE_EQUAL(stack.size(), 5U);
        BOOST_CHECK_EQUAL(stack[0].size(), 64U);
        BOOST_CHECK_EQUAL(stack[1].size(), 64U);
        BOOST_CHECK(stack[3] == Bytes{truenorth::QRH3_LEAF_TAPSCRIPT});
        // Two signatures, the 70-byte script, a one-byte control block and
        // the opening.
        const int64_t budget{2 * (1 + 65) + (1 + 70) + (1 + 1) + (1 + 66)};
        BOOST_CHECK_EQUAL(stack[2].size(), 70U);
        BOOST_CHECK(desc->MaxSatisfactionWeight(true) == budget);
        BOOST_CHECK(desc->MaxSatisfactionElems() == 5);
        BOOST_CHECK_LE(static_cast<int64_t>(GetSerializeSize(stack)) - 1, budget);
    }

    // When the committed key can sign, the key path is used although a leaf
    // could be satisfied too.
    {
        FlatSigningProvider keys, out;
        const auto desc{ParseOne("qrh3(" + xprv + "/2/*,pk(" + xprv + "/3/*))", keys)};
        const CScript script{ExpandAt(*desc, 0, keys, out)};
        desc->ExpandPrivate(0, keys, out);
        BOOST_REQUIRE(SignAndVerify(script, out, stack));
        BOOST_CHECK_EQUAL(stack.size(), 2U);
        // And the key path is what the wallet budgets for.
        BOOST_CHECK(desc->MaxSatisfactionWeight(true) == KEY_PATH_SATISFACTION);
        BOOST_CHECK(desc->MaxSatisfactionElems() == 2);
    }

    // rawqrh3() signs by key path, with the root it was given.
    {
        const std::string root_hex(64, 'b');
        FlatSigningProvider keys, out;
        const auto desc{ParseOne("rawqrh3(" + xprv + "/4/*," + root_hex + ")", keys)};
        const CScript script{ExpandAt(*desc, 0, keys, out)};
        desc->ExpandPrivate(0, keys, out);
        BOOST_REQUIRE(SignAndVerify(script, out, stack));
        BOOST_REQUIRE_EQUAL(stack.size(), 2U);
        BOOST_CHECK(Bytes(stack[1].begin() + 2, stack[1].begin() + 34) == Bytes(32, 0xbb));
    }

    // A descriptor inferred from a wallet's own coin signs the same way.
    {
        FlatSigningProvider keys, out, inferred_out;
        const auto desc{ParseOne("qrh3(" + xprv + "/5/*)", keys)};
        const CScript script{ExpandAt(*desc, 1, keys, out)};
        desc->ExpandPrivate(1, keys, out);
        const auto inferred{InferDescriptor(script, out)};
        BOOST_CHECK(ExpandAt(*inferred, 0, out, inferred_out) == script);
        inferred->ExpandPrivate(0, out, inferred_out);
        BOOST_REQUIRE(SignAndVerify(script, inferred_out, stack));
        BOOST_CHECK_EQUAL(stack.size(), 2U);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_satisfaction_size)
{
    // What the wallet budgets for a v3 input. With the unspendable key H
    // there is no key path, so it is the largest leaf: its inputs, its
    // script, the control block of 1 + 32 * depth bytes and the 66-byte
    // opening, each with its length prefix. With any other key it is the
    // key path, whether or not there is a tree.
    const std::string unspendable{HexStr(XOnlyPubKey::NUMS_H)};
    const std::string key{XOnlyHex(FixedKey(0x71).GetPubKey())};
    const auto pk = [](unsigned char fill) { return "pk(" + XOnlyHex(FixedKey(fill).GetPubKey()) + ")"; };
    const std::string multi{"multi_a(2," + XOnlyHex(FixedKey(0x74).GetPubKey()) + "," + XOnlyHex(FixedKey(0x75).GetPubKey()) + "," + XOnlyHex(FixedKey(0x76).GetPubKey()) + ")"};
    const int64_t opening{1 + 66};
    const int64_t pk_inputs{1 + 65}, pk_script{1 + 34};
    // Two signatures and an empty element; three keys, the threshold and
    // OP_NUMEQUAL.
    const int64_t multi_inputs{2 * (1 + 65) + 1}, multi_script{1 + 104};

    // A chain of nine leaves, the last two at depth 8: their control blocks
    // are 257 bytes, whose length takes three bytes.
    std::string chain{pk(0x80)};
    for (unsigned char i{1}; i <= 8; ++i)
        chain = "{" + pk(0x80 + i) + "," + chain + "}";

    const std::vector<std::tuple<std::string, int64_t, int64_t>> cases{
        // No tree: the key path, though nobody can sign for H.
        {"qrh3(" + unspendable + ")", KEY_PATH_SATISFACTION, 2},
        {"qrh3(" + unspendable + "," + pk(0x72) + ")", pk_inputs + pk_script + (1 + 1) + opening, 4},
        {"qrh3(" + unspendable + ",{" + pk(0x72) + "," + pk(0x73) + "})", pk_inputs + pk_script + (1 + 33) + opening, 4},
        // The largest leaf, here the deepest one.
        {"qrh3(" + unspendable + ",{" + pk(0x72) + ",{" + pk(0x73) + "," + multi + "}})", multi_inputs + multi_script + (1 + 65) + opening, 6},
        // The largest leaf is not always the deepest: multi_a at depth 1
        // against pk() at depth 2.
        {"qrh3(" + unspendable + ",{" + multi + ",{" + pk(0x72) + "," + pk(0x73) + "}})", multi_inputs + multi_script + (1 + 33) + opening, 6},
        {"qrh3(" + unspendable + "," + chain + ")", pk_inputs + pk_script + (3 + 257) + opening, 4},
        // Another key is assumed able to sign.
        {"qrh3(" + key + ")", KEY_PATH_SATISFACTION, 2},
        {"qrh3(" + key + ",{" + pk(0x72) + "," + multi + "})", KEY_PATH_SATISFACTION, 2},
        {"rawqrh3(" + unspendable + "," + std::string(64, 'c') + ")", KEY_PATH_SATISFACTION, 2},
    };
    for (const auto& [str, weight, elems] : cases) {
        FlatSigningProvider keys, out;
        const auto desc{ParseOne(str, keys)};
        BOOST_CHECK_MESSAGE(desc->MaxSatisfactionWeight(true) == weight, str << ": " << desc->MaxSatisfactionWeight(true).value_or(-1) << " != " << weight);
        BOOST_CHECK_MESSAGE(desc->MaxSatisfactionElems() == elems, str << ": " << desc->MaxSatisfactionElems().value_or(-1) << " != " << elems);
        // The wallet sizes a coin from the descriptor it infers for it.
        const CScript script{ExpandAt(*desc, 0, keys, out)};
        const auto inferred{InferDescriptor(script, out)};
        BOOST_CHECK_MESSAGE(inferred->MaxSatisfactionWeight(true) == weight, "inferred " << inferred->ToString());
        BOOST_CHECK_MESSAGE(inferred->MaxSatisfactionElems() == elems, "inferred " << inferred->ToString());
    }

    // A miniscript leaf: a signature and a relative lock time.
    {
        FlatSigningProvider keys, out;
        const auto desc{ParseOne("qrh3(" + unspendable + ",and_v(v:" + pk(0x72) + ",older(10)))", keys)};
        const CScript script{ExpandAt(*desc, 0, keys, out)};
        QRH3SpendData spenddata;
        BOOST_REQUIRE(out.GetQRH3SpendData(CommitmentOf(script), spenddata));
        BOOST_REQUIRE(spenddata.tree);
        const auto scripts{spenddata.tree->GetSpendData().scripts};
        BOOST_REQUIRE_EQUAL(scripts.size(), 1U);
        const int64_t leaf_script_size{static_cast<int64_t>(scripts.begin()->first.first.size())};
        BOOST_CHECK(desc->MaxSatisfactionWeight(true) == (1 + 65) + (1 + leaf_script_size) + (1 + 1) + opening);
        BOOST_CHECK(desc->MaxSatisfactionElems() == 4);
    }

    // An extended key that holds H gives keys nobody can sign for either,
    // but the descriptor inferred for a coin names only the derived key: the
    // key path is assumed, as for any key but H itself.
    {
        CExtPubKey holder{};
        holder.chaincode = uint256{0x5a};
        holder.pubkey = XOnlyPubKey::NUMS_H.GetEvenCorrespondingCPubKey();
        FlatSigningProvider keys;
        const auto desc{ParseOne("qrh3(" + EncodeExtPubKey(holder) + "/0/*," + pk(0x72) + ")", keys)};
        BOOST_CHECK(desc->MaxSatisfactionWeight(true) == KEY_PATH_SATISFACTION);
        BOOST_CHECK(desc->MaxSatisfactionElems() == 2);
    }
}

BOOST_AUTO_TEST_SUITE_END()
