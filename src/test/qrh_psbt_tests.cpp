// Copyright (c) 2026 The TrueNorth developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

// The PSBT field for P2QRH v2 (doc/p2qrh.md, "PSBT"): what an updater that
// holds a descriptor writes, that a signer holding only a private key and a
// finalizer holding nothing can do the rest from the PSBT, that a signature
// survives between a signer and a finalizer, and how the field is encoded.

#include <consensus/amount.h>
#include <crypto/sha256.h>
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

QRHSpendData SpendDataOf(const CScript& script, const FlatSigningProvider& provider)
{
    BOOST_REQUIRE_EQUAL(script.size(), 34U);
    QRHSpendData spenddata;
    BOOST_REQUIRE(provider.GetQRHSpendData(uint256{std::span<const unsigned char>{script}.subspan(2)}, spenddata));
    return spenddata;
}

//! The scriptPubKey a key field stands for, written out from the
//! specification: SHA256("TrueNorth/QRH/v1" || scheme_id || pubkey || 32
//! zero bytes). This is the check a signer makes before it trusts the field:
//! the result must be the script of the output spent or created.
CScript ScriptOfKeyField(const Bytes& field)
{
    BOOST_REQUIRE_GT(field.size(), 1U);
    const std::string tag{"TrueNorth/QRH/v1"};
    CSHA256 hasher;
    hasher.Write(reinterpret_cast<const unsigned char*>(tag.data()), tag.size());
    hasher.Write(field.data(), field.size());
    const Bytes zero_root(32, 0x00);
    hasher.Write(zero_root.data(), zero_root.size());
    Bytes commitment(32);
    hasher.Finalize(commitment.data());
    return CScript() << OP_2 << commitment;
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

BOOST_FIXTURE_TEST_SUITE(qrh_psbt_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(qrh_psbt_key)
{
    const CExtKey master{MasterKey(0x41)};
    const std::string xpub{EncodeExtPubKey(master.Neuter())};

    // The updater holds the descriptor, with public keys only.
    FlatSigningProvider keys, updater;
    const auto desc{ParseOne("qrh(" + xpub + "/0/*)", keys)};
    const CScript spent{ExpandAt(*desc, 4, keys, updater)};
    const CScript change{ExpandAt(*desc, 9, keys, updater)};
    const CScript payee{CScript() << OP_2 << Bytes(32, 0x77)}; // someone else's v2 output
    const QRHSpendData spent_data{SpendDataOf(spent, updater)}, change_data{SpendDataOf(change, updater)};
    const Bytes field{spent_data.KeyField()};
    BOOST_CHECK_EQUAL(field.size(), 33U);
    BOOST_CHECK_EQUAL(field[0], truenorth::QRH_SCHEME_SCHNORR);
    BOOST_CHECK(spent_data.Commitment() == uint256{std::span<const unsigned char>{spent}.subspan(2)});

    PartiallySignedTransaction psbt{MakePSBT(spent, {payee, change})};
    Update(psbt, updater);

    // The input: the scheme and key, and where the key comes from. The v3
    // field and BIP-371's Taproot-only fields stay empty.
    {
        const PSBTInput& in{psbt.inputs[0]};
        BOOST_CHECK(in.m_qrh_key == field);
        BOOST_CHECK(ScriptOfKeyField(in.m_qrh_key) == spent);
        BOOST_CHECK(in.m_qrh3_opening.empty());
        BOOST_CHECK(in.m_tap_key_sig.empty());
        BOOST_CHECK(in.m_tap_internal_key.IsNull());
        BOOST_CHECK(in.m_tap_merkle_root.IsNull());
        BOOST_CHECK(in.m_tap_scripts.empty());
        BOOST_CHECK(in.hd_keypaths.empty());
        BOOST_REQUIRE_EQUAL(in.m_tap_bip32_paths.size(), 1U);
        const auto& [leaf_hashes, origin]{in.m_tap_bip32_paths.at(spent_data.internal_key)};
        BOOST_CHECK(leaf_hashes.empty());
        BOOST_CHECK(OriginIs(origin, master, {0, 4}));
        BOOST_CHECK(HasField(in, FieldKey(0x02), field));
    }
    // The outputs: nothing for the payee, the same two things for the change.
    {
        BOOST_CHECK(psbt.outputs[0].m_qrh_key.empty());
        BOOST_CHECK(psbt.outputs[0].m_tap_bip32_paths.empty());
        const PSBTOutput& out{psbt.outputs[1]};
        BOOST_CHECK(out.m_qrh_key == change_data.KeyField());
        BOOST_CHECK(ScriptOfKeyField(out.m_qrh_key) == change);
        BOOST_CHECK(out.m_qrh3_opening.empty());
        BOOST_CHECK(out.m_tap_internal_key.IsNull());
        BOOST_CHECK(out.m_tap_tree.empty());
        BOOST_REQUIRE_EQUAL(out.m_tap_bip32_paths.size(), 1U);
        const auto& [leaf_hashes, origin]{out.m_tap_bip32_paths.at(change_data.internal_key)};
        BOOST_CHECK(leaf_hashes.empty());
        BOOST_CHECK(OriginIs(origin, master, {0, 9}));
        BOOST_CHECK(HasField(out, FieldKey(0x01), out.m_qrh_key));
    }
    // An updater asked to leave key origins out still gives the keys.
    {
        PartiallySignedTransaction bare{MakePSBT(spent, {payee, change})};
        Update(bare, updater, /*hide_origin=*/true);
        BOOST_CHECK(bare.inputs[0].m_qrh_key == field);
        BOOST_CHECK(bare.inputs[0].m_tap_bip32_paths.empty());
        BOOST_CHECK(!bare.outputs[1].m_qrh_key.empty());
        BOOST_CHECK(bare.outputs[1].m_tap_bip32_paths.empty());
    }
    // An updater that holds the descriptor replaces a key that is not this
    // output's.
    {
        PartiallySignedTransaction other{MakePSBT(spent, {payee, change})};
        other.inputs[0].m_qrh_key = change_data.KeyField();
        Update(other, updater);
        BOOST_CHECK(other.inputs[0].m_qrh_key == field);
    }

    psbt = Passed(psbt);

    // The signer holds one private key and no descriptor.
    const CExtKey child{Child(master, 0, 4)};
    FlatSigningProvider signer;
    signer.keys.emplace(child.key.GetPubKey().GetID(), child.key);

    // Without the field it has nothing to go by.
    {
        PartiallySignedTransaction stripped{psbt};
        stripped.inputs[0].m_qrh_key.clear();
        BOOST_CHECK(Sign(stripped, signer) == PSBTError::INCOMPLETE);
        BOOST_CHECK(stripped.inputs[0].m_tap_key_sig.empty());
    }
    // It does not use a key that is not the key of the output spent: that
    // of another output, or one with a bit changed in the scheme or the key.
    {
        std::vector<Bytes> wrong_fields{change_data.KeyField()};
        for (const size_t pos : {size_t{0}, size_t{1}, size_t{32}}) {
            wrong_fields.push_back(field);
            wrong_fields.back()[pos] ^= 0x01;
        }
        for (const Bytes& wrong_field : wrong_fields) {
            PartiallySignedTransaction wrong{psbt};
            wrong.inputs[0].m_qrh_key = wrong_field;
            BOOST_CHECK(Sign(wrong, signer) == PSBTError::INCOMPLETE);
            BOOST_CHECK(wrong.inputs[0].m_tap_key_sig.empty());
            // The field is left as it came.
            BOOST_CHECK(wrong.inputs[0].m_qrh_key == wrong_field);
            std::vector<Bytes> stack;
            BOOST_CHECK(!FinalizeAndVerify(wrong, stack));
        }
    }
    // Its own key, under an output that commits to another key: the field
    // is not that output's, so it does not sign. Without this check a PSBT
    // could have a signer sign for, and count as its own, an input that is
    // not.
    {
        PartiallySignedTransaction foreign{MakePSBT(change, {payee})};
        foreign.inputs[0].m_qrh_key = field;
        BOOST_CHECK(ScriptOfKeyField(field) != change);
        BOOST_CHECK(Sign(foreign, signer) == PSBTError::INCOMPLETE);
        BOOST_CHECK(foreign.inputs[0].m_tap_key_sig.empty());
        BOOST_CHECK(foreign.inputs[0].m_qrh_key == field);
    }
    // A v3 opening for the same key does not stand in for the v2 field.
    {
        PartiallySignedTransaction other{psbt};
        other.inputs[0].m_qrh_key.clear();
        other.inputs[0].m_qrh3_opening = Bytes{truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_KEY_PATH};
        other.inputs[0].m_qrh3_opening.resize(34, 0x00);
        other.inputs[0].m_qrh3_opening.insert(other.inputs[0].m_qrh3_opening.end(), field.begin() + 1, field.end());
        BOOST_CHECK(Sign(other, signer) == PSBTError::INCOMPLETE);
        BOOST_CHECK(other.inputs[0].m_tap_key_sig.empty());
    }
    // A field for a scheme this implementation has no keys for is carried
    // along untouched.
    {
        Bytes unknown_scheme{0x02};
        unknown_scheme.resize(1 + 1312, 0x5a);
        PartiallySignedTransaction other{psbt};
        other.inputs[0].m_qrh_key = unknown_scheme;
        other.outputs[1].m_qrh_key = unknown_scheme;
        BOOST_CHECK(Sign(other, signer) == PSBTError::INCOMPLETE);
        UpdatePSBTOutput(signer, other, 1);
        other = Passed(other);
        BOOST_CHECK(other.inputs[0].m_qrh_key == unknown_scheme);
        BOOST_CHECK(other.outputs[1].m_qrh_key == unknown_scheme);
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
    // field, by the key as it is, and no final witness yet.
    BOOST_CHECK(Sign(psbt, signer) == PSBTError::OK);
    BOOST_CHECK_EQUAL(psbt.inputs[0].m_tap_key_sig.size(), 64U);
    BOOST_CHECK(psbt.inputs[0].final_script_witness.IsNull());
    BOOST_CHECK(psbt.inputs[0].m_qrh_key == field);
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
        BOOST_CHECK(spent_data.internal_key.VerifySchnorr(sighash, psbt.inputs[0].m_tap_key_sig));
        BOOST_CHECK(spent_data.internal_key == XOnlyPubKey{child.key.GetPubKey()});
    }

    psbt = Passed(psbt);

    // The finalizer holds nothing: the witness is the signature from the
    // PSBT, then the key and the scheme from the field.
    std::vector<Bytes> stack;
    BOOST_REQUIRE(FinalizeAndVerify(psbt, stack));
    BOOST_REQUIRE_EQUAL(stack.size(), 3U);
    BOOST_CHECK(stack[0] == psbt.inputs[0].m_tap_key_sig);
    BOOST_CHECK(stack[1] == Bytes(field.begin() + 1, field.end()));
    BOOST_CHECK(stack[2] == Bytes{truenorth::QRH_SCHEME_SCHNORR});

    // Once final, the input no longer carries the field.
    {
        PartiallySignedTransaction final_psbt{psbt};
        BOOST_REQUIRE(FinalizePSBT(final_psbt));
        BOOST_CHECK(!HasField(final_psbt.inputs[0], FieldKey(0x02), field));
        BOOST_CHECK(!final_psbt.inputs[0].final_script_witness.IsNull());
    }
}

BOOST_AUTO_TEST_CASE(qrh_psbt_signature_survives_without_finalizing)
{
    // A wallet that holds the descriptor and the private key signs without
    // finalizing. The signature has to be in the PSBT afterwards, where
    // another party finds it: before the v2 field existed, a v2 signature
    // went straight into a final witness or nowhere.
    const CExtKey master{MasterKey(0x42)};
    FlatSigningProvider keys, wallet;
    const auto desc{ParseOne("qrh(" + EncodeExtKey(master) + "/1/*)", keys)};
    const CScript spent{ExpandAt(*desc, 2, keys, wallet)};
    desc->ExpandPrivate(2, keys, wallet);
    const CScript payee{CScript() << OP_2 << Bytes(32, 0x78)};

    PartiallySignedTransaction psbt{MakePSBT(spent, {payee})};
    BOOST_CHECK(Sign(psbt, wallet) == PSBTError::OK);
    BOOST_CHECK_EQUAL(psbt.inputs[0].m_tap_key_sig.size(), 64U);
    BOOST_CHECK(psbt.inputs[0].final_script_witness.IsNull());
    BOOST_CHECK(ScriptOfKeyField(psbt.inputs[0].m_qrh_key) == spent);

    psbt = Passed(psbt);
    std::vector<Bytes> stack;
    BOOST_REQUIRE(FinalizeAndVerify(psbt, stack));
    BOOST_CHECK_EQUAL(stack.size(), 3U);

    // A signature that is not valid for the input is not made final.
    {
        PartiallySignedTransaction bad{psbt};
        bad.inputs[0].m_tap_key_sig[10] ^= 0x01;
        CMutableTransaction tx;
        BOOST_CHECK(!FinalizeAndExtractPSBT(bad, tx));
    }
    // With SIGHASH_ALL asked for, the signature carries the hash type.
    {
        PartiallySignedTransaction all{MakePSBT(spent, {payee})};
        all.inputs[0].sighash_type = SIGHASH_ALL;
        const PrecomputedTransactionData txdata{PrecomputePSBTData(all)};
        BOOST_CHECK(SignPSBTInput(wallet, all, 0, &txdata, SIGHASH_ALL, nullptr, /*finalize=*/false) == PSBTError::OK);
        BOOST_REQUIRE_EQUAL(all.inputs[0].m_tap_key_sig.size(), 65U);
        BOOST_CHECK_EQUAL(all.inputs[0].m_tap_key_sig.back(), SIGHASH_ALL);
        std::vector<Bytes> all_stack;
        BOOST_CHECK(FinalizeAndVerify(Passed(all), all_stack));
    }
}

BOOST_AUTO_TEST_CASE(qrh_psbt_field_encoding)
{
    Bytes field{truenorth::QRH_SCHEME_SCHNORR};
    field.resize(33, 0xbb);

    // The key field: subtype 0x02 in an input, 0x01 in an output, no key data.
    BOOST_CHECK(HexStr(FieldKey(0x02)) == "fc09" + HexStr(std::string{"truenorth"}) + "02");
    BOOST_CHECK(HexStr(FieldKey(0x01)) == "fc09" + HexStr(std::string{"truenorth"}) + "01");
    {
        const auto in{ParseMap<PSBTInput>({{FieldKey(0x02), field}})};
        BOOST_CHECK(in.m_qrh_key == field);
        BOOST_CHECK(in.m_qrh3_opening.empty());
        BOOST_CHECK(in.m_proprietary.empty());
        BOOST_CHECK(in.unknown.empty());
        const auto out{ParseMap<PSBTOutput>({{FieldKey(0x01), field}})};
        BOOST_CHECK(out.m_qrh_key == field);
        BOOST_CHECK(out.m_qrh3_opening.empty());
        BOOST_CHECK(out.m_proprietary.empty());
        BOOST_CHECK(out.unknown.empty());
    }
    // A v2 key and a v3 opening can sit in one map: the order written is the
    // v3 field first.
    {
        Bytes opening{truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_KEY_PATH};
        opening.resize(66, 0xcc);
        const auto in{ParseMap<PSBTInput>({{FieldKey(0x00), opening}, {FieldKey(0x02), field}})};
        BOOST_CHECK(in.m_qrh_key == field);
        BOOST_CHECK(in.m_qrh3_opening == opening);
        const auto out{ParseMap<PSBTOutput>({{FieldKey(0x00), opening}, {FieldKey(0x01), field}})};
        BOOST_CHECK(out.m_qrh_key == field);
        BOOST_CHECK(out.m_qrh3_opening == opening);
    }

    // The value is a scheme and a key, of 32 bytes for scheme 0x01.
    const auto bad_field{HasReason{"P2QRH v2 key is not a scheme and a key of a valid size"}};
    std::vector<Bytes> bad_fields;
    bad_fields.emplace_back(field.begin(), field.end() - 1);
    bad_fields.push_back(field);
    bad_fields.back().push_back(0xbb);
    bad_fields.emplace_back(field.begin(), field.begin() + 1);
    bad_fields.emplace_back();
    bad_fields.push_back(Bytes{0x02}); // a scheme without rules here needs a key of at least one byte
    for (const Bytes& bad : bad_fields) {
        BOOST_CHECK_EXCEPTION(ParseMap<PSBTInput>({{FieldKey(0x02), bad}}), std::ios_base::failure, bad_field);
        BOOST_CHECK_EXCEPTION(ParseMap<PSBTOutput>({{FieldKey(0x01), bad}}), std::ios_base::failure, bad_field);
    }
    // A scheme without rules here may have a key of any other size.
    for (const size_t key_size : {size_t{1}, size_t{32}, size_t{1312}}) {
        Bytes other_scheme{0x02};
        other_scheme.resize(1 + key_size, 0x5a);
        BOOST_CHECK(ParseMap<PSBTInput>({{FieldKey(0x02), other_scheme}}).m_qrh_key == other_scheme);
        BOOST_CHECK(ParseMap<PSBTOutput>({{FieldKey(0x01), other_scheme}}).m_qrh_key == other_scheme);
    }
    // The field's key has nothing after the subtype, and is given once.
    BOOST_CHECK_EXCEPTION(ParseMap<PSBTInput>({{FieldKey(0x02, Bytes{0x00}), field}}), std::ios_base::failure, HasReason{"Input P2QRH v2 key field has data after the subtype"});
    BOOST_CHECK_EXCEPTION(ParseMap<PSBTOutput>({{FieldKey(0x01, Bytes{0x00}), field}}), std::ios_base::failure, HasReason{"Output P2QRH v2 key field has data after the subtype"});
    BOOST_CHECK_EXCEPTION(ParseMap<PSBTInput>({{FieldKey(0x02), field}, {FieldKey(0x02), field}}), std::ios_base::failure, HasReason{"Duplicate Key, input P2QRH v2 key already provided"});
    BOOST_CHECK_EXCEPTION(ParseMap<PSBTOutput>({{FieldKey(0x01), field}, {FieldKey(0x01), field}}), std::ios_base::failure, HasReason{"Duplicate Key, output P2QRH v2 key already provided"});

    // Anything else stays a proprietary field, kept as it came: a subtype
    // not assigned, and these subtypes under another identifier.
    {
        const Bytes value{0xde, 0xad};
        for (const Bytes& key : {FieldKey(0x03), FieldKey(0x02, {}, "TRUENORTH"), FieldKey(0x02, {}, "north")}) {
            const auto in{ParseMap<PSBTInput>({{key, value}})};
            BOOST_CHECK(in.m_qrh_key.empty());
            BOOST_REQUIRE_EQUAL(in.m_proprietary.size(), 1U);
            BOOST_CHECK(in.m_proprietary.begin()->value == value);
        }
        for (const Bytes& key : {FieldKey(0x02), FieldKey(0x01, {}, "TRUENORTH"), FieldKey(0x01, {}, "north")}) {
            const auto out{ParseMap<PSBTOutput>({{key, value}})};
            BOOST_CHECK(out.m_qrh_key.empty());
            BOOST_REQUIRE_EQUAL(out.m_proprietary.size(), 1U);
            BOOST_CHECK(out.m_proprietary.begin()->value == value);
        }
    }
}

BOOST_AUTO_TEST_CASE(qrh_psbt_merge)
{
    Bytes field{truenorth::QRH_SCHEME_SCHNORR};
    field.resize(33, 0xcc);
    Bytes other_field{field};
    other_field.back() ^= 0x01;

    // A key is taken where there is none, and kept where there is one.
    {
        PSBTInput a, b;
        b.m_qrh_key = field;
        a.Merge(b);
        BOOST_CHECK(a.m_qrh_key == field);
        PSBTInput c;
        c.m_qrh_key = other_field;
        c.Merge(b);
        BOOST_CHECK(c.m_qrh_key == other_field);
    }
    {
        PSBTOutput a, b;
        b.m_qrh_key = field;
        a.Merge(b);
        BOOST_CHECK(a.m_qrh_key == field);
        PSBTOutput c;
        c.m_qrh_key = other_field;
        c.Merge(b);
        BOOST_CHECK(c.m_qrh_key == other_field);
    }
    // Combining PSBTs keeps the fields.
    {
        const CScript spent{CScript() << OP_2 << Bytes(32, 0x33)};
        const PartiallySignedTransaction blank{MakePSBT(spent, {spent})};
        PartiallySignedTransaction updated{blank};
        updated.inputs[0].m_qrh_key = field;
        updated.outputs[0].m_qrh_key = other_field;
        PartiallySignedTransaction combined;
        BOOST_REQUIRE(CombinePSBTs(combined, {blank, updated}));
        BOOST_CHECK(combined.inputs[0].m_qrh_key == field);
        BOOST_CHECK(combined.outputs[0].m_qrh_key == other_field);
    }
}

BOOST_AUTO_TEST_SUITE_END()
