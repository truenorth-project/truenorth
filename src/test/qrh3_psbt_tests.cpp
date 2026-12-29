// Copyright (c) 2026 The TrueNorth developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

// The PSBT fields for P2QRH v3 (doc/p2qrh-v3.md): what an updater that holds
// a descriptor writes, that a signer holding only a private key and a
// finalizer holding nothing can do the rest from the PSBT, and how the
// fields are encoded.

#include <consensus/amount.h>
#include <hash.h>
#include <key.h>
#include <key_io.h>
#include <primitives/transaction.h>
#include <psbt.h>
#include <pubkey.h>
#include <script/descriptor.h>
#include <script/interpreter.h>
#include <script/script.h>
#include <script/script_error.h>
#include <script/sign.h>
#include <script/signingprovider.h>
#include <streams.h>
#include <test/util/setup_common.h>
#include <truenorth/qrh.h>
#include <uint256.h>
#include <util/strencodings.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ios>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<unsigned char>;
using Fields = std::vector<std::pair<Bytes, Bytes>>;

constexpr unsigned int CONSENSUS_FLAGS{SCRIPT_VERIFY_P2SH | SCRIPT_VERIFY_WITNESS | SCRIPT_VERIFY_TAPROOT |
                                       SCRIPT_VERIFY_QRH | SCRIPT_VERIFY_QRH3};
constexpr CAmount AMOUNT{50'000};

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

CExtKey Child(const CExtKey& master, uint32_t branch, uint32_t index)
{
    CExtKey at_branch, child;
    BOOST_REQUIRE(master.Derive(at_branch, branch));
    BOOST_REQUIRE(at_branch.Derive(child, index));
    return child;
}

std::unique_ptr<Descriptor> ParseOne(const std::string& str, FlatSigningProvider& keys)
{
    std::string error;
    auto parsed{Parse(str, keys, error)};
    BOOST_REQUIRE_MESSAGE(parsed.size() == 1, str + ": " + error);
    return std::move(parsed[0]);
}

CScript ExpandAt(const Descriptor& desc, int pos, const FlatSigningProvider& keys, FlatSigningProvider& out)
{
    std::vector<CScript> scripts;
    BOOST_REQUIRE(desc.Expand(pos, keys, scripts, out));
    BOOST_REQUIRE_EQUAL(scripts.size(), 1U);
    return scripts[0];
}

QRH3SpendData SpendDataOf(const CScript& script, const FlatSigningProvider& provider)
{
    BOOST_REQUIRE_EQUAL(script.size(), 34U);
    QRH3SpendData spenddata;
    BOOST_REQUIRE(provider.GetQRH3SpendData(uint256{std::span<const unsigned char>{script}.subspan(2)}, spenddata));
    return spenddata;
}

//! The scriptPubKey an opening field stands for, written out from the
//! specification. This is the check a signer makes before it trusts the
//! field: the result must be the script of the output spent or created.
CScript ScriptOfOpening(const Bytes& opening)
{
    BOOST_REQUIRE_GT(opening.size(), 34U);
    HashWriter key_hasher{TaggedHash("TrueNorth/QRH/v3/Key")};
    key_hasher.write(std::as_bytes(std::span{opening}.subspan(34)));
    HashWriter hasher{TaggedHash("TrueNorth/QRH/v3")};
    hasher << opening[0];
    hasher.write(std::as_bytes(std::span{opening}.subspan(2, 32)));
    hasher << key_hasher.GetSHA256();
    return CScript() << OP_3 << ToByteVector(hasher.GetSHA256());
}

//! The key of a TrueNorth PSBT field, written out from the specification:
//! the proprietary type, the identifier with its length, the subtype, and
//! the key data.
Bytes FieldKey(uint8_t subtype, const Bytes& keydata = {}, const std::string& identifier = "truenorth")
{
    Bytes key{0xfc, static_cast<unsigned char>(identifier.size())};
    key.insert(key.end(), identifier.begin(), identifier.end());
    key.push_back(subtype);
    key.insert(key.end(), keydata.begin(), keydata.end());
    return key;
}

//! Parse an input or output map made of the given fields. With check_bytes,
//! also require that it is written back as it was read.
template <typename Map>
Map ParseMap(const Fields& fields, bool check_bytes = true)
{
    DataStream stream;
    for (const auto& [key, value] : fields) {
        stream << key << value;
    }
    stream << uint8_t{0};
    const std::string bytes{stream.str()};
    Map map;
    stream >> map;
    if (check_bytes) {
        DataStream again;
        again << map;
        BOOST_CHECK_EQUAL(HexStr(again.str()), HexStr(bytes));
    }
    return map;
}

template <typename T>
std::string Serialized(const T& obj)
{
    DataStream stream;
    stream << obj;
    return stream.str();
}

//! Whether a serialized map holds this field, key and value each with its
//! length.
template <typename Map>
bool HasField(const Map& map, const Bytes& key, const Bytes& value)
{
    DataStream field;
    field << key << value;
    return Serialized(map).find(field.str()) != std::string::npos;
}

//! A PSBT spending one output, of AMOUNT, to the given scripts.
PartiallySignedTransaction MakePSBT(const CScript& spent, const std::vector<CScript>& outputs)
{
    CMutableTransaction tx;
    tx.vin.emplace_back(COutPoint{Txid::FromUint256(uint256::ONE), 0});
    for (const auto& script : outputs) {
        tx.vout.emplace_back((AMOUNT - 1'000) / static_cast<CAmount>(outputs.size()), script);
    }
    PartiallySignedTransaction psbt{tx};
    psbt.inputs[0].witness_utxo = CTxOut{AMOUNT, spent};
    return psbt;
}

//! Write a PSBT and read it back, as it passes from one party to the next.
PartiallySignedTransaction Passed(const PartiallySignedTransaction& psbt)
{
    DataStream stream;
    stream << psbt;
    const std::string bytes{stream.str()};
    PartiallySignedTransaction decoded;
    stream >> decoded;
    BOOST_CHECK_EQUAL(HexStr(Serialized(decoded)), HexStr(bytes));
    return decoded;
}

//! What an updater does for the wallet: record what it knows about the
//! input and the outputs, without signing.
void Update(PartiallySignedTransaction& psbt, const FlatSigningProvider& provider, bool hide_origin = false)
{
    const HidingSigningProvider hiding{&provider, /*hide_secret=*/true, hide_origin};
    const PrecomputedTransactionData txdata{PrecomputePSBTData(psbt)};
    BOOST_CHECK(SignPSBTInput(hiding, psbt, 0, &txdata, std::nullopt, nullptr, /*finalize=*/false) == PSBTError::INCOMPLETE);
    for (size_t i{0}; i < psbt.outputs.size(); ++i) {
        UpdatePSBTOutput(hiding, psbt, i);
    }
}

PSBTError Sign(PartiallySignedTransaction& psbt, const SigningProvider& provider)
{
    const PrecomputedTransactionData txdata{PrecomputePSBTData(psbt)};
    return SignPSBTInput(provider, psbt, 0, &txdata, std::nullopt, nullptr, /*finalize=*/false);
}

//! Finalize with nothing but the PSBT, extract the transaction, and verify
//! its input under the consensus flags alone.
bool FinalizeAndVerify(PartiallySignedTransaction psbt, std::vector<Bytes>& stack)
{
    const CTxOut spent{psbt.inputs[0].witness_utxo};
    CMutableTransaction tx;
    if (!FinalizeAndExtractPSBT(psbt, tx)) return false;
    stack = tx.vin[0].scriptWitness.stack;
    PrecomputedTransactionData txdata;
    txdata.Init(tx, {spent}, /*force=*/true);
    ScriptError err;
    const bool valid{VerifyScript(CScript(), spent.scriptPubKey, &tx.vin[0].scriptWitness, CONSENSUS_FLAGS,
                                  MutableTransactionSignatureChecker{&tx, 0, spent.nValue, txdata, MissingDataBehavior::ASSERT_FAIL}, &err)};
    BOOST_CHECK_MESSAGE(valid, ScriptErrorString(err));
    return valid;
}

bool OriginIs(const KeyOriginInfo& origin, const CExtKey& master, const std::vector<uint32_t>& path)
{
    const CKeyID id{master.key.GetPubKey().GetID()};
    return std::equal(std::begin(origin.fingerprint), std::end(origin.fingerprint), id.begin()) && origin.path == path;
}

} // namespace

BOOST_FIXTURE_TEST_SUITE(qrh3_psbt_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(qrh3_psbt_key_path)
{
    const CExtKey master{MasterKey(0x31)};
    const std::string xpub{EncodeExtPubKey(master.Neuter())};

    // The updater holds the descriptor, with public keys only.
    FlatSigningProvider keys, updater;
    const auto desc{ParseOne("qrh3(" + xpub + "/0/*)", keys)};
    const CScript spent{ExpandAt(*desc, 4, keys, updater)};
    const CScript change{ExpandAt(*desc, 9, keys, updater)};
    const CScript payee{CScript() << OP_3 << Bytes(32, 0x77)}; // someone else's v3 output
    const QRH3SpendData spent_data{SpendDataOf(spent, updater)}, change_data{SpendDataOf(change, updater)};
    const Bytes opening{spent_data.Opening(truenorth::QRH3_SPEND_KEY_PATH)};

    PartiallySignedTransaction psbt{MakePSBT(spent, {payee, change})};
    Update(psbt, updater);

    // The input: the opening and where the committed key comes from. The
    // BIP-371 fields whose meaning differs in v3 stay empty.
    {
        const PSBTInput& in{psbt.inputs[0]};
        BOOST_CHECK(in.m_qrh3_opening == opening);
        BOOST_CHECK(ScriptOfOpening(in.m_qrh3_opening) == spent);
        BOOST_CHECK(in.m_qrh3_scripts.empty());
        BOOST_CHECK(in.m_tap_key_sig.empty());
        BOOST_CHECK(in.m_tap_internal_key.IsNull());
        BOOST_CHECK(in.m_tap_merkle_root.IsNull());
        BOOST_CHECK(in.m_tap_scripts.empty());
        BOOST_CHECK(in.hd_keypaths.empty());
        BOOST_REQUIRE_EQUAL(in.m_tap_bip32_paths.size(), 1U);
        const auto& [leaf_hashes, origin]{in.m_tap_bip32_paths.at(spent_data.pubkey)};
        BOOST_CHECK(leaf_hashes.empty());
        BOOST_CHECK(OriginIs(origin, master, {0, 4}));
        BOOST_CHECK(HasField(in, FieldKey(0x00), opening));
    }
    // The outputs: nothing for the payee, the same two things for the change.
    {
        BOOST_CHECK(psbt.outputs[0].m_qrh3_opening.empty());
        BOOST_CHECK(psbt.outputs[0].m_tap_bip32_paths.empty());
        const PSBTOutput& out{psbt.outputs[1]};
        BOOST_CHECK(out.m_qrh3_opening == change_data.Opening(truenorth::QRH3_SPEND_KEY_PATH));
        BOOST_CHECK(ScriptOfOpening(out.m_qrh3_opening) == change);
        BOOST_CHECK(out.m_tap_internal_key.IsNull());
        BOOST_CHECK(out.m_tap_tree.empty());
        BOOST_REQUIRE_EQUAL(out.m_tap_bip32_paths.size(), 1U);
        const auto& [leaf_hashes, origin]{out.m_tap_bip32_paths.at(change_data.pubkey)};
        BOOST_CHECK(leaf_hashes.empty());
        BOOST_CHECK(OriginIs(origin, master, {0, 9}));
        BOOST_CHECK(HasField(out, FieldKey(0x00), out.m_qrh3_opening));
    }
    // An updater asked to leave key origins out still gives the openings.
    {
        PartiallySignedTransaction bare{MakePSBT(spent, {payee, change})};
        Update(bare, updater, /*hide_origin=*/true);
        BOOST_CHECK(bare.inputs[0].m_qrh3_opening == opening);
        BOOST_CHECK(bare.inputs[0].m_tap_bip32_paths.empty());
        BOOST_CHECK(!bare.outputs[1].m_qrh3_opening.empty());
        BOOST_CHECK(bare.outputs[1].m_tap_bip32_paths.empty());
    }
    // An updater that holds the descriptor replaces an opening that is not
    // this output's.
    {
        PartiallySignedTransaction other{MakePSBT(spent, {payee, change})};
        other.inputs[0].m_qrh3_opening = change_data.Opening(truenorth::QRH3_SPEND_KEY_PATH);
        Update(other, updater);
        BOOST_CHECK(other.inputs[0].m_qrh3_opening == opening);
    }

    psbt = Passed(psbt);

    // The signer holds one private key and no descriptor.
    const CExtKey child{Child(master, 0, 4)};
    FlatSigningProvider signer;
    signer.keys.emplace(child.key.GetPubKey().GetID(), child.key);

    // Without the opening it has nothing to go by.
    {
        PartiallySignedTransaction stripped{psbt};
        stripped.inputs[0].m_qrh3_opening.clear();
        BOOST_CHECK(Sign(stripped, signer) == PSBTError::INCOMPLETE);
        BOOST_CHECK(stripped.inputs[0].m_tap_key_sig.empty());
    }
    // It does not use an opening that is not the opening of the output
    // spent: one of another output, or one with a bit changed in the scheme,
    // the script root or the key.
    {
        std::vector<Bytes> wrong_openings{change_data.Opening(truenorth::QRH3_SPEND_KEY_PATH)};
        for (const size_t pos : {size_t{0}, size_t{2}, size_t{33}, size_t{34}, size_t{65}}) {
            wrong_openings.push_back(opening);
            wrong_openings.back()[pos] ^= 0x01;
        }
        for (const Bytes& wrong_opening : wrong_openings) {
            PartiallySignedTransaction wrong{psbt};
            wrong.inputs[0].m_qrh3_opening = wrong_opening;
            BOOST_CHECK(Sign(wrong, signer) == PSBTError::INCOMPLETE);
            BOOST_CHECK(wrong.inputs[0].m_tap_key_sig.empty());
            // The field is left as it came.
            BOOST_CHECK(wrong.inputs[0].m_qrh3_opening == wrong_opening);
            std::vector<Bytes> stack;
            BOOST_CHECK(!FinalizeAndVerify(wrong, stack));
        }
    }
    // An opening for a scheme this implementation has no keys for is carried
    // along untouched.
    {
        Bytes unknown_scheme{0x02, truenorth::QRH3_SPEND_KEY_PATH};
        unknown_scheme.resize(34 + 1312, 0x5a);
        PartiallySignedTransaction other{psbt};
        other.inputs[0].m_qrh3_opening = unknown_scheme;
        other.outputs[1].m_qrh3_opening = unknown_scheme;
        BOOST_CHECK(Sign(other, signer) == PSBTError::INCOMPLETE);
        UpdatePSBTOutput(signer, other, 1);
        other = Passed(other);
        BOOST_CHECK(other.inputs[0].m_qrh3_opening == unknown_scheme);
        BOOST_CHECK(other.outputs[1].m_qrh3_opening == unknown_scheme);
        BOOST_CHECK(other.inputs[0].m_tap_key_sig.empty());
    }
    // Another key does not sign.
    {
        FlatSigningProvider stranger;
        const CExtKey sibling{Child(master, 0, 5)};
        stranger.keys.emplace(sibling.key.GetPubKey().GetID(), sibling.key);
        PartiallySignedTransaction unsigned_psbt{psbt};
        BOOST_CHECK(Sign(unsigned_psbt, stranger) == PSBTError::INCOMPLETE);
        BOOST_CHECK(unsigned_psbt.inputs[0].m_tap_key_sig.empty());
    }

    // From the PSBT alone: a signature in BIP-371's key path signature
    // field, by the committed key as it is, and no final witness yet.
    BOOST_CHECK(Sign(psbt, signer) == PSBTError::OK);
    BOOST_CHECK_EQUAL(psbt.inputs[0].m_tap_key_sig.size(), 64U);
    BOOST_CHECK(psbt.inputs[0].final_script_witness.IsNull());
    BOOST_CHECK(psbt.inputs[0].m_qrh3_opening == opening);
    {
        // The key is not tweaked, and the message is BIP-341's for the key
        // path with SIGHASH_DEFAULT.
        const CMutableTransaction& tx{*psbt.tx};
        PrecomputedTransactionData txdata;
        txdata.Init(tx, {psbt.inputs[0].witness_utxo}, /*force=*/true);
        ScriptExecutionData execdata;
        execdata.m_annex_init = true;
        execdata.m_annex_present = false;
        uint256 sighash;
        BOOST_REQUIRE(SignatureHashSchnorr(sighash, execdata, tx, 0, SIGHASH_DEFAULT, SigVersion::TAPROOT, txdata, MissingDataBehavior::FAIL));
        BOOST_CHECK(spent_data.pubkey.VerifySchnorr(sighash, psbt.inputs[0].m_tap_key_sig));
        BOOST_CHECK(spent_data.pubkey == XOnlyPubKey{child.key.GetPubKey()});
    }

    psbt = Passed(psbt);

    // The finalizer holds nothing: the witness is the signature and the
    // opening from the PSBT.
    std::vector<Bytes> stack;
    BOOST_REQUIRE(FinalizeAndVerify(psbt, stack));
    BOOST_REQUIRE_EQUAL(stack.size(), 2U);
    BOOST_CHECK(stack[0] == psbt.inputs[0].m_tap_key_sig);
    BOOST_CHECK(stack[1] == opening);

    // Once final, the input no longer carries the fields.
    {
        PartiallySignedTransaction final_psbt{psbt};
        BOOST_REQUIRE(FinalizePSBT(final_psbt));
        BOOST_CHECK(!HasField(final_psbt.inputs[0], FieldKey(0x00), opening));
        BOOST_CHECK(!final_psbt.inputs[0].final_script_witness.IsNull());
    }
}

BOOST_AUTO_TEST_CASE(qrh3_psbt_script_path)
{
    const CExtKey master{MasterKey(0x32)};
    const std::string xpub{EncodeExtPubKey(master.Neuter())};
    const std::string unspendable{HexStr(XOnlyPubKey::NUMS_H)};
    const std::string other{HexStr(XOnlyPubKey{FixedKey(0x62).GetPubKey()})};

    // The committed key cannot sign. Of the two leaves, one is a key with a
    // derivation path.
    FlatSigningProvider keys, updater;
    const auto desc{ParseOne("qrh3(" + unspendable + ",{pk(" + other + "),pk(" + xpub + "/1/*)})", keys)};
    const CScript spent{ExpandAt(*desc, 2, keys, updater)};
    const CScript change{ExpandAt(*desc, 3, keys, updater)};
    const QRH3SpendData spent_data{SpendDataOf(spent, updater)}, change_data{SpendDataOf(change, updater)};
    const Bytes opening{spent_data.Opening(truenorth::QRH3_SPEND_KEY_PATH)};

    const CExtKey child{Child(master, 1, 2)};
    const XOnlyPubKey leaf_key{child.key.GetPubKey()};
    const CScript leaf_cscript{CScript() << ToByteVector(leaf_key) << OP_CHECKSIG};
    const Bytes leaf_script{leaf_cscript.begin(), leaf_cscript.end()};
    const uint256 leaf_hash{ComputeTapleafHash(truenorth::QRH3_LEAF_TAPSCRIPT, leaf_script)};

    PartiallySignedTransaction psbt{MakePSBT(spent, {change})};
    Update(psbt, updater);

    // The input: the opening, with the committed key as it is; every leaf
    // with a control block in the v3 format (the leaf version and the path,
    // without a key); and where the leaf key comes from.
    {
        const PSBTInput& in{psbt.inputs[0]};
        BOOST_CHECK(in.m_qrh3_opening == opening);
        BOOST_CHECK(ScriptOfOpening(in.m_qrh3_opening) == spent);
        BOOST_CHECK(Bytes(opening.begin() + 34, opening.end()) == ToByteVector(XOnlyPubKey::NUMS_H));
        BOOST_CHECK(in.m_tap_scripts.empty());
        BOOST_CHECK(in.m_tap_internal_key.IsNull());
        BOOST_CHECK(in.m_tap_merkle_root.IsNull());
        BOOST_REQUIRE_EQUAL(in.m_qrh3_scripts.size(), 2U);
        for (const auto& [leaf, control_blocks] : in.m_qrh3_scripts) {
            BOOST_CHECK_EQUAL(leaf.second, truenorth::QRH3_LEAF_TAPSCRIPT);
            BOOST_REQUIRE_EQUAL(control_blocks.size(), 1U);
            const Bytes& control{*control_blocks.begin()};
            BOOST_CHECK_EQUAL(control.size(), 33U);
            BOOST_CHECK_EQUAL(control[0], truenorth::QRH3_LEAF_TAPSCRIPT);
            BOOST_CHECK(ComputeQRH3ScriptRoot(control, ComputeTapleafHash(control[0], leaf.first)) == spent_data.script_root);
            // On the wire: the control block in the key, the script alone
            // as the value.
            BOOST_CHECK(HasField(in, FieldKey(0x01, control), leaf.first));
        }
        BOOST_CHECK(in.m_qrh3_scripts.contains({leaf_script, truenorth::QRH3_LEAF_TAPSCRIPT}));
        // Three keys, as BIP-371 lists them for Taproot: the committed key
        // with no leaf hashes, and each leaf key with its leaf. A key given
        // without an origin is its own master, with an empty path.
        BOOST_REQUIRE_EQUAL(in.m_tap_bip32_paths.size(), 3U);
        const auto& [leaf_hashes, origin]{in.m_tap_bip32_paths.at(leaf_key)};
        BOOST_CHECK(leaf_hashes == std::set<uint256>{leaf_hash});
        BOOST_CHECK(OriginIs(origin, master, {1, 2}));
        BOOST_CHECK(in.m_tap_bip32_paths.at(XOnlyPubKey::NUMS_H).first.empty());
        BOOST_CHECK(in.m_tap_bip32_paths.at(XOnlyPubKey::NUMS_H).second.path.empty());
        BOOST_CHECK_EQUAL(in.m_tap_bip32_paths.at(XOnlyPubKey{FixedKey(0x62).GetPubKey()}).first.size(), 1U);
    }
    // The output: the opening, and the tree in BIP-371's tree field, from
    // which a signer computes the script root again.
    {
        const PSBTOutput& out{psbt.outputs[0]};
        BOOST_CHECK(out.m_qrh3_opening == change_data.Opening(truenorth::QRH3_SPEND_KEY_PATH));
        BOOST_CHECK(ScriptOfOpening(out.m_qrh3_opening) == change);
        BOOST_CHECK(out.m_tap_internal_key.IsNull());
        BOOST_REQUIRE_EQUAL(out.m_tap_tree.size(), 2U);
        TaprootBuilder builder;
        for (const auto& [depth, leaf_ver, script] : out.m_tap_tree) {
            BOOST_CHECK_EQUAL(depth, 1);
            BOOST_CHECK_EQUAL(leaf_ver, truenorth::QRH3_LEAF_TAPSCRIPT);
            builder.Add(depth, script, leaf_ver);
        }
        BOOST_REQUIRE(builder.IsComplete());
        builder.Finalize(XOnlyPubKey::NUMS_H);
        BOOST_CHECK(builder.GetSpendData().merkle_root == change_data.script_root);
        BOOST_REQUIRE_EQUAL(out.m_tap_bip32_paths.size(), 3U);
        const auto& [leaf_hashes, origin]{out.m_tap_bip32_paths.at(XOnlyPubKey{Child(master, 1, 3).key.GetPubKey()})};
        BOOST_CHECK_EQUAL(leaf_hashes.size(), 1U);
        BOOST_CHECK(OriginIs(origin, master, {1, 3}));
        BOOST_CHECK(out.m_tap_bip32_paths.at(XOnlyPubKey::NUMS_H).first.empty());
    }
    // A party that holds nothing reads the output's tree back with its
    // opening, and drops a tree that is not the one the opening commits to.
    {
        SignatureData sigdata;
        psbt.outputs[0].FillSignatureData(sigdata);
        BOOST_REQUIRE(sigdata.qrh3_spenddata);
        BOOST_CHECK(sigdata.qrh3_spenddata->tree.has_value());
        BOOST_CHECK(sigdata.qrh3_spenddata->Commitment() == change_data.Commitment());

        PSBTOutput other_tree{psbt.outputs[0]};
        std::get<2>(other_tree.m_tap_tree[0]).push_back(OP_NOP);
        SignatureData other_sigdata;
        other_tree.FillSignatureData(other_sigdata);
        BOOST_REQUIRE(other_sigdata.qrh3_spenddata);
        BOOST_CHECK(!other_sigdata.qrh3_spenddata->tree.has_value());
    }

    psbt = Passed(psbt);

    // Two control blocks that do not lead to the script root, both shorter
    // than the real one, and one with another leaf version. The signer and
    // the finalizer pass over them.
    const std::pair<Bytes, int> leaf{leaf_script, truenorth::QRH3_LEAF_TAPSCRIPT};
    psbt.inputs[0].m_qrh3_scripts[leaf].insert(Bytes{truenorth::QRH3_LEAF_TAPSCRIPT});
    psbt.inputs[0].m_qrh3_scripts[{leaf_script, 0xc2}].insert(Bytes{0xc2});
    psbt = Passed(psbt);
    BOOST_CHECK_EQUAL(psbt.inputs[0].m_qrh3_scripts.size(), 3U);
    BOOST_CHECK_EQUAL(psbt.inputs[0].m_qrh3_scripts.at(leaf).size(), 2U);

    // The signer holds the leaf key and no descriptor.
    FlatSigningProvider signer;
    signer.keys.emplace(child.key.GetPubKey().GetID(), child.key);

    // Without the leaf scripts, or without the opening, it does not sign.
    {
        PartiallySignedTransaction stripped{psbt};
        stripped.inputs[0].m_qrh3_scripts.clear();
        BOOST_CHECK(Sign(stripped, signer) == PSBTError::INCOMPLETE);
        BOOST_CHECK(stripped.inputs[0].m_tap_script_sigs.empty());
    }
    {
        PartiallySignedTransaction stripped{psbt};
        stripped.inputs[0].m_qrh3_opening.clear();
        BOOST_CHECK(Sign(stripped, signer) == PSBTError::INCOMPLETE);
        BOOST_CHECK(stripped.inputs[0].m_tap_script_sigs.empty());
    }
    // With only a control block that does not lead to the script root, it
    // does not sign either.
    {
        PartiallySignedTransaction wrong{psbt};
        wrong.inputs[0].m_qrh3_scripts[leaf] = {Bytes{truenorth::QRH3_LEAF_TAPSCRIPT}};
        BOOST_CHECK(Sign(wrong, signer) == PSBTError::INCOMPLETE);
        BOOST_CHECK(wrong.inputs[0].m_tap_script_sigs.empty());
    }

    // A control block is used only under its own leaf version. Read from a
    // PSBT it always is; this one is placed under another, where it would
    // lead to the script root and would sort before the real one.
    {
        PartiallySignedTransaction other{psbt};
        Bytes other_version{*other.inputs[0].m_qrh3_scripts.at(leaf).rbegin()};
        BOOST_REQUIRE_EQUAL(other_version.size(), 33U);
        other_version[0] = 0x02;
        other.inputs[0].m_qrh3_scripts[leaf].insert(other_version);
        BOOST_CHECK(Sign(other, signer) == PSBTError::OK);
        std::vector<Bytes> stack;
        BOOST_REQUIRE(FinalizeAndVerify(other, stack));
        BOOST_REQUIRE_EQUAL(stack.size(), 4U);
        BOOST_CHECK_EQUAL(stack[2][0], truenorth::QRH3_LEAF_TAPSCRIPT);
    }

    // From the PSBT alone: a signature in BIP-371's script signature field,
    // under the leaf key and the leaf hash.
    BOOST_CHECK(Sign(psbt, signer) == PSBTError::OK);
    BOOST_CHECK(psbt.inputs[0].m_tap_key_sig.empty());
    BOOST_REQUIRE_EQUAL(psbt.inputs[0].m_tap_script_sigs.size(), 1U);
    BOOST_CHECK_EQUAL(psbt.inputs[0].m_tap_script_sigs.at({leaf_key, leaf_hash}).size(), 64U);
    BOOST_CHECK(psbt.inputs[0].final_script_witness.IsNull());

    psbt = Passed(psbt);

    // The finalizer holds nothing: [signature] [script] [control] [opening],
    // the opening now for the script path, with the hash of the key.
    std::vector<Bytes> stack;
    BOOST_REQUIRE(FinalizeAndVerify(psbt, stack));
    BOOST_REQUIRE_EQUAL(stack.size(), 4U);
    BOOST_CHECK(stack[0] == psbt.inputs[0].m_tap_script_sigs.at({leaf_key, leaf_hash}));
    BOOST_CHECK(stack[1] == leaf_script);
    BOOST_CHECK_EQUAL(stack[2].size(), 33U);
    BOOST_CHECK_EQUAL(stack[2][0], truenorth::QRH3_LEAF_TAPSCRIPT);
    BOOST_CHECK(stack[3] == spent_data.Opening(truenorth::QRH3_SPEND_SCRIPT_PATH));
    BOOST_CHECK_EQUAL(stack[3][1], truenorth::QRH3_SPEND_SCRIPT_PATH);
    BOOST_CHECK(std::search(stack[3].begin(), stack[3].end(), XOnlyPubKey::NUMS_H.begin(), XOnlyPubKey::NUMS_H.end()) == stack[3].end());
}

BOOST_AUTO_TEST_CASE(qrh3_psbt_field_encoding)
{
    Bytes opening{truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_KEY_PATH};
    opening.resize(34, 0xaa);
    opening.resize(66, 0xbb);
    const Bytes script{0x51};

    // The opening, in an input and in an output: subtype 0x00, no key data.
    BOOST_CHECK(HexStr(FieldKey(0x00)) == "fc09" + HexStr(std::string{"truenorth"}) + "00");
    {
        const auto in{ParseMap<PSBTInput>({{FieldKey(0x00), opening}})};
        BOOST_CHECK(in.m_qrh3_opening == opening);
        BOOST_CHECK(in.m_proprietary.empty());
        BOOST_CHECK(in.unknown.empty());
        const auto out{ParseMap<PSBTOutput>({{FieldKey(0x00), opening}})};
        BOOST_CHECK(out.m_qrh3_opening == opening);
        BOOST_CHECK(out.m_proprietary.empty());
        BOOST_CHECK(out.unknown.empty());
    }
    // A leaf script, in an input: subtype 0x01, the control block as key
    // data, the script as the value. The leaf version is the control
    // block's first byte.
    for (const size_t path_len : {size_t{0}, size_t{1}, size_t{128}}) {
        Bytes control{truenorth::QRH3_LEAF_TAPSCRIPT};
        control.resize(1 + 32 * path_len, 0x11);
        const auto in{ParseMap<PSBTInput>({{FieldKey(0x01, control), script}})};
        BOOST_REQUIRE_EQUAL(in.m_qrh3_scripts.size(), 1U);
        BOOST_CHECK(in.m_qrh3_scripts.at({script, truenorth::QRH3_LEAF_TAPSCRIPT}) == (std::set<Bytes, ShortestVectorFirstComparator>{control}));
        BOOST_CHECK(in.m_proprietary.empty());
    }
    {
        // Another leaf version is carried as it is.
        const auto in{ParseMap<PSBTInput>({{FieldKey(0x01, Bytes{0xc2}), script}})};
        BOOST_CHECK(in.m_qrh3_scripts.contains({script, 0xc2}));
        // Two control blocks for one script.
        Bytes longer{truenorth::QRH3_LEAF_TAPSCRIPT};
        longer.resize(33, 0x22);
        const auto two{ParseMap<PSBTInput>({{FieldKey(0x01, Bytes{truenorth::QRH3_LEAF_TAPSCRIPT}), script}, {FieldKey(0x01, longer), script}})};
        BOOST_CHECK_EQUAL(two.m_qrh3_scripts.at({script, truenorth::QRH3_LEAF_TAPSCRIPT}).size(), 2U);
    }
    // An output has no leaf script field: its subtype 0x01 is the P2QRH v2
    // key (doc/p2qrh.md), which has no key data.
    BOOST_CHECK_EXCEPTION(ParseMap<PSBTOutput>({{FieldKey(0x01, Bytes{truenorth::QRH3_LEAF_TAPSCRIPT}), script}}), std::ios_base::failure, HasReason{"Output P2QRH v2 key field has data after the subtype"});

    // An opening must be a key-path opening with a key of the scheme's size.
    const auto bad_opening{HasReason{"P2QRH v3 opening is not a key-path opening of a valid size"}};
    std::vector<Bytes> bad_openings;
    bad_openings.push_back(opening);
    bad_openings.back()[1] = truenorth::QRH3_SPEND_SCRIPT_PATH;
    bad_openings.push_back(opening);
    bad_openings.back()[1] = 0x02;
    bad_openings.emplace_back(opening.begin(), opening.end() - 1);
    bad_openings.push_back(opening);
    bad_openings.back().push_back(0xbb);
    bad_openings.emplace_back(opening.begin(), opening.begin() + 34);
    bad_openings.emplace_back(opening.begin(), opening.begin() + 2);
    bad_openings.emplace_back();
    {
        // A scheme without rules here needs a key of at least one byte.
        Bytes no_key{opening.begin(), opening.begin() + 34};
        no_key[0] = 0x02;
        bad_openings.push_back(no_key);
    }
    for (const Bytes& bad : bad_openings) {
        BOOST_CHECK_EXCEPTION(ParseMap<PSBTInput>({{FieldKey(0x00), bad}}), std::ios_base::failure, bad_opening);
        BOOST_CHECK_EXCEPTION(ParseMap<PSBTOutput>({{FieldKey(0x00), bad}}), std::ios_base::failure, bad_opening);
    }
    // A scheme without rules here may have a key of any other size.
    for (const size_t key_size : {size_t{1}, size_t{32}, size_t{1312}}) {
        Bytes other_scheme{0x02, truenorth::QRH3_SPEND_KEY_PATH};
        other_scheme.resize(34 + key_size, 0x5a);
        BOOST_CHECK(ParseMap<PSBTInput>({{FieldKey(0x00), other_scheme}}).m_qrh3_opening == other_scheme);
        BOOST_CHECK(ParseMap<PSBTOutput>({{FieldKey(0x00), other_scheme}}).m_qrh3_opening == other_scheme);
    }
    // The opening's key has nothing after the subtype, and is given once.
    BOOST_CHECK_EXCEPTION(ParseMap<PSBTInput>({{FieldKey(0x00, Bytes{0x00}), opening}}), std::ios_base::failure, HasReason{"Input P2QRH v3 opening key has data after the subtype"});
    BOOST_CHECK_EXCEPTION(ParseMap<PSBTOutput>({{FieldKey(0x00, Bytes{0x00}), opening}}), std::ios_base::failure, HasReason{"Output P2QRH v3 opening key has data after the subtype"});
    BOOST_CHECK_EXCEPTION(ParseMap<PSBTInput>({{FieldKey(0x00), opening}, {FieldKey(0x00), opening}}), std::ios_base::failure, HasReason{"Duplicate Key, input P2QRH v3 opening already provided"});
    BOOST_CHECK_EXCEPTION(ParseMap<PSBTOutput>({{FieldKey(0x00), opening}, {FieldKey(0x00), opening}}), std::ios_base::failure, HasReason{"Duplicate Key, output P2QRH v3 opening already provided"});

    // A control block is a leaf version and whole path elements, 128 at most.
    for (const size_t size : {size_t{0}, size_t{2}, size_t{32}, size_t{34}, size_t{64}, size_t{1 + 32 * 129}}) {
        BOOST_CHECK_EXCEPTION(ParseMap<PSBTInput>({{FieldKey(0x01, Bytes(size, 0xc0)), script}}), std::ios_base::failure, HasReason{"Input P2QRH v3 leaf script key's control block size is not valid"});
    }
    BOOST_CHECK_EXCEPTION(ParseMap<PSBTInput>({{FieldKey(0x01, Bytes{0xc0}), Bytes{}}}), std::ios_base::failure, HasReason{"Input P2QRH v3 leaf script must be at least 1 byte"});
    BOOST_CHECK_EXCEPTION(ParseMap<PSBTInput>({{FieldKey(0x01, Bytes{0xc0}), script}, {FieldKey(0x01, Bytes{0xc0}), Bytes{0x52}}}), std::ios_base::failure, HasReason{"Duplicate Key, input P2QRH v3 leaf script already provided"});

    // Anything else stays a proprietary field, kept as it came: a subtype
    // not assigned, and these subtypes under another identifier.
    for (const Bytes& key : {FieldKey(0x03), FieldKey(0x7f, Bytes{0x01, 0x02}), FieldKey(0x00, {}, "TRUENORTH"), FieldKey(0x00, {}, "truenorth2"), FieldKey(0x01, Bytes{0xc0}, "north")}) {
        const Bytes value{0xde, 0xad};
        const auto in{ParseMap<PSBTInput>({{key, value}})};
        BOOST_CHECK(in.m_qrh3_opening.empty());
        BOOST_CHECK(in.m_qrh3_scripts.empty());
        BOOST_REQUIRE_EQUAL(in.m_proprietary.size(), 1U);
        BOOST_CHECK(in.m_proprietary.begin()->key == key);
        BOOST_CHECK(in.m_proprietary.begin()->value == value);
        const auto out{ParseMap<PSBTOutput>({{key, value}})};
        BOOST_CHECK(out.m_qrh3_opening.empty());
        BOOST_CHECK_EQUAL(out.m_proprietary.size(), 1U);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_psbt_merge)
{
    Bytes opening{truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_KEY_PATH};
    opening.resize(66, 0xcc);
    Bytes other_opening{opening};
    other_opening.back() ^= 0x01;
    const std::pair<Bytes, int> leaf{Bytes{0x51}, truenorth::QRH3_LEAF_TAPSCRIPT};
    Bytes control_a{truenorth::QRH3_LEAF_TAPSCRIPT}, control_b{truenorth::QRH3_LEAF_TAPSCRIPT};
    control_a.resize(33, 0x0a);
    control_b.resize(33, 0x0b);

    // Inputs: an opening is taken where there is none, and leaf scripts and
    // their control blocks add up.
    {
        PSBTInput a, b;
        a.m_qrh3_scripts[leaf].insert(control_a);
        b.m_qrh3_opening = opening;
        b.m_qrh3_scripts[leaf].insert(control_b);
        b.m_qrh3_scripts[{Bytes{0x52}, truenorth::QRH3_LEAF_TAPSCRIPT}].insert(control_a);
        a.Merge(b);
        BOOST_CHECK(a.m_qrh3_opening == opening);
        BOOST_CHECK_EQUAL(a.m_qrh3_scripts.size(), 2U);
        BOOST_CHECK_EQUAL(a.m_qrh3_scripts.at(leaf).size(), 2U);

        PSBTInput c;
        c.m_qrh3_opening = other_opening;
        c.Merge(b);
        BOOST_CHECK(c.m_qrh3_opening == other_opening);
    }
    // Outputs: the same for the opening.
    {
        PSBTOutput a, b;
        b.m_qrh3_opening = opening;
        a.Merge(b);
        BOOST_CHECK(a.m_qrh3_opening == opening);
        PSBTOutput c;
        c.m_qrh3_opening = other_opening;
        c.Merge(b);
        BOOST_CHECK(c.m_qrh3_opening == other_opening);
    }
    // Combining PSBTs keeps the fields.
    {
        const CScript spent{CScript() << OP_3 << Bytes(32, 0x33)};
        const PartiallySignedTransaction blank{MakePSBT(spent, {spent})};
        PartiallySignedTransaction updated{blank};
        updated.inputs[0].m_qrh3_opening = opening;
        updated.inputs[0].m_qrh3_scripts[leaf].insert(control_a);
        updated.outputs[0].m_qrh3_opening = other_opening;
        PartiallySignedTransaction combined;
        BOOST_REQUIRE(CombinePSBTs(combined, {blank, updated}));
        BOOST_CHECK(combined.inputs[0].m_qrh3_opening == opening);
        BOOST_CHECK_EQUAL(combined.inputs[0].m_qrh3_scripts.at(leaf).size(), 1U);
        BOOST_CHECK(combined.outputs[0].m_qrh3_opening == other_opening);
    }
}

BOOST_AUTO_TEST_SUITE_END()
