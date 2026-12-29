// Copyright (c) 2026 The TrueNorth developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://opensource.org/license/mit/.

// Checks the published P2QRH v3 wallet test vectors against TrueNorth Core.
// The vectors are generated independently, from the functional test
// framework's Python, by contrib/testgen/gen_p2qrh3_vectors.py. See
// doc/p2qrh-v3.md.

#include <test/data/p2qrh3_wallet_vectors.json.h>

#include <addresstype.h>
#include <chainparams.h>
#include <core_io.h>
#include <hash.h>
#include <key.h>
#include <key_io.h>
#include <policy/policy.h>
#include <primitives/transaction.h>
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
#include <util/bip32.h>
#include <util/chaintype.h>
#include <util/strencodings.h>

#include <boost/test/unit_test.hpp>
#include <univalue.h>

#include <algorithm>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace {

using Bytes = std::vector<unsigned char>;

//! The consensus rules with v3 active. The mandatory flags do not include v3
//! yet: no network has activated it.
constexpr unsigned int CONSENSUS_FLAGS{MANDATORY_SCRIPT_VERIFY_FLAGS | SCRIPT_VERIFY_QRH3};

UniValue LoadVectors()
{
    UniValue vectors;
    vectors.read(json_tests::p2qrh3_wallet_vectors);
    return vectors;
}

CScript ToScript(const std::string& hex)
{
    const auto bytes{ParseHex(hex)};
    return CScript(bytes.begin(), bytes.end());
}

CMutableTransaction ToTx(const std::string& hex)
{
    const auto bytes{ParseHex(hex)};
    CMutableTransaction tx;
    SpanReader{bytes} >> TX_WITH_WITNESS(tx);
    return tx;
}

std::vector<CTxOut> SpentOutputs(const UniValue& vec)
{
    std::vector<CTxOut> utxos;
    for (const auto& utxo : vec["given"]["utxosSpent"].getValues()) {
        utxos.emplace_back(utxo["amount"].getInt<int64_t>(), ToScript(utxo["scriptPubKey"].get_str()));
    }
    return utxos;
}

std::vector<std::string> WitnessHex(const CScriptWitness& witness)
{
    std::vector<std::string> out;
    for (const auto& item : witness.stack)
        out.push_back(HexStr(item));
    return out;
}

std::vector<std::string> StringArray(const UniValue& array)
{
    std::vector<std::string> out;
    for (const auto& item : array.getValues())
        out.push_back(item.get_str());
    return out;
}

std::vector<Bytes> ToStack(const UniValue& array)
{
    std::vector<Bytes> out;
    for (const auto& item : array.getValues())
        out.push_back(ParseHex(item.get_str()));
    return out;
}

CKey ToKey(const std::string& hex)
{
    const auto bytes{ParseHex(hex)};
    CKey key;
    key.Set(bytes.begin(), bytes.end(), /*fCompressedIn=*/true);
    return key;
}

//! BIP-340's tagged hash of a message given in hex.
std::string TaggedHashHex(const std::string& tag, const std::string& message_hex)
{
    const auto message{ParseHex(message_hex)};
    return HexStr((HashWriter{TaggedHash(tag)} << std::span<const uint8_t>{message}).GetSHA256());
}

//! The vectors write hardened steps as "88h", as descriptors do;
//! ParseHDKeypath only takes "88'".
std::vector<uint32_t> ParsePath(std::string path_str)
{
    std::replace(path_str.begin(), path_str.end(), 'h', '\'');
    std::vector<uint32_t> path;
    BOOST_REQUIRE(ParseHDKeypath(path_str, path));
    return path;
}

CExtKey DeriveExtKey(const CExtKey& master, const std::string& path_str)
{
    CExtKey key{master};
    for (const uint32_t index : ParsePath(path_str))
        BOOST_REQUIRE(key.Derive(key, index));
    return key;
}

struct Leaf {
    int id;
    Bytes script;
    uint8_t version;
};

//! The leaves of a script tree written as BIP-341's vectors write it: a leaf
//! object, or an array of two subtrees.
// NOLINTNEXTLINE(misc-no-recursion)
void CollectLeaves(const UniValue& tree, std::vector<Leaf>& leaves)
{
    if (tree.isObject()) {
        leaves.push_back({tree["id"].getInt<int>(), ParseHex(tree["script"].get_str()), static_cast<uint8_t>(tree["leafVersion"].getInt<int>())});
        return;
    }
    CollectLeaves(tree[0], leaves);
    CollectLeaves(tree[1], leaves);
}

//! The tree as a qrh3() descriptor writes it, for a tree of pk() leaves.
//! The leaf whose key is signer's is written with the private key.
// NOLINTNEXTLINE(misc-no-recursion)
std::string TreeDescriptor(const UniValue& tree, const CKey& signer)
{
    if (tree.isObject()) {
        const Bytes script{ParseHex(tree["script"].get_str())};
        BOOST_REQUIRE_EQUAL(script.size(), 34U);
        const Bytes key(script.begin() + 1, script.begin() + 33);
        const XOnlyPubKey signer_key{signer.GetPubKey()};
        const bool ours{std::equal(key.begin(), key.end(), signer_key.begin())};
        return "pk(" + (ours ? EncodeSecret(signer) : HexStr(key)) + ")";
    }
    return "{" + TreeDescriptor(tree[0], signer) + "," + TreeDescriptor(tree[1], signer) + "}";
}

std::unique_ptr<Descriptor> ParseOne(const std::string& str, FlatSigningProvider& keys, bool require_checksum)
{
    std::string error;
    auto parsed{Parse(str, keys, error, require_checksum)};
    BOOST_REQUIRE_MESSAGE(parsed.size() == 1, str << ": " << error);
    return std::move(parsed[0]);
}

CScript ExpandAt(const Descriptor& desc, int index, const FlatSigningProvider& keys, FlatSigningProvider& out)
{
    std::vector<CScript> scripts;
    BOOST_REQUIRE(desc.Expand(index, keys, scripts, out));
    BOOST_REQUIRE_EQUAL(scripts.size(), 1U);
    return scripts[0];
}

const std::map<std::string, ScriptError> SCRIPT_ERRORS{
    {"WITNESS_PROGRAM_WITNESS_EMPTY", SCRIPT_ERR_WITNESS_PROGRAM_WITNESS_EMPTY},
    {"WITNESS_PROGRAM_MISMATCH", SCRIPT_ERR_WITNESS_PROGRAM_MISMATCH},
    {"QRH_SCHEME_UNKNOWN", SCRIPT_ERR_QRH_SCHEME_UNKNOWN},
    {"QRH3_OPENING_SIZE", SCRIPT_ERR_QRH3_OPENING_SIZE},
    {"QRH3_SPEND_TYPE", SCRIPT_ERR_QRH3_SPEND_TYPE},
    {"QRH3_KEYPATH_WITNESS_SIZE", SCRIPT_ERR_QRH3_KEYPATH_WITNESS_SIZE},
    {"QRH3_SCRIPTPATH_WITNESS_SIZE", SCRIPT_ERR_QRH3_SCRIPTPATH_WITNESS_SIZE},
    {"QRH3_SCRIPT_ROOT_MISMATCH", SCRIPT_ERR_QRH3_SCRIPT_ROOT_MISMATCH},
    {"QRH3_LEAF_VERSION", SCRIPT_ERR_QRH3_LEAF_VERSION},
    {"TAPROOT_WRONG_CONTROL_SIZE", SCRIPT_ERR_TAPROOT_WRONG_CONTROL_SIZE},
    {"SCHNORR_SIG_SIZE", SCRIPT_ERR_SCHNORR_SIG_SIZE},
    {"SCHNORR_SIG_HASHTYPE", SCRIPT_ERR_SCHNORR_SIG_HASHTYPE},
    {"SCHNORR_SIG", SCRIPT_ERR_SCHNORR_SIG},
    {"EVAL_FALSE", SCRIPT_ERR_EVAL_FALSE},
    {"INVALID_STACK_OPERATION", SCRIPT_ERR_INVALID_STACK_OPERATION},
    {"DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM", SCRIPT_ERR_DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM},
    {"DISCOURAGE_UPGRADABLE_TAPROOT_VERSION", SCRIPT_ERR_DISCOURAGE_UPGRADABLE_TAPROOT_VERSION},
};

//! Check the per-transaction BIP-341 hashes and return the precomputed data.
void CheckTxHashes(const UniValue& vec, const PrecomputedTransactionData& txdata)
{
    BOOST_CHECK(txdata.m_bip341_taproot_ready);
    BOOST_CHECK_EQUAL(HexStr(txdata.m_spent_amounts_single_hash), vec["intermediary"]["hashAmounts"].get_str());
    BOOST_CHECK_EQUAL(HexStr(txdata.m_outputs_single_hash), vec["intermediary"]["hashOutputs"].get_str());
    BOOST_CHECK_EQUAL(HexStr(txdata.m_prevouts_single_hash), vec["intermediary"]["hashPrevouts"].get_str());
    BOOST_CHECK_EQUAL(HexStr(txdata.m_spent_scripts_single_hash), vec["intermediary"]["hashScriptPubkeys"].get_str());
    BOOST_CHECK_EQUAL(HexStr(txdata.m_sequences_single_hash), vec["intermediary"]["hashSequences"].get_str());
}

//! Check the finished transaction and verify every input.
void CheckSignedTx(const UniValue& vec, CMutableTransaction& tx, const std::vector<CTxOut>& utxos, const PrecomputedTransactionData& txdata)
{
    const CTransaction signed_tx{tx};
    BOOST_CHECK_EQUAL(EncodeHexTx(signed_tx), vec["expected"]["signedTx"].get_str());
    BOOST_CHECK_EQUAL(signed_tx.GetHash().GetHex(), vec["expected"]["txid"].get_str());
    BOOST_CHECK_EQUAL(signed_tx.GetWitnessHash().GetHex(), vec["expected"]["wtxid"].get_str());
    for (unsigned int i = 0; i < tx.vin.size(); ++i) {
        ScriptError err;
        BOOST_CHECK_MESSAGE(VerifyScript(tx.vin[i].scriptSig, utxos[i].scriptPubKey, &tx.vin[i].scriptWitness, STANDARD_SCRIPT_VERIFY_FLAGS,
                                         MutableTransactionSignatureChecker(&tx, i, utxos[i].nValue, txdata, MissingDataBehavior::ASSERT_FAIL), &err),
                            "input " << i << ": " << ScriptErrorString(err));
    }
}

} // namespace

BOOST_FIXTURE_TEST_SUITE(p2qrh3_vector_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(p2qrh3_commitment_vectors)
{
    const UniValue vectors{LoadVectors()};
    BOOST_CHECK_EQUAL(vectors["version"].getInt<int>(), 1);
    for (const auto& vec : vectors["commitment"].getValues()) {
        BOOST_TEST_CONTEXT(vec["comment"].get_str())
        {
            const auto pubkey{ParseHex(vec["given"]["pubkey"].get_str())};
            const auto scheme_id{static_cast<uint8_t>(vec["given"]["schemeId"].getInt<int>())};
            const uint256 script_root{ParseHex(vec["given"]["scriptRoot"].get_str())};
            if (vec["given"].exists("chaincode")) {
                BOOST_CHECK_EQUAL(HexStr(truenorth::ComputeQRH3NoTreeRoot(ParseHex(vec["given"]["chaincode"].get_str()), pubkey)), HexStr(script_root));
            }

            const uint256 key_hash{truenorth::ComputeQRH3KeyHash(pubkey)};
            BOOST_CHECK_EQUAL(HexStr(key_hash), vec["intermediary"]["keyHash"].get_str());
            BOOST_CHECK_EQUAL(TaggedHashHex("TrueNorth/QRH/v3/Key", vec["given"]["pubkey"].get_str()), HexStr(key_hash));
            const uint256 commitment{truenorth::ComputeQRH3Commitment(scheme_id, script_root, key_hash)};
            BOOST_CHECK_EQUAL(HexStr(commitment), vec["intermediary"]["commitment"].get_str());
            BOOST_CHECK_EQUAL(TaggedHashHex("TrueNorth/QRH/v3", vec["intermediary"]["commitmentMessage"].get_str()), HexStr(commitment));

            const CScript script{GetScriptForDestination(WitnessV3QRH{commitment})};
            BOOST_CHECK_EQUAL(HexStr(script), vec["expected"]["scriptPubKey"].get_str());
            const UniValue& addresses{vec["expected"]["addresses"]};
            for (const auto& chain : addresses.getKeys()) {
                SelectParams(ChainTypeFromString(chain).value());
                const std::string& address{addresses[chain].get_str()};
                BOOST_CHECK_EQUAL(EncodeDestination(WitnessV3QRH{commitment}), address);
                const CTxDestination dest{DecodeDestination(address)};
                BOOST_CHECK(std::holds_alternative<WitnessV3QRH>(dest));
                BOOST_CHECK(GetScriptForDestination(dest) == script);
            }

            // A script-path opening carries the key hash and is 66 bytes
            // whatever the key's size. A key-path opening carries the key.
            const Bytes key_opening{ParseHex(vec["expected"]["keyPathOpening"].get_str())};
            const Bytes script_opening{ParseHex(vec["expected"]["scriptPathOpening"].get_str())};
            BOOST_CHECK_EQUAL(key_opening.size(), truenorth::QRH3_OPENING_MIN_SIZE + pubkey.size());
            BOOST_CHECK_EQUAL(script_opening.size(), truenorth::QRH3_SCRIPT_PATH_OPENING_SIZE);
            if (pubkey.size() == 32) {
                QRH3SpendData spenddata;
                spenddata.scheme_id = scheme_id;
                spenddata.pubkey = XOnlyPubKey{pubkey};
                spenddata.script_root = script_root;
                BOOST_CHECK(spenddata.Commitment() == commitment);
                BOOST_CHECK(spenddata.Opening(truenorth::QRH3_SPEND_KEY_PATH) == key_opening);
                BOOST_CHECK(spenddata.Opening(truenorth::QRH3_SPEND_SCRIPT_PATH) == script_opening);
            } else {
                BOOST_CHECK(Bytes(key_opening.begin() + 34, key_opening.end()) == pubkey);
                BOOST_CHECK(Bytes(script_opening.begin() + 34, script_opening.end()) == Bytes(key_hash.begin(), key_hash.end()));
            }
        }
    }
    SelectParams(ChainType::MAIN);
}

BOOST_AUTO_TEST_CASE(p2qrh3_invalid_address_vectors)
{
    const UniValue vectors{LoadVectors()};
    for (const auto& vec : vectors["invalidAddresses"].getValues()) {
        SelectParams(ChainTypeFromString(vec["chain"].get_str()).value());
        const std::string& comment{vec["comment"].get_str()};
        const CTxDestination dest{DecodeDestination(vec["address"].get_str())};
        if (vec.exists("valid_but_not_p2qrh3")) {
            BOOST_CHECK_MESSAGE(IsValidDestination(dest), comment);
            BOOST_CHECK_MESSAGE(!std::holds_alternative<WitnessV3QRH>(dest), comment);
        } else {
            BOOST_CHECK_MESSAGE(!IsValidDestination(dest), comment);
        }
    }
    SelectParams(ChainType::MAIN);
}

BOOST_AUTO_TEST_CASE(p2qrh3_script_tree_vectors)
{
    const UniValue vectors{LoadVectors()};
    for (const auto& vec : vectors["scriptTree"].getValues()) {
        BOOST_TEST_CONTEXT(vec["comment"].get_str())
        {
            const XOnlyPubKey pubkey{ParseHex(vec["given"]["pubkey"].get_str())};
            const uint256 script_root{ParseHex(vec["intermediary"]["scriptRoot"].get_str())};
            std::vector<Leaf> leaves;
            CollectLeaves(vec["given"]["scriptTree"], leaves);
            const UniValue& leaf_hashes{vec["intermediary"]["leafHashes"]};
            const UniValue& controls{vec["expected"]["scriptPathControlBlocks"]};
            BOOST_REQUIRE_EQUAL(leaves.size(), leaf_hashes.size());
            BOOST_REQUIRE_EQUAL(leaves.size(), controls.size());

            // Every leaf's control block proves it against the script root,
            // with the function consensus uses.
            for (size_t i = 0; i < leaves.size(); ++i) {
                const uint256 leaf_hash{ComputeTapleafHash(leaves[i].version, leaves[i].script)};
                BOOST_CHECK_EQUAL(HexStr(leaf_hash), leaf_hashes[i].get_str());
                const Bytes control{ParseHex(controls[i].get_str())};
                BOOST_CHECK_EQUAL(control.at(0), leaves[i].version);
                BOOST_CHECK(ComputeQRH3ScriptRoot(control, leaf_hash) == script_root);
            }

            QRH3SpendData expected;
            expected.scheme_id = static_cast<uint8_t>(vec["given"]["schemeId"].getInt<int>());
            expected.pubkey = pubkey;
            expected.script_root = script_root;
            BOOST_CHECK_EQUAL(HexStr(truenorth::ComputeQRH3KeyHash(pubkey)), vec["intermediary"]["keyHash"].get_str());
            BOOST_CHECK_EQUAL(HexStr(expected.Commitment()), vec["intermediary"]["commitment"].get_str());
            const CScript script{GetScriptForDestination(WitnessV3QRH{expected.Commitment()})};
            BOOST_CHECK_EQUAL(HexStr(script), vec["expected"]["scriptPubKey"].get_str());
            BOOST_CHECK_EQUAL(HexStr(expected.Opening(truenorth::QRH3_SPEND_SCRIPT_PATH)), vec["expected"]["scriptPathOpening"].get_str());
            const UniValue& addresses{vec["expected"]["addresses"]};
            for (const auto& chain : addresses.getKeys()) {
                SelectParams(ChainTypeFromString(chain).value());
                BOOST_CHECK_EQUAL(EncodeDestination(WitnessV3QRH{expected.Commitment()}), addresses[chain].get_str());
            }
            SelectParams(ChainType::MAIN);

            // Where the tree can be written as a descriptor, the descriptor
            // gives the same output and the same control blocks.
            if (!vec["given"].exists("descriptor")) continue;
            FlatSigningProvider keys, out;
            const auto desc{ParseOne(vec["given"]["descriptor"].get_str(), keys, /*require_checksum=*/true)};
            BOOST_CHECK_EQUAL(desc->ToString(), vec["given"]["descriptor"].get_str());
            BOOST_CHECK(ExpandAt(*desc, 0, keys, out) == script);
            QRH3SpendData spenddata;
            BOOST_REQUIRE(out.GetQRH3SpendData(expected.Commitment(), spenddata));
            BOOST_CHECK(spenddata.script_root == script_root);
            BOOST_REQUIRE(spenddata.tree);
            const auto tree_scripts{spenddata.tree->GetSpendData().scripts};
            BOOST_CHECK_EQUAL(tree_scripts.size(), leaves.size());
            for (size_t i = 0; i < leaves.size(); ++i) {
                const auto it{tree_scripts.find({leaves[i].script, leaves[i].version})};
                BOOST_REQUIRE(it != tree_scripts.end());
                BOOST_REQUIRE_EQUAL(it->second.size(), 1U);
                BOOST_CHECK_EQUAL(HexStr(QRH3ControlBlock(*it->second.begin())), controls[i].get_str());
            }
        }
    }
}

BOOST_AUTO_TEST_CASE(p2qrh3_derivation_vectors)
{
    const UniValue vectors{LoadVectors()};
    const UniValue& derivation{vectors["derivation"]};
    const auto seed{ParseHex(derivation["seed"].get_str())};
    CExtKey master;
    master.SetSeed(std::as_bytes(std::span{seed}));

    for (const auto& entry : derivation["chains"].getValues()) {
        SelectParams(ChainTypeFromString(entry["chain"].get_str()).value());
        BOOST_CHECK_EQUAL(EncodeExtKey(master), entry["rootXprv"].get_str());
        const CExtKey account{DeriveExtKey(master, entry["accountPath"].get_str())};
        BOOST_CHECK_EQUAL(EncodeExtKey(account), entry["accountXprv"].get_str());
        BOOST_CHECK_EQUAL(EncodeExtPubKey(account.Neuter()), entry["accountXpub"].get_str());

        // Descriptors parse with their checksums and round-trip unchanged.
        FlatSigningProvider desc_keys;
        std::map<uint32_t, std::unique_ptr<Descriptor>> descs;
        for (const auto& [branch, field] : {std::pair{0U, "receiveDescriptor"}, std::pair{1U, "changeDescriptor"}}) {
            descs[branch] = ParseOne(entry[field].get_str(), desc_keys, /*require_checksum=*/true);
            BOOST_CHECK_EQUAL(descs[branch]->ToString(), entry[field].get_str());
        }

        for (const auto& k : entry["keys"].getValues()) {
            const std::string& path_str{k["path"].get_str()};
            const CExtKey ext{DeriveExtKey(master, path_str)};
            BOOST_CHECK_EQUAL(HexStr(std::span{ext.key.begin(), ext.key.end()}), k["privkey"].get_str());
            const XOnlyPubKey xonly{ext.key.GetPubKey()};
            BOOST_CHECK_EQUAL(HexStr(xonly), k["xonlyPubkey"].get_str());
            BOOST_CHECK_EQUAL(ext.key.GetPubKey()[0] == 0x03, k["fullPubkeyHasOddY"].get_bool());
            BOOST_CHECK_EQUAL(HexStr(ext.chaincode), k["chaincode"].get_str());

            // The no-tree root, from the chain code of the last derivation step.
            QRH3SpendData spenddata;
            spenddata.scheme_id = truenorth::QRH_SCHEME_SCHNORR;
            spenddata.pubkey = xonly;
            spenddata.script_root = truenorth::ComputeQRH3NoTreeRoot(ext.chaincode, xonly);
            BOOST_CHECK_EQUAL(HexStr(spenddata.script_root), k["noTreeRoot"].get_str());
            BOOST_CHECK_EQUAL(HexStr(truenorth::ComputeQRH3KeyHash(xonly)), k["keyHash"].get_str());
            BOOST_CHECK_EQUAL(HexStr(spenddata.Commitment()), k["commitment"].get_str());
            const CScript script{GetScriptForDestination(WitnessV3QRH{spenddata.Commitment()})};
            BOOST_CHECK_EQUAL(HexStr(script), k["scriptPubKey"].get_str());
            BOOST_CHECK_EQUAL(EncodeDestination(WitnessV3QRH{spenddata.Commitment()}), k["address"].get_str());

            // The account descriptor produces the same script at this index.
            const std::vector<uint32_t> path{ParsePath(path_str)};
            FlatSigningProvider out;
            BOOST_CHECK(ExpandAt(*descs.at(path.at(path.size() - 2)), static_cast<int>(path.back()), desc_keys, out) == script);
        }
    }
    SelectParams(ChainType::MAIN);
}

BOOST_AUTO_TEST_CASE(p2qrh3_descriptor_vectors)
{
    const UniValue vectors{LoadVectors()};
    for (const auto& vec : vectors["descriptors"].getValues()) {
        BOOST_TEST_CONTEXT(vec["comment"].get_str())
        {
            FlatSigningProvider keys, out;
            const auto desc{ParseOne(vec["descriptor"].get_str(), keys, /*require_checksum=*/true)};
            BOOST_CHECK_EQUAL(desc->ToString(), vec["descriptor"].get_str());
            const CScript script{ExpandAt(*desc, vec["index"].getInt<int>(), keys, out)};
            BOOST_CHECK_EQUAL(HexStr(script), vec["scriptPubKey"].get_str());
            CTxDestination dest;
            BOOST_REQUIRE(ExtractDestination(script, dest));
            BOOST_CHECK_EQUAL(EncodeDestination(dest), vec["address"].get_str());
            QRH3SpendData spenddata;
            BOOST_REQUIRE(out.GetQRH3SpendData(uint256{std::span<const unsigned char>{script}.subspan(2)}, spenddata));
            BOOST_CHECK_EQUAL(HexStr(spenddata.script_root), vec["scriptRoot"].get_str());
        }
    }
}

BOOST_AUTO_TEST_CASE(p2qrh3_keypath_spending_vectors)
{
    const UniValue vectors{LoadVectors()};
    for (const auto& vec : vectors["keyPathSpending"].getValues()) {
        BOOST_TEST_CONTEXT(vec["comment"].get_str())
        {
            CMutableTransaction tx{ToTx(vec["given"]["rawUnsignedTx"].get_str())};
            const std::vector<CTxOut> utxos{SpentOutputs(vec)};
            PrecomputedTransactionData txdata;
            txdata.Init(tx, std::vector<CTxOut>{utxos}, /*force=*/true);
            CheckTxHashes(vec, txdata);

            for (const auto& input : vec["inputSpending"].getValues()) {
                const int txinpos{input["given"]["txinIndex"].getInt<int>()};
                const int hashtype{input["given"]["hashType"].getInt<int>()};
                const CKey key{ToKey(input["given"]["privkey"].get_str())};
                const XOnlyPubKey xonly{key.GetPubKey()};
                BOOST_CHECK_EQUAL(HexStr(xonly), input["intermediary"]["xonlyPubkey"].get_str());
                BOOST_CHECK_EQUAL(HexStr(truenorth::ComputeQRH3KeyHash(xonly)), input["intermediary"]["keyHash"].get_str());

                // Sign through the wallet path: a descriptor holding the key
                // and the committed script root, then ProduceSignature, which
                // builds the witness.
                FlatSigningProvider keys, provider;
                const auto desc{ParseOne("rawqrh3(" + EncodeSecret(key) + "," + input["given"]["scriptRoot"].get_str() + ")", keys, /*require_checksum=*/false)};
                BOOST_CHECK(ExpandAt(*desc, 0, keys, provider) == utxos.at(txinpos).scriptPubKey);
                desc->ExpandPrivate(0, keys, provider);
                MutableTransactionSignatureCreator creator(tx, txinpos, utxos[txinpos].nValue, &txdata, hashtype);
                SignatureData sigdata;
                BOOST_CHECK(ProduceSignature(provider, creator, utxos[txinpos].scriptPubKey, sigdata));
                BOOST_CHECK(WitnessHex(sigdata.scriptWitness) == StringArray(input["expected"]["witness"]));
                UpdateInput(tx.vin[txinpos], sigdata);

                ScriptExecutionData sed;
                sed.m_annex_init = true;
                sed.m_annex_present = false;
                uint256 sighash;
                BOOST_CHECK(SignatureHashSchnorr(sighash, sed, tx, txinpos, hashtype, SigVersion::TAPROOT, txdata, MissingDataBehavior::FAIL));
                BOOST_CHECK_EQUAL(HexStr(sighash), input["intermediary"]["sigHash"].get_str());
                const auto sigmsg{ParseHex(input["intermediary"]["sigMsg"].get_str())};
                BOOST_CHECK_EQUAL(HexStr((HashWriter{HASHER_TAPSIGHASH} << std::span<const uint8_t>{sigmsg}).GetSHA256()), HexStr(sighash));
            }
            CheckSignedTx(vec, tx, utxos, txdata);
        }
    }
}

BOOST_AUTO_TEST_CASE(p2qrh3_scriptpath_spending_vectors)
{
    const UniValue vectors{LoadVectors()};
    for (const auto& vec : vectors["scriptPathSpending"].getValues()) {
        BOOST_TEST_CONTEXT(vec["comment"].get_str())
        {
            CMutableTransaction tx{ToTx(vec["given"]["rawUnsignedTx"].get_str())};
            const std::vector<CTxOut> utxos{SpentOutputs(vec)};
            PrecomputedTransactionData txdata;
            txdata.Init(tx, std::vector<CTxOut>{utxos}, /*force=*/true);
            CheckTxHashes(vec, txdata);

            for (const auto& input : vec["inputSpending"].getValues()) {
                const int txinpos{input["given"]["txinIndex"].getInt<int>()};
                const int hashtype{input["given"]["hashType"].getInt<int>()};
                const CKey leaf_key{ToKey(input["given"]["leafPrivkey"].get_str())};
                const Bytes pubkey{ParseHex(input["given"]["pubkey"].get_str())};
                std::vector<Leaf> leaves;
                CollectLeaves(input["given"]["scriptTree"], leaves);
                const int leaf_id{input["given"]["leafId"].getInt<int>()};
                const auto leaf{std::find_if(leaves.begin(), leaves.end(), [&](const Leaf& l) { return l.id == leaf_id; })};
                BOOST_REQUIRE(leaf != leaves.end());

                const uint256 leaf_hash{ComputeTapleafHash(leaf->version, leaf->script)};
                BOOST_CHECK_EQUAL(HexStr(leaf_hash), input["intermediary"]["leafHash"].get_str());
                const uint256 script_root{ParseHex(input["intermediary"]["scriptRoot"].get_str())};
                BOOST_CHECK(ComputeQRH3ScriptRoot(ParseHex(input["intermediary"]["controlBlock"].get_str()), leaf_hash) == script_root);
                BOOST_CHECK_EQUAL(HexStr(truenorth::ComputeQRH3KeyHash(pubkey)), input["intermediary"]["keyHash"].get_str());

                // Sign through the wallet path: a qrh3() descriptor of the
                // tree that holds the private key of this leaf only.
                FlatSigningProvider keys, provider;
                const auto desc{ParseOne("qrh3(" + HexStr(pubkey) + "," + TreeDescriptor(input["given"]["scriptTree"], leaf_key) + ")", keys, /*require_checksum=*/false)};
                BOOST_CHECK(ExpandAt(*desc, 0, keys, provider) == utxos.at(txinpos).scriptPubKey);
                desc->ExpandPrivate(0, keys, provider);
                MutableTransactionSignatureCreator creator(tx, txinpos, utxos[txinpos].nValue, &txdata, hashtype);
                SignatureData sigdata;
                BOOST_CHECK(ProduceSignature(provider, creator, utxos[txinpos].scriptPubKey, sigdata));
                BOOST_CHECK(WitnessHex(sigdata.scriptWitness) == StringArray(input["expected"]["witness"]));
                UpdateInput(tx.vin[txinpos], sigdata);

                // No element of the witness contains the committed key.
                for (const auto& element : sigdata.scriptWitness.stack) {
                    BOOST_CHECK(std::search(element.begin(), element.end(), pubkey.begin(), pubkey.end()) == element.end());
                }

                ScriptExecutionData sed;
                sed.m_annex_init = true;
                sed.m_annex_present = false;
                sed.m_tapleaf_hash_init = true;
                sed.m_tapleaf_hash = leaf_hash;
                sed.m_codeseparator_pos_init = true;
                sed.m_codeseparator_pos = 0xFFFFFFFF;
                uint256 sighash;
                BOOST_CHECK(SignatureHashSchnorr(sighash, sed, tx, txinpos, hashtype, SigVersion::TAPSCRIPT, txdata, MissingDataBehavior::FAIL));
                BOOST_CHECK_EQUAL(HexStr(sighash), input["intermediary"]["sigHash"].get_str());
                const auto sigmsg{ParseHex(input["intermediary"]["sigMsg"].get_str())};
                BOOST_CHECK_EQUAL(HexStr((HashWriter{HASHER_TAPSIGHASH} << std::span<const uint8_t>{sigmsg}).GetSHA256()), HexStr(sighash));
            }
            CheckSignedTx(vec, tx, utxos, txdata);
        }
    }
}

BOOST_AUTO_TEST_CASE(p2qrh3_invalid_spending_vectors)
{
    const UniValue vectors{LoadVectors()};
    for (const std::string spend : {"keyPath", "scriptPath"}) {
        const UniValue& base{vectors[spend + "Spending"][0]};
        CMutableTransaction tx{ToTx(base["expected"]["signedTx"].get_str())};
        const std::vector<CTxOut> utxos{SpentOutputs(base)};
        PrecomputedTransactionData txdata;
        txdata.Init(tx, std::vector<CTxOut>{utxos}, /*force=*/true);
        const auto verify{[&](ScriptError& err) {
            return VerifyScript(tx.vin[0].scriptSig, utxos[0].scriptPubKey, &tx.vin[0].scriptWitness, CONSENSUS_FLAGS,
                                MutableTransactionSignatureChecker(&tx, 0, utxos[0].nValue, txdata, MissingDataBehavior::ASSERT_FAIL), &err);
        }};

        // The base transaction's own witness is valid.
        ScriptError err;
        BOOST_REQUIRE(verify(err));

        size_t checked{0};
        for (const auto& vec : vectors["invalidSpending"].getValues()) {
            if (vec["spend"].get_str() != spend) continue;
            const std::string& comment{vec["comment"].get_str()};
            tx.vin[0].scriptWitness.stack = ToStack(vec["witness"]);
            BOOST_CHECK_MESSAGE(!verify(err), comment);
            BOOST_CHECK_MESSAGE(err == SCRIPT_ERRORS.at(vec["scriptError"].get_str()), comment << ": got " << ScriptErrorString(err));
            ++checked;
        }
        BOOST_CHECK_GE(checked, 15U);
    }
}

BOOST_AUTO_TEST_CASE(p2qrh3_upgrade_hook_vectors)
{
    // Outputs committed to a scheme_id or a leaf version without rules. The
    // values kept for upgrades are spends that consensus accepts and policy
    // refuses until a soft fork gives them rules. Every other value fails.
    const UniValue vectors{LoadVectors()};
    size_t hooks{0}, refused{0};
    for (const auto& vec : vectors["upgradeHooks"].getValues()) {
        BOOST_TEST_CONTEXT(vec["comment"].get_str())
        {
            CMutableTransaction tx{ToTx(vec["given"]["rawUnsignedTx"].get_str())};
            const std::vector<CTxOut> utxos{SpentOutputs(vec)};
            tx.vin[0].scriptWitness.stack = ToStack(vec["given"]["witness"]);
            PrecomputedTransactionData txdata;
            txdata.Init(tx, std::vector<CTxOut>{utxos}, /*force=*/true);
            const auto verify{[&](unsigned int flags, ScriptError& err) {
                return VerifyScript(tx.vin[0].scriptSig, utxos[0].scriptPubKey, &tx.vin[0].scriptWitness, flags,
                                    MutableTransactionSignatureChecker(&tx, 0, utxos[0].nValue, txdata, MissingDataBehavior::ASSERT_FAIL), &err);
            }};
            ScriptError err;
            const bool valid{vec["expected"]["consensusValid"].get_bool()};
            BOOST_CHECK_EQUAL(verify(CONSENSUS_FLAGS, err), valid);
            if (valid) {
                BOOST_CHECK(!vec["expected"].exists("scriptError"));
                ++hooks;
            } else {
                BOOST_CHECK_MESSAGE(err == SCRIPT_ERRORS.at(vec["expected"]["scriptError"].get_str()), ScriptErrorString(err));
                ++refused;
            }
            BOOST_CHECK(!verify(STANDARD_SCRIPT_VERIFY_FLAGS, err));
            BOOST_CHECK_MESSAGE(err == SCRIPT_ERRORS.at(vec["expected"]["policyError"].get_str()), ScriptErrorString(err));
        }
    }
    BOOST_CHECK_GE(hooks, 5U);
    BOOST_CHECK_GE(refused, 11U);
}

BOOST_AUTO_TEST_SUITE_END()
