// Copyright (c) 2026 The TrueNorth developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://opensource.org/license/mit/.

// Consensus tests for P2QRH v3 (witness v3), following the test list in
// doc/p2qrh-v3.md. v2 behaviour is covered by truenorth_tests.cpp and
// p2qrh_vector_tests.cpp, which this file leaves unchanged.

#include <addresstype.h>
#include <coins.h>
#include <consensus/amount.h>
#include <crypto/sha256.h>
#include <hash.h>
#include <key.h>
#include <policy/policy.h>
#include <primitives/transaction.h>
#include <pubkey.h>
#include <script/interpreter.h>
#include <script/script.h>
#include <script/script_error.h>
#include <script/solver.h>
#include <test/data/bip341_wallet_vectors.json.h>
#include <test/util/setup_common.h>
#include <truenorth/qrh.h>
#include <uint256.h>
#include <univalue.h>
#include <util/strencodings.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<unsigned char>;
using Stack = std::vector<Bytes>;

constexpr unsigned int FLAGS{SCRIPT_VERIFY_P2SH | SCRIPT_VERIFY_WITNESS | SCRIPT_VERIFY_TAPROOT |
                             SCRIPT_VERIFY_QRH | SCRIPT_VERIFY_QRH3};

Bytes ToBytes(const XOnlyPubKey& key) { return {key.begin(), key.end()}; }
Bytes ToBytes(const uint256& hash) { return {hash.begin(), hash.end()}; }

//! BIP-340's tagged hash, from plain SHA-256.
uint256 SpecTaggedHash(const std::string& tag, std::span<const unsigned char> message)
{
    uint256 tag_hash;
    CSHA256().Write(reinterpret_cast<const unsigned char*>(tag.data()), tag.size()).Finalize(tag_hash.begin());
    uint256 result;
    CSHA256().Write(tag_hash.begin(), 32).Write(tag_hash.begin(), 32).Write(message.data(), message.size()).Finalize(result.begin());
    return result;
}

//! key_hash = TaggedHash("TrueNorth/QRH/v3/Key", pubkey), from the specification.
uint256 KeyHash(std::span<const unsigned char> pubkey) { return SpecTaggedHash("TrueNorth/QRH/v3/Key", pubkey); }

//! scheme_id || spend_type || script_root || key_data, where key_data is the
//! key hash for a script path and the public key for anything else.
Bytes Opening(uint8_t scheme_id, uint8_t spend_type, const uint256& script_root, std::span<const unsigned char> pubkey)
{
    Bytes opening{scheme_id, spend_type};
    opening.insert(opening.end(), script_root.begin(), script_root.end());
    if (spend_type == truenorth::QRH3_SPEND_SCRIPT_PATH) {
        const uint256 key_hash{KeyHash(pubkey)};
        opening.insert(opening.end(), key_hash.begin(), key_hash.end());
    } else {
        opening.insert(opening.end(), pubkey.begin(), pubkey.end());
    }
    return opening;
}

CScript V3Script(const uint256& commitment) { return CScript() << OP_3 << ToByteVector(commitment); }

//! The output committing to a scheme, a script root and a public key.
CScript V3Script(uint8_t scheme_id, const uint256& script_root, std::span<const unsigned char> pubkey)
{
    return V3Script(truenorth::ComputeQRH3Commitment(scheme_id, script_root, truenorth::ComputeQRH3KeyHash(pubkey)));
}

//! A transaction spending a single output with the given scriptPubKey.
//! The BIP-341 precomputation is not forced, so these tests also check that
//! PrecomputedTransactionData recognises an OP_3 output by itself.
struct Spend {
    CAmount amount{50 * COIN};
    CScript script_pubkey;
    CMutableTransaction credit;
    CMutableTransaction tx;
    PrecomputedTransactionData txdata;

    explicit Spend(const CScript& spk) : script_pubkey{spk}
    {
        credit.vin.emplace_back();
        credit.vin[0].scriptSig = CScript() << OP_0 << OP_0;
        credit.vout.emplace_back(amount, script_pubkey);
        tx.vin.emplace_back(COutPoint{credit.GetHash(), 0});
        tx.vout.emplace_back(amount, CScript() << OP_TRUE);
        // The precomputation only considers inputs that carry a witness, as
        // every input does by the time a node validates it. Signature hashes
        // do not commit to the witness, so a placeholder will do.
        tx.vin[0].scriptWitness.stack = {Bytes{0x00}};
        txdata.Init(CTransaction(tx), std::vector<CTxOut>{credit.vout[0]}, /*force=*/false);
    }

    //! BIP-340 signature over the BIP-341 message: key path (TAPROOT) or
    //! script path (TAPSCRIPT, with the leaf hash and no code separator).
    //! A hash type other than SIGHASH_DEFAULT is appended, as BIP-341 says.
    Bytes Sign(const CKey& key, SigVersion sigversion, const uint256* leaf_hash = nullptr, const Bytes* annex = nullptr, uint8_t hash_type = SIGHASH_DEFAULT) const
    {
        ScriptExecutionData execdata;
        execdata.m_annex_init = true;
        execdata.m_annex_present = annex != nullptr;
        if (annex) execdata.m_annex_hash = (HashWriter{} << *annex).GetSHA256();
        if (sigversion == SigVersion::TAPSCRIPT) {
            execdata.m_tapleaf_hash_init = true;
            execdata.m_tapleaf_hash = *leaf_hash;
            execdata.m_codeseparator_pos_init = true;
            execdata.m_codeseparator_pos = 0xFFFFFFFF;
        }
        uint256 sighash;
        BOOST_REQUIRE(SignatureHashSchnorr(sighash, execdata, CTransaction(tx), 0, hash_type, sigversion, txdata, MissingDataBehavior::FAIL));
        Bytes sig(64);
        const uint256 aux{};
        BOOST_REQUIRE(key.SignSchnorr(sighash, sig, /*merkle_root=*/nullptr, aux));
        if (hash_type != SIGHASH_DEFAULT) sig.push_back(hash_type);
        return sig;
    }

    std::pair<bool, ScriptError> Verify(const Stack& stack, unsigned int flags = FLAGS, const CScript* script_sig = nullptr) const
    {
        CScriptWitness witness;
        witness.stack = stack;
        ScriptError err{SCRIPT_ERR_OK};
        const bool ok{VerifyScript(script_sig ? *script_sig : CScript{}, script_pubkey, &witness, flags,
                                   MutableTransactionSignatureChecker{&tx, 0, amount, txdata, MissingDataBehavior::ASSERT_FAIL},
                                   &err)};
        return {ok, err};
    }
};

//! A v3 output with a script tree of two tapscript leaves:
//!   leaf A: <leaf_key> OP_CHECKSIG
//!   leaf B: OP_FALSE
//! and a key path for out_key. The leaf key is not the output key: a script
//! path never uses the committed key.
struct TreeOutput {
    CKey out_key;
    CKey leaf_key;
    Bytes out_pubkey;
    CScript leaf_a;
    CScript leaf_b;
    uint256 leaf_a_hash;
    uint256 leaf_b_hash;
    uint256 root;

    TreeOutput()
    {
        out_key.MakeNewKey(true);
        leaf_key.MakeNewKey(true);
        out_pubkey = ToBytes(XOnlyPubKey{out_key.GetPubKey()});
        leaf_a = CScript() << ToBytes(XOnlyPubKey{leaf_key.GetPubKey()}) << OP_CHECKSIG;
        leaf_b = CScript() << OP_FALSE;
        leaf_a_hash = ComputeTapleafHash(truenorth::QRH3_LEAF_TAPSCRIPT, leaf_a);
        leaf_b_hash = ComputeTapleafHash(truenorth::QRH3_LEAF_TAPSCRIPT, leaf_b);
        root = ComputeTapbranchHash(leaf_a_hash, leaf_b_hash);
    }

    CScript ScriptPubKey() const { return V3Script(truenorth::QRH_SCHEME_SCHNORR, root, out_pubkey); }
    Bytes KeyOpening() const { return Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_KEY_PATH, root, out_pubkey); }
    Bytes ScriptOpening() const { return Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_SCRIPT_PATH, root, out_pubkey); }

    //! Control block for leaf A: leaf_version || leaf B's hash.
    Bytes ControlA() const
    {
        Bytes control{truenorth::QRH3_LEAF_TAPSCRIPT};
        control.insert(control.end(), leaf_b_hash.begin(), leaf_b_hash.end());
        return control;
    }

    //! Valid script-path witness through leaf A, bottom to top.
    Stack ScriptPathStack(const Spend& spend) const
    {
        const Bytes sig{spend.Sign(leaf_key, SigVersion::TAPSCRIPT, &leaf_a_hash)};
        return {sig, Bytes(leaf_a.begin(), leaf_a.end()), ControlA(), ScriptOpening()};
    }
};

} // namespace

BOOST_FIXTURE_TEST_SUITE(qrh3_tests, BasicTestingSetup)

// --- Commitment ---------------------------------------------------------

BOOST_AUTO_TEST_CASE(qrh3_commitment_is_the_specified_tagged_hash)
{
    // Recompute, from BIP-340's definition with plain SHA-256:
    //   key_hash   = TaggedHash("TrueNorth/QRH/v3/Key", pubkey)
    //   commitment = TaggedHash("TrueNorth/QRH/v3", scheme_id || script_root || key_hash)
    const uint256 root{uint256::ONE};
    for (const size_t key_size : {32, 33, 1312}) {
        const Bytes pubkey(key_size, 0x42);
        const uint256 key_hash{SpecTaggedHash("TrueNorth/QRH/v3/Key", pubkey)};
        BOOST_CHECK_EQUAL(truenorth::ComputeQRH3KeyHash(pubkey), key_hash);
        Bytes committed{truenorth::QRH_SCHEME_SCHNORR};
        committed.insert(committed.end(), root.begin(), root.end());
        committed.insert(committed.end(), key_hash.begin(), key_hash.end());
        BOOST_CHECK_EQUAL(committed.size(), 65U);
        BOOST_CHECK_EQUAL(truenorth::ComputeQRH3Commitment(truenorth::QRH_SCHEME_SCHNORR, root, key_hash), SpecTaggedHash("TrueNorth/QRH/v3", committed));
    }
    // The commitment is over the hash of the key, not the key.
    const Bytes pubkey(32, 0x42);
    BOOST_CHECK(truenorth::ComputeQRH3Commitment(truenorth::QRH_SCHEME_SCHNORR, root, uint256{pubkey}) !=
                truenorth::ComputeQRH3Commitment(truenorth::QRH_SCHEME_SCHNORR, root, truenorth::ComputeQRH3KeyHash(pubkey)));
}

BOOST_AUTO_TEST_CASE(qrh3_commitment_differs_from_v2)
{
    const Bytes pubkey(32, 0x42);
    const uint256 v2{truenorth::ComputeQRHCommitment(truenorth::QRH_SCHEME_SCHNORR, pubkey, truenorth::QRH_EMPTY_SCRIPT_ROOT)};
    const uint256 v3{truenorth::ComputeQRH3Commitment(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH_EMPTY_SCRIPT_ROOT, truenorth::ComputeQRH3KeyHash(pubkey))};
    BOOST_CHECK(v2 != v3);
}

BOOST_AUTO_TEST_CASE(qrh3_no_tree_root)
{
    const Bytes chaincode(32, 0x07);
    const Bytes pubkey(32, 0x42);
    const uint256 root{truenorth::ComputeQRH3NoTreeRoot(chaincode, pubkey)};
    BOOST_CHECK(root != truenorth::QRH_EMPTY_SCRIPT_ROOT);
    BOOST_CHECK_EQUAL(root, truenorth::ComputeQRH3NoTreeRoot(chaincode, pubkey));
    BOOST_CHECK(root != truenorth::ComputeQRH3NoTreeRoot(Bytes(32, 0x08), pubkey));
    // Its own tag: not the leaf hash of the same bytes under any version.
    BOOST_CHECK(root != ComputeTapleafHash(truenorth::QRH3_LEAF_TAPSCRIPT, pubkey));
}

// --- Key path -----------------------------------------------------------

BOOST_AUTO_TEST_CASE(qrh3_key_path_valid)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const auto [ok, err] = spend.Verify({spend.Sign(out.out_key, SigVersion::TAPROOT), out.KeyOpening()});
    BOOST_CHECK(ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_OK);
}

BOOST_AUTO_TEST_CASE(qrh3_key_path_no_tree_valid)
{
    CKey key;
    key.MakeNewKey(true);
    const Bytes pubkey{ToBytes(XOnlyPubKey{key.GetPubKey()})};
    for (const uint256& root : {truenorth::ComputeQRH3NoTreeRoot(Bytes(32, 0x07), pubkey), truenorth::QRH_EMPTY_SCRIPT_ROOT}) {
        const Spend spend{V3Script(truenorth::QRH_SCHEME_SCHNORR, root, pubkey)};
        const Bytes opening{Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_KEY_PATH, root, pubkey)};
        const auto [ok, err] = spend.Verify({spend.Sign(key, SigVersion::TAPROOT), opening});
        BOOST_CHECK(ok);
        BOOST_CHECK_EQUAL(err, SCRIPT_ERR_OK);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_key_path_with_annex)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Bytes annex{ANNEX_TAG, 0x01};
    // Valid when the signature commits to the annex...
    auto [ok, err] = spend.Verify({spend.Sign(out.out_key, SigVersion::TAPROOT, nullptr, &annex), out.KeyOpening(), annex});
    BOOST_CHECK(ok);
    // ...and not when it was made without it.
    std::tie(ok, err) = spend.Verify({spend.Sign(out.out_key, SigVersion::TAPROOT), out.KeyOpening(), annex});
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_SCHNORR_SIG);
}

BOOST_AUTO_TEST_CASE(qrh3_key_path_bad_signature)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    Bytes sig{spend.Sign(out.out_key, SigVersion::TAPROOT)};
    sig[0] ^= 0x01;
    const auto [ok, err] = spend.Verify({sig, out.KeyOpening()});
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_SCHNORR_SIG);
}

BOOST_AUTO_TEST_CASE(qrh3_key_path_signature_by_another_key)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const auto [ok, err] = spend.Verify({spend.Sign(out.leaf_key, SigVersion::TAPROOT), out.KeyOpening()});
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_SCHNORR_SIG);
}

BOOST_AUTO_TEST_CASE(qrh3_key_path_witness_size)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Bytes sig{spend.Sign(out.out_key, SigVersion::TAPROOT)};
    auto [ok, err] = spend.Verify({Bytes{0x01}, sig, out.KeyOpening()});
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_KEYPATH_WITNESS_SIZE);
    std::tie(ok, err) = spend.Verify({out.KeyOpening()});
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_KEYPATH_WITNESS_SIZE);
}

// --- Opening and commitment ---------------------------------------------

BOOST_AUTO_TEST_CASE(qrh3_empty_witness)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const auto [ok, err] = spend.Verify({});
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_WITNESS_PROGRAM_WITNESS_EMPTY);
}

BOOST_AUTO_TEST_CASE(qrh3_opening_too_short)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    for (size_t size = 0; size < truenorth::QRH3_OPENING_MIN_SIZE; ++size) {
        Bytes opening{out.KeyOpening()};
        opening.resize(size);
        const auto [ok, err] = spend.Verify({spend.Sign(out.out_key, SigVersion::TAPROOT), opening});
        BOOST_CHECK(!ok);
        BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_OPENING_SIZE);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_commitment_mismatch)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Bytes sig{spend.Sign(out.out_key, SigVersion::TAPROOT)};
    // A wrong pubkey, a wrong script_root and a wrong scheme_id each change
    // the recomputed commitment.
    for (size_t pos : {size_t{0}, size_t{2}, size_t{33}, size_t{34}, size_t{65}}) {
        Bytes opening{out.KeyOpening()};
        opening[pos] ^= 0x01;
        const auto [ok, err] = spend.Verify({sig, opening});
        BOOST_CHECK(!ok);
        BOOST_CHECK_EQUAL(err, SCRIPT_ERR_WITNESS_PROGRAM_MISMATCH);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_v2_commitment_presented_as_v3)
{
    CKey key;
    key.MakeNewKey(true);
    const Bytes pubkey{ToBytes(XOnlyPubKey{key.GetPubKey()})};
    const uint256 v2{truenorth::ComputeQRHCommitment(truenorth::QRH_SCHEME_SCHNORR, pubkey, truenorth::QRH_EMPTY_SCRIPT_ROOT)};
    const Spend spend{V3Script(v2)};
    const Bytes opening{Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_KEY_PATH, truenorth::QRH_EMPTY_SCRIPT_ROOT, pubkey)};
    const auto [ok, err] = spend.Verify({spend.Sign(key, SigVersion::TAPROOT), opening});
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_WITNESS_PROGRAM_MISMATCH);
}

// --- spend_type and key size --------------------------------------------

BOOST_AUTO_TEST_CASE(qrh3_revealed_opening_alone_never_spends)
{
    // Knowing an output's opening must never be enough to spend it, whatever
    // spend_type the spender writes into it.
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    for (int spend_type = 0; spend_type <= 0xff; ++spend_type) {
        const Bytes opening{Opening(truenorth::QRH_SCHEME_SCHNORR, uint8_t(spend_type), out.root, out.out_pubkey)};
        const auto [ok, err] = spend.Verify({opening});
        BOOST_CHECK_MESSAGE(!ok, "spend_type " << spend_type);
        if (spend_type == truenorth::QRH3_SPEND_KEY_PATH) {
            BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_KEYPATH_WITNESS_SIZE);
        } else if (spend_type == truenorth::QRH3_SPEND_SCRIPT_PATH) {
            BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_SCRIPTPATH_WITNESS_SIZE);
        } else {
            BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_SPEND_TYPE);
        }
    }
}

BOOST_AUTO_TEST_CASE(qrh3_unknown_spend_type_fails_whatever_lies_beneath)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Bytes key_sig{spend.Sign(out.out_key, SigVersion::TAPROOT)};
    const Stack script_path{out.ScriptPathStack(spend)};
    for (int spend_type = 2; spend_type <= 0xff; ++spend_type) {
        const Bytes opening{Opening(truenorth::QRH_SCHEME_SCHNORR, uint8_t(spend_type), out.root, out.out_pubkey)};
        // A valid key-path signature beneath...
        auto [ok, err] = spend.Verify({key_sig, opening});
        BOOST_CHECK(!ok);
        BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_SPEND_TYPE);
        // ...or a valid script-path spend beneath.
        Stack stack{script_path};
        stack.back() = opening;
        std::tie(ok, err) = spend.Verify(stack);
        BOOST_CHECK(!ok);
        BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_SPEND_TYPE);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_schnorr_key_must_be_32_bytes_on_the_key_path)
{
    // A commitment made over a 33-byte key opens correctly, and the key path
    // then fails the key size check.
    CKey key;
    key.MakeNewKey(true);
    const CPubKey full{key.GetPubKey()};
    const Bytes pubkey(full.begin(), full.end());
    BOOST_REQUIRE_EQUAL(pubkey.size(), 33U);
    const CScript leaf{CScript() << OP_TRUE};
    const uint256 root{ComputeTapleafHash(truenorth::QRH3_LEAF_TAPSCRIPT, leaf)};
    const Spend spend{V3Script(truenorth::QRH_SCHEME_SCHNORR, root, pubkey)};
    auto [ok, err] = spend.Verify({Bytes(64, 0x01), Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_KEY_PATH, root, pubkey)});
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH_PUBKEY_SIZE);
    // The script path sees only the hash of the key, whatever the key is.
    std::tie(ok, err) = spend.Verify({Bytes(leaf.begin(), leaf.end()), Bytes{truenorth::QRH3_LEAF_TAPSCRIPT},
                                      Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_SCRIPT_PATH, root, pubkey)});
    BOOST_CHECK_MESSAGE(ok, ScriptErrorString(err));
}

BOOST_AUTO_TEST_CASE(qrh3_script_path_does_not_publish_the_key)
{
    // The opening of a script-path spend carries the hash of the committed
    // key. Nothing in the witness contains the key, so a spend through a
    // leaf leaves the key path closed to anyone who only saw that spend.
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Stack script_path{out.ScriptPathStack(spend)};
    BOOST_REQUIRE(spend.Verify(script_path).first);
    const Bytes& opening{script_path.back()};
    BOOST_CHECK_EQUAL(opening.size(), truenorth::QRH3_SCRIPT_PATH_OPENING_SIZE);
    BOOST_CHECK(Bytes(opening.begin() + 34, opening.end()) == ToBytes(KeyHash(out.out_pubkey)));
    for (const Bytes& element : script_path) {
        BOOST_CHECK(std::search(element.begin(), element.end(), out.out_pubkey.begin(), out.out_pubkey.end()) == element.end());
    }
    // A key-path spend does publish it.
    const Bytes key_opening{out.KeyOpening()};
    BOOST_CHECK(Bytes(key_opening.begin() + 34, key_opening.end()) == out.out_pubkey);

    // A script-path opening is exactly 66 bytes.
    for (const size_t key_data_size : {0, 31, 33, 64}) {
        Stack stack{script_path};
        stack.back().resize(truenorth::QRH3_OPENING_MIN_SIZE + key_data_size);
        BOOST_CHECK_EQUAL(spend.Verify(stack).second, SCRIPT_ERR_QRH3_OPENING_SIZE);
    }
    // A wrong key hash does not open the commitment.
    for (const size_t pos : {34, 65}) {
        Stack stack{script_path};
        stack.back()[pos] ^= 0x01;
        BOOST_CHECK_EQUAL(spend.Verify(stack).second, SCRIPT_ERR_WITNESS_PROGRAM_MISMATCH);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_openings_do_not_cross_paths)
{
    // spend_type decides how the opening is read, so an opening made for one
    // path does not open the commitment on the other.
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Bytes key_sig{spend.Sign(out.out_key, SigVersion::TAPROOT)};
    const Stack script_path{out.ScriptPathStack(spend)};

    // The key-path opening, relabelled as a script path: the key is read as
    // a key hash.
    Bytes relabelled{out.KeyOpening()};
    relabelled[1] = truenorth::QRH3_SPEND_SCRIPT_PATH;
    Stack stack{script_path};
    stack.back() = relabelled;
    BOOST_CHECK_EQUAL(spend.Verify(stack).second, SCRIPT_ERR_WITNESS_PROGRAM_MISMATCH);

    // The script-path opening, relabelled as a key path or as anything else:
    // the key hash is read as a key, and hashed again.
    for (int spend_type = 0; spend_type <= 0xff; ++spend_type) {
        if (spend_type == truenorth::QRH3_SPEND_SCRIPT_PATH) continue;
        relabelled = out.ScriptOpening();
        relabelled[1] = uint8_t(spend_type);
        BOOST_CHECK_EQUAL(spend.Verify({key_sig, relabelled}).second, SCRIPT_ERR_WITNESS_PROGRAM_MISMATCH);
    }
}

// --- Scheme hook --------------------------------------------------------

BOOST_AUTO_TEST_CASE(qrh3_inactive_scheme_is_a_hook)
{
    // An inactive scheme kept for upgrades succeeds at consensus once its
    // commitment checks out, whatever its key size, spend_type or the rest
    // of the witness, and is refused by policy.
    const Bytes pq_key(1312, 0x5a); // ML-DSA-44 public key size
    const uint256 root{uint256::ONE};
    for (uint8_t scheme_id : {uint8_t{0xa0}, uint8_t{0xa1}, uint8_t{0xa4}, uint8_t{0xa7}}) {
        const Spend spend{V3Script(scheme_id, root, pq_key)};
        const Bytes opening{Opening(scheme_id, /*spend_type=*/0x07, root, pq_key)};
        auto [ok, err] = spend.Verify({opening});
        BOOST_CHECK(ok);
        BOOST_CHECK_EQUAL(err, SCRIPT_ERR_OK);
        std::tie(ok, err) = spend.Verify({opening}, FLAGS | SCRIPT_VERIFY_DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM);
        BOOST_CHECK(!ok);
        BOOST_CHECK_EQUAL(err, SCRIPT_ERR_DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM);
        // Written as a script path, the opening carries the hash of the key
        // and is 66 bytes whatever the scheme's key size.
        const Bytes script_opening{Opening(scheme_id, truenorth::QRH3_SPEND_SCRIPT_PATH, root, pq_key)};
        BOOST_CHECK_EQUAL(script_opening.size(), truenorth::QRH3_SCRIPT_PATH_OPENING_SIZE);
        BOOST_CHECK(spend.Verify({script_opening}).first);
        // The key itself in a script-path opening does not open it.
        Bytes with_key{opening};
        with_key[1] = truenorth::QRH3_SPEND_SCRIPT_PATH;
        BOOST_CHECK_EQUAL(spend.Verify({with_key}).second, SCRIPT_ERR_QRH3_OPENING_SIZE);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_every_scheme_id)
{
    // All 256 values. 0x01 is active, 0xa0 to 0xa7 are kept for upgrades and
    // succeed, and every other value fails although the opening matches the
    // commitment: an output committed to one by mistake cannot be spent by
    // anyone. Among them are the values a mistake is most likely to produce:
    // 0x00, the witness versions 0x02 and 0x03 (also the first byte of a
    // compressed key), the annex tag 0x50, tapscript's 0xc0 and 0xff.
    const Bytes key(32, 0x5a);
    const uint256 root{uint256::ONE};
    int hooks{0};
    for (int value{0}; value < 256; ++value) {
        const auto scheme_id{uint8_t(value)};
        if (scheme_id == truenorth::QRH_SCHEME_SCHNORR) continue;
        const Spend spend{V3Script(scheme_id, root, key)};
        const bool slot{scheme_id >= 0xa0 && scheme_id <= 0xa7};
        BOOST_CHECK_EQUAL(truenorth::IsQRH3SchemeUpgradeSlot(scheme_id), slot);
        hooks += slot;
        for (uint8_t spend_type : {truenorth::QRH3_SPEND_KEY_PATH, truenorth::QRH3_SPEND_SCRIPT_PATH, uint8_t{0x07}}) {
            // Alone, and over a signature-sized element.
            for (const Stack& stack : {Stack{Opening(scheme_id, spend_type, root, key)},
                                       Stack{Bytes(64, 0x01), Opening(scheme_id, spend_type, root, key)}}) {
                if (scheme_id == ANNEX_TAG && stack.size() == 2) continue; // read as an annex
                auto [ok, err] = spend.Verify(stack);
                BOOST_CHECK_MESSAGE(ok == slot, "scheme_id " << value);
                BOOST_CHECK_MESSAGE(err == (slot ? SCRIPT_ERR_OK : SCRIPT_ERR_QRH_SCHEME_UNKNOWN), "scheme_id " << value << ": " << ScriptErrorString(err));
                // With the discourage flag a slot is refused as upgradable;
                // the others keep their own error.
                std::tie(ok, err) = spend.Verify(stack, FLAGS | SCRIPT_VERIFY_DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM);
                BOOST_CHECK(!ok);
                BOOST_CHECK_MESSAGE(err == (slot ? SCRIPT_ERR_DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM : SCRIPT_ERR_QRH_SCHEME_UNKNOWN), "scheme_id " << value);
                // Without SCRIPT_VERIFY_QRH3 nothing is checked.
                BOOST_CHECK(spend.Verify(stack, FLAGS & ~SCRIPT_VERIFY_QRH3).first);
            }
        }
    }
    BOOST_CHECK_EQUAL(hooks, 8);
    BOOST_CHECK(!truenorth::IsQRH3SchemeUpgradeSlot(truenorth::QRH_SCHEME_SCHNORR));
}

BOOST_AUTO_TEST_CASE(qrh3_inactive_scheme_needs_the_commitment)
{
    // The hook fires only on the output's own commitment: writing a scheme
    // kept for upgrades in the opening of a 0x01 output does not reach it.
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    for (int scheme_id{0xa0}; scheme_id <= 0xa7; ++scheme_id) {
        for (uint8_t spend_type : {truenorth::QRH3_SPEND_KEY_PATH, truenorth::QRH3_SPEND_SCRIPT_PATH}) {
            const Bytes opening{Opening(uint8_t(scheme_id), spend_type, out.root, out.out_pubkey)};
            const auto [ok, err] = spend.Verify({opening});
            BOOST_CHECK(!ok);
            BOOST_CHECK_EQUAL(err, SCRIPT_ERR_WITNESS_PROGRAM_MISMATCH);
        }
    }
    // Nor does a scheme that fails: the commitment is checked first.
    const auto [ok, err] = spend.Verify({Opening(0x02, truenorth::QRH3_SPEND_KEY_PATH, out.root, out.out_pubkey)});
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_WITNESS_PROGRAM_MISMATCH);
}

// --- Script path --------------------------------------------------------

BOOST_AUTO_TEST_CASE(qrh3_script_path_valid)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const auto [ok, err] = spend.Verify(out.ScriptPathStack(spend));
    BOOST_CHECK(ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_OK);
}

BOOST_AUTO_TEST_CASE(qrh3_script_path_bad_signature)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    Stack stack{out.ScriptPathStack(spend)};
    stack[0][5] ^= 0x01;
    const auto [ok, err] = spend.Verify(stack);
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_SCHNORR_SIG);
}

BOOST_AUTO_TEST_CASE(qrh3_script_path_key_path_signature_does_not_fit)
{
    // A key-path signature (ext_flag 0) does not satisfy a tapscript
    // CHECKSIG (ext_flag 1, leaf hash).
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    Stack stack{out.ScriptPathStack(spend)};
    stack[0] = spend.Sign(out.leaf_key, SigVersion::TAPROOT);
    const auto [ok, err] = spend.Verify(stack);
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_SCHNORR_SIG);
}

BOOST_AUTO_TEST_CASE(qrh3_script_path_false_leaf)
{
    // Leaf B is in the tree but evaluates to false.
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    Bytes control{truenorth::QRH3_LEAF_TAPSCRIPT};
    control.insert(control.end(), out.leaf_a_hash.begin(), out.leaf_a_hash.end());
    const auto [ok, err] = spend.Verify({Bytes(out.leaf_b.begin(), out.leaf_b.end()), control, out.ScriptOpening()});
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_EVAL_FALSE);
}

BOOST_AUTO_TEST_CASE(qrh3_script_path_witness_size)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const auto [ok, err] = spend.Verify({out.ControlA(), out.ScriptOpening()});
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_SCRIPTPATH_WITNESS_SIZE);
}

BOOST_AUTO_TEST_CASE(qrh3_script_path_control_size)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Stack valid{out.ScriptPathStack(spend)};
    // Empty, one byte short or long of a node, and 129 nodes.
    for (size_t size : {size_t{0}, size_t{32}, size_t{34}, size_t{1 + 32 * 129}}) {
        Stack stack{valid};
        stack[2].resize(size, 0x00);
        const auto [ok, err] = spend.Verify(stack);
        BOOST_CHECK(!ok);
        BOOST_CHECK_EQUAL(err, SCRIPT_ERR_TAPROOT_WRONG_CONTROL_SIZE);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_script_path_wrong_proof)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Stack valid{out.ScriptPathStack(spend)};
    // A wrong Merkle path node.
    Stack stack{valid};
    stack[2][1] ^= 0x01;
    auto [ok, err] = spend.Verify(stack);
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_SCRIPT_ROOT_MISMATCH);
    // A script not in the tree.
    stack = valid;
    stack[1].push_back(OP_NOP);
    std::tie(ok, err) = spend.Verify(stack);
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_SCRIPT_ROOT_MISMATCH);
    // A different leaf version, which changes the leaf hash.
    stack = valid;
    stack[2][0] = 0xc2;
    std::tie(ok, err) = spend.Verify(stack);
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_SCRIPT_ROOT_MISMATCH);
    // A missing path node.
    stack = valid;
    stack[2].resize(1);
    std::tie(ok, err) = spend.Verify(stack);
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_SCRIPT_ROOT_MISMATCH);
}

BOOST_AUTO_TEST_CASE(qrh3_unknown_leaf_version_is_a_hook)
{
    // A single-leaf tree with a leaf version kept for upgrades: valid once
    // the proof checks out, without running the script, and refused by
    // policy.
    CKey key;
    key.MakeNewKey(true);
    const Bytes pubkey{ToBytes(XOnlyPubKey{key.GetPubKey()})};
    const CScript script{CScript() << OP_RETURN};
    for (uint8_t leaf_version : {uint8_t{0xc2}, uint8_t{0xc4}, uint8_t{0xc8}, uint8_t{0xce}}) {
        const uint256 root{ComputeTapleafHash(leaf_version, script)};
        const Spend spend{V3Script(truenorth::QRH_SCHEME_SCHNORR, root, pubkey)};
        const Stack stack{Bytes(script.begin(), script.end()), Bytes{leaf_version},
                          Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_SCRIPT_PATH, root, pubkey)};
        auto [ok, err] = spend.Verify(stack);
        BOOST_CHECK(ok);
        BOOST_CHECK_EQUAL(err, SCRIPT_ERR_OK);
        std::tie(ok, err) = spend.Verify(stack, FLAGS | SCRIPT_VERIFY_DISCOURAGE_UPGRADABLE_TAPROOT_VERSION);
        BOOST_CHECK(!ok);
        BOOST_CHECK_EQUAL(err, SCRIPT_ERR_DISCOURAGE_UPGRADABLE_TAPROOT_VERSION);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_every_leaf_version)
{
    // All 256 values, each as the only leaf of its own output. 0xc0 runs the
    // script, the even values 0xc2 to 0xce are kept for upgrades and succeed
    // without running it, and every other value fails although the proof
    // matches the script root: that leaf cannot be spent. 0xc1 is one of
    // them, which BIP-341 cannot express and which is what 0xc0 becomes in
    // code that sets a parity bit.
    CKey key;
    key.MakeNewKey(true);
    const Bytes pubkey{ToBytes(XOnlyPubKey{key.GetPubKey()})};
    const CScript script{CScript() << OP_RETURN};
    int hooks{0};
    for (int value{0}; value < 256; ++value) {
        const auto leaf_version{uint8_t(value)};
        const bool slot{value >= 0xc2 && value <= 0xce && value % 2 == 0};
        BOOST_CHECK_EQUAL(truenorth::IsQRH3LeafVersionUpgradeSlot(leaf_version), slot);
        hooks += slot;
        const uint256 root{ComputeTapleafHash(leaf_version, script)};
        const Spend spend{V3Script(truenorth::QRH_SCHEME_SCHNORR, root, pubkey)};
        const Stack stack{Bytes(script.begin(), script.end()), Bytes{leaf_version},
                          Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_SCRIPT_PATH, root, pubkey)};
        const ScriptError expected{leaf_version == truenorth::QRH3_LEAF_TAPSCRIPT ? SCRIPT_ERR_OP_RETURN :
                                   slot                                           ? SCRIPT_ERR_OK :
                                                                                    SCRIPT_ERR_QRH3_LEAF_VERSION};
        auto [ok, err] = spend.Verify(stack);
        BOOST_CHECK_MESSAGE(ok == slot, "leaf version " << value);
        BOOST_CHECK_MESSAGE(err == expected, "leaf version " << value << ": " << ScriptErrorString(err));
        std::tie(ok, err) = spend.Verify(stack, FLAGS | SCRIPT_VERIFY_DISCOURAGE_UPGRADABLE_TAPROOT_VERSION);
        BOOST_CHECK(!ok);
        BOOST_CHECK_MESSAGE(err == (slot ? SCRIPT_ERR_DISCOURAGE_UPGRADABLE_TAPROOT_VERSION : expected), "leaf version " << value);
        BOOST_CHECK(spend.Verify(stack, FLAGS & ~SCRIPT_VERIFY_QRH3).first);
        // The proof is checked first: under another leaf's root, every
        // version fails there.
        const Spend other{V3Script(truenorth::QRH_SCHEME_SCHNORR, uint256::ONE, pubkey)};
        const Stack wrong{stack[0], stack[1], Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_SCRIPT_PATH, uint256::ONE, pubkey)};
        BOOST_CHECK_EQUAL(other.Verify(wrong).second, SCRIPT_ERR_QRH3_SCRIPT_ROOT_MISMATCH);
    }
    BOOST_CHECK_EQUAL(hooks, 7);
}

BOOST_AUTO_TEST_CASE(qrh3_unspendable_leaf_leaves_the_rest_of_the_output)
{
    // A leaf whose version fails locks only itself: the key path and the
    // other leaf of the same output still spend.
    CKey key, leaf_key;
    key.MakeNewKey(true);
    leaf_key.MakeNewKey(true);
    const Bytes pubkey{ToBytes(XOnlyPubKey{key.GetPubKey()})};
    const CScript good{CScript() << ToBytes(XOnlyPubKey{leaf_key.GetPubKey()}) << OP_CHECKSIG};
    const CScript bad{CScript() << OP_TRUE};
    const uint256 good_hash{ComputeTapleafHash(truenorth::QRH3_LEAF_TAPSCRIPT, good)};
    const uint256 bad_hash{ComputeTapleafHash(0xc1, bad)};
    const uint256 root{ComputeTapbranchHash(good_hash, bad_hash)};
    const Spend spend{V3Script(truenorth::QRH_SCHEME_SCHNORR, root, pubkey)};
    const Bytes script_opening{Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_SCRIPT_PATH, root, pubkey)};
    const auto control{[](uint8_t leaf_version, const uint256& sibling) {
        Bytes out{leaf_version};
        out.insert(out.end(), sibling.begin(), sibling.end());
        return out;
    }};

    const auto [bad_ok, bad_err] = spend.Verify({Bytes(bad.begin(), bad.end()), control(0xc1, good_hash), script_opening});
    BOOST_CHECK(!bad_ok);
    BOOST_CHECK_EQUAL(bad_err, SCRIPT_ERR_QRH3_LEAF_VERSION);

    BOOST_CHECK(spend.Verify({spend.Sign(key, SigVersion::TAPROOT), Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_KEY_PATH, root, pubkey)}).first);

    const Bytes leaf_sig{spend.Sign(leaf_key, SigVersion::TAPSCRIPT, &good_hash)};
    BOOST_CHECK(spend.Verify({leaf_sig, Bytes(good.begin(), good.end()), control(truenorth::QRH3_LEAF_TAPSCRIPT, bad_hash), script_opening}).first);
}

BOOST_AUTO_TEST_CASE(qrh3_op_success_in_tapscript)
{
    // Tapscript rules apply unchanged: OP_SUCCESSx succeeds at consensus.
    CKey key;
    key.MakeNewKey(true);
    const Bytes pubkey{ToBytes(XOnlyPubKey{key.GetPubKey()})};
    const CScript script{CScript() << opcodetype(0x50)}; // OP_SUCCESS80
    const uint256 root{ComputeTapleafHash(truenorth::QRH3_LEAF_TAPSCRIPT, script)};
    const Spend spend{V3Script(truenorth::QRH_SCHEME_SCHNORR, root, pubkey)};
    const Stack stack{Bytes(script.begin(), script.end()), Bytes{truenorth::QRH3_LEAF_TAPSCRIPT},
                      Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_SCRIPT_PATH, root, pubkey)};
    auto [ok, err] = spend.Verify(stack);
    BOOST_CHECK(ok);
    std::tie(ok, err) = spend.Verify(stack, FLAGS | SCRIPT_VERIFY_DISCOURAGE_OP_SUCCESS);
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_DISCOURAGE_OP_SUCCESS);
}

// --- Dormant flag, other lengths, P2SH ------------------------------------

BOOST_AUTO_TEST_CASE(qrh3_hash_types)
{
    // v3 signatures take BIP-341's hash types on both paths: 64 bytes for
    // the default, 65 with any other valid type named in the last byte.
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Bytes leaf{out.leaf_a.begin(), out.leaf_a.end()};
    for (const uint8_t hash_type : {0x01, 0x02, 0x03, 0x81, 0x82, 0x83}) {
        const Bytes key_sig{spend.Sign(out.out_key, SigVersion::TAPROOT, nullptr, nullptr, hash_type)};
        BOOST_CHECK_EQUAL(key_sig.size(), 65U);
        BOOST_CHECK(spend.Verify({key_sig, out.KeyOpening()}).first);
        const Bytes leaf_sig{spend.Sign(out.leaf_key, SigVersion::TAPSCRIPT, &out.leaf_a_hash, nullptr, hash_type)};
        BOOST_CHECK(spend.Verify({leaf_sig, leaf, out.ControlA(), out.ScriptOpening()}).first);

        // A signature does not verify under another hash type.
        Bytes relabelled{key_sig};
        relabelled.back() = hash_type == 0x01 ? 0x02 : 0x01;
        BOOST_CHECK_EQUAL(spend.Verify({relabelled, out.KeyOpening()}).second, SCRIPT_ERR_SCHNORR_SIG);
    }
    // The appended byte must be a hash type, and not the default.
    for (const uint8_t bad : {0x00, 0x04, 0x80, 0x84, 0xff}) {
        Bytes key_sig{spend.Sign(out.out_key, SigVersion::TAPROOT)};
        key_sig.push_back(bad);
        BOOST_CHECK_EQUAL(spend.Verify({key_sig, out.KeyOpening()}).second, SCRIPT_ERR_SCHNORR_SIG_HASHTYPE);
        Bytes leaf_sig{spend.Sign(out.leaf_key, SigVersion::TAPSCRIPT, &out.leaf_a_hash)};
        leaf_sig.push_back(bad);
        BOOST_CHECK_EQUAL(spend.Verify({leaf_sig, leaf, out.ControlA(), out.ScriptOpening()}).second, SCRIPT_ERR_SCHNORR_SIG_HASHTYPE);
    }
    // No other signature sizes.
    for (const size_t size : {1, 63, 66}) {
        BOOST_CHECK_EQUAL(spend.Verify({Bytes(size, 0x01), out.KeyOpening()}).second, SCRIPT_ERR_SCHNORR_SIG_SIZE);
        BOOST_CHECK_EQUAL(spend.Verify({Bytes(size, 0x01), leaf, out.ControlA(), out.ScriptOpening()}).second, SCRIPT_ERR_SCHNORR_SIG_SIZE);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_script_path_validation_weight)
{
    // BIP-342's budget: every executed signature check with a signature
    // costs 50, out of the serialized size of the witness plus 50. For v3
    // the witness includes the opening, and an annex if there is one. The
    // leaf checks one signature several times.
    CKey out_key, leaf_key;
    out_key.MakeNewKey(true);
    leaf_key.MakeNewKey(true);
    const Bytes out_pubkey{ToBytes(XOnlyPubKey{out_key.GetPubKey()})};
    const auto within_budget = [](int checks, const Stack& stack) {
        return 50 * checks <= static_cast<int64_t>(GetSerializeSize(stack)) + 50;
    };
    int passed{0}, failed{0}, rescued{0};
    for (int checks = 1; checks <= 8; ++checks) {
        CScript leaf;
        leaf << ToBytes(XOnlyPubKey{leaf_key.GetPubKey()});
        for (int i = 1; i < checks; ++i)
            leaf << OP_2DUP << OP_CHECKSIGVERIFY;
        leaf << OP_CHECKSIG;
        // A tree of this one leaf: the root is its hash and the path is empty.
        const uint256 root{ComputeTapleafHash(truenorth::QRH3_LEAF_TAPSCRIPT, leaf)};
        const Spend spend{V3Script(truenorth::QRH_SCHEME_SCHNORR, root, out_pubkey)};
        const Bytes opening{Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_SCRIPT_PATH, root, out_pubkey)};
        const Bytes control{truenorth::QRH3_LEAF_TAPSCRIPT};
        const Stack stack{spend.Sign(leaf_key, SigVersion::TAPSCRIPT, &root), Bytes(leaf.begin(), leaf.end()), control, opening};

        const auto [ok, err] = spend.Verify(stack);
        BOOST_CHECK_EQUAL(ok, within_budget(checks, stack));
        if (ok) {
            ++passed;
            continue;
        }
        ++failed;
        BOOST_CHECK_EQUAL(err, SCRIPT_ERR_TAPSCRIPT_VALIDATION_WEIGHT);

        // An annex adds its size to the budget.
        const Bytes annex(49, ANNEX_TAG);
        const Stack padded{spend.Sign(leaf_key, SigVersion::TAPSCRIPT, &root, &annex), Bytes(leaf.begin(), leaf.end()), control, opening, annex};
        const bool padded_ok{spend.Verify(padded).first};
        BOOST_CHECK_EQUAL(padded_ok, within_budget(checks, padded));
        if (padded_ok) ++rescued;
    }
    BOOST_CHECK_GE(passed, 2);
    BOOST_CHECK_GE(failed, 2);
    BOOST_CHECK_GE(rescued, 1);
}

BOOST_AUTO_TEST_CASE(qrh3_script_path_proof_depths)
{
    // A path may be empty, for a tree of one leaf, and at most 128 nodes long.
    CKey out_key;
    out_key.MakeNewKey(true);
    const Bytes out_pubkey{ToBytes(XOnlyPubKey{out_key.GetPubKey()})};
    const CScript leaf{CScript() << OP_TRUE};
    uint256 node{ComputeTapleafHash(truenorth::QRH3_LEAF_TAPSCRIPT, leaf)};
    Bytes control{truenorth::QRH3_LEAF_TAPSCRIPT};
    for (size_t depth = 0; depth <= truenorth::QRH3_CONTROL_MAX_NODE_COUNT; ++depth) {
        if (depth == 0 || depth == 1 || depth == truenorth::QRH3_CONTROL_MAX_NODE_COUNT) {
            const Spend spend{V3Script(truenorth::QRH_SCHEME_SCHNORR, node, out_pubkey)};
            const auto [ok, err] = spend.Verify({Bytes(leaf.begin(), leaf.end()), control,
                                                 Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_SCRIPT_PATH, node, out_pubkey)});
            BOOST_CHECK_MESSAGE(ok, ScriptErrorString(err));
            BOOST_CHECK_EQUAL(control.size(), truenorth::QRH3_CONTROL_BASE_SIZE + truenorth::QRH3_CONTROL_NODE_SIZE * depth);
        }
        const Bytes sibling(32, static_cast<unsigned char>(depth + 1));
        control.insert(control.end(), sibling.begin(), sibling.end());
        node = ComputeTapbranchHash(node, sibling);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_scheme_0x50_reads_as_an_annex)
{
    // scheme_id is the first byte of the opening, and an element starting
    // with 0x50 on top of another is an annex. That is why the registry
    // never assigns 0x50: above a signature, such an opening is taken for an
    // annex, and the signature for the opening.
    CKey key;
    key.MakeNewKey(true);
    const Bytes pubkey{ToBytes(XOnlyPubKey{key.GetPubKey()})};
    const Spend spend{V3Script(ANNEX_TAG, uint256::ONE, pubkey)};
    const Bytes opening{Opening(ANNEX_TAG, truenorth::QRH3_SPEND_KEY_PATH, uint256::ONE, pubkey)};
    const auto [ok, err] = spend.Verify({spend.Sign(key, SigVersion::TAPROOT), opening});
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_WITNESS_PROGRAM_MISMATCH);
}

BOOST_AUTO_TEST_CASE(qrh3_dormant_without_flag)
{
    // Before activation a v3 program is unencumbered at consensus: without
    // SCRIPT_VERIFY_QRH3 any spend succeeds, whatever other flags are set,
    // as for Taproot and v2 without their flags. Policy refuses it instead
    // (qrh3_spends_are_non_standard_before_activation).
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Stack garbage{Bytes{0x01}};
    const unsigned int pre{(FLAGS & ~SCRIPT_VERIFY_QRH3) | SCRIPT_VERIFY_DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM};
    auto [ok, err] = spend.Verify(garbage, pre);
    BOOST_CHECK(ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_OK);
    // With the flag, the same witness fails.
    std::tie(ok, err) = spend.Verify(garbage);
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_QRH3_OPENING_SIZE);
}

BOOST_AUTO_TEST_CASE(qrh3_removing_flags_never_fails_a_passing_spend)
{
    // The invariant src/test/fuzz/script_flags.cpp asserts for every soft
    // fork: a spend that passes with some flags passes with any subset.
    // Checked for each kind of passing v3 spend, removing QRH3 while the
    // discourage flags stay set.
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Stack key_path{spend.Sign(out.out_key, SigVersion::TAPROOT), out.KeyOpening()};
    const Stack script_path{out.ScriptPathStack(spend)};
    const unsigned int all{FLAGS | SCRIPT_VERIFY_DISCOURAGE_UPGRADABLE_PUBKEYTYPE | SCRIPT_VERIFY_DISCOURAGE_OP_SUCCESS};
    for (const Stack& stack : {key_path, script_path}) {
        BOOST_CHECK(spend.Verify(stack, all).first);
        BOOST_CHECK(spend.Verify(stack, all & ~SCRIPT_VERIFY_QRH3).first);
        BOOST_CHECK(spend.Verify(stack, (all & ~SCRIPT_VERIFY_QRH3) | SCRIPT_VERIFY_DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM).first);
        BOOST_CHECK(spend.Verify(stack, SCRIPT_VERIFY_P2SH | SCRIPT_VERIFY_WITNESS).first);
    }
    // A hook spend, valid without the discourage flags.
    const Bytes pq_key(64, 0x5a);
    const Spend hook{V3Script(0xa0, uint256::ONE, pq_key)};
    const Stack hook_stack{Opening(0xa0, 0x00, uint256::ONE, pq_key)};
    BOOST_CHECK(hook.Verify(hook_stack).first);
    BOOST_CHECK(hook.Verify(hook_stack, FLAGS & ~SCRIPT_VERIFY_QRH3).first);
    BOOST_CHECK(hook.Verify(hook_stack, (FLAGS & ~SCRIPT_VERIFY_QRH3) | SCRIPT_VERIFY_DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM).first);
}

namespace {
//! Run both input standardness checks on a spend of spend's output.
bool IsStandardSpend(const Spend& spend, const Stack& stack, bool qrh3_active)
{
    CCoinsView base;
    CCoinsViewCache view{&base};
    view.AddCoin(spend.tx.vin[0].prevout, Coin{spend.credit.vout[0], 1, false}, false);
    CMutableTransaction tx{spend.tx};
    tx.vin[0].scriptWitness.stack = stack;
    const CTransaction ctx{tx};
    return AreInputsStandard(ctx, view, qrh3_active) && IsWitnessStandard(ctx, view, qrh3_active);
}
} // namespace

BOOST_AUTO_TEST_CASE(qrh3_output_type)
{
    // A 32-byte witness v3 program is its own output type, standard to create
    // and encoded as a witness address of version 3. Other v3 lengths stay
    // unknown witness programs.
    const TreeOutput out;
    const CScript spk{out.ScriptPubKey()};
    std::vector<Bytes> solutions;
    BOOST_CHECK_EQUAL(Solver(spk, solutions), TxoutType::WITNESS_V3_QRH);
    BOOST_REQUIRE_EQUAL(solutions.size(), 1U);
    BOOST_CHECK(solutions[0] == Bytes(spk.begin() + 2, spk.end()));
    BOOST_CHECK_EQUAL(GetTxnOutputType(TxoutType::WITNESS_V3_QRH), "witness_v3_qrh");
    TxoutType type;
    BOOST_CHECK(IsStandard(spk, type));
    CTxDestination dest;
    BOOST_REQUIRE(ExtractDestination(spk, dest));
    BOOST_CHECK(std::get<WitnessV3QRH>(dest) == WitnessV3QRH{uint256{solutions[0]}});
    BOOST_CHECK(GetScriptForDestination(dest) == spk);

    for (const size_t len : {2, 20, 31, 33, 40}) {
        BOOST_CHECK_EQUAL(Solver(CScript() << OP_3 << Bytes(len, 0x11), solutions), TxoutType::WITNESS_UNKNOWN);
    }
}

BOOST_AUTO_TEST_CASE(qrh3_policy_flags)
{
    // The mempool checks v3 spends against the v3 rules on every chain, so
    // that even a node relaying non-standard transactions only accepts v3
    // spends that are valid with and without v3. Block validity does not use
    // the flag until activation.
    BOOST_CHECK(STANDARD_SCRIPT_VERIFY_FLAGS & SCRIPT_VERIFY_QRH3);
    BOOST_CHECK(!(MANDATORY_SCRIPT_VERIFY_FLAGS & SCRIPT_VERIFY_QRH3));
}

BOOST_AUTO_TEST_CASE(qrh3_spends_are_non_standard_before_activation)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Stack key_path{spend.Sign(out.out_key, SigVersion::TAPROOT), out.KeyOpening()};
    const Stack script_path{out.ScriptPathStack(spend)};
    for (const Stack& stack : {key_path, script_path}) {
        BOOST_CHECK(!IsStandardSpend(spend, stack, /*qrh3_active=*/false));
        BOOST_CHECK(IsStandardSpend(spend, stack, /*qrh3_active=*/true));
    }
    // Other v3 lengths are unknown witness programs whether or not v3 is active.
    const Spend other{CScript() << OP_3 << Bytes(20, 0x11)};
    BOOST_CHECK(!IsStandardSpend(other, {Bytes{0x01}}, /*qrh3_active=*/false));
    BOOST_CHECK(!IsStandardSpend(other, {Bytes{0x01}}, /*qrh3_active=*/true));
}

BOOST_AUTO_TEST_CASE(qrh3_policy_after_activation)
{
    const TreeOutput out;
    const Spend spend{out.ScriptPubKey()};
    const Bytes sig{spend.Sign(out.out_key, SigVersion::TAPROOT)};
    const auto standard = [&](const Stack& stack) { return IsStandardSpend(spend, stack, /*qrh3_active=*/true); };

    // An annex, on either path.
    const Bytes annex{ANNEX_TAG, 0x00};
    BOOST_CHECK(!standard({sig, out.KeyOpening(), annex}));
    Stack script_path{out.ScriptPathStack(spend)};
    script_path.push_back(annex);
    BOOST_CHECK(!standard(script_path));

    // An opening longer than 66 bytes for scheme 0x01.
    Bytes long_opening{out.KeyOpening()};
    long_opening.push_back(0x00);
    BOOST_CHECK(!standard({sig, long_opening}));

    // An inactive scheme, kept for upgrades or not.
    const Bytes pq_key(1312, 0x5a);
    for (uint8_t scheme_id : {uint8_t{0xa0}, uint8_t{0x02}}) {
        const Spend hook{V3Script(scheme_id, uint256::ONE, pq_key)};
        BOOST_CHECK(!IsStandardSpend(hook, {Bytes(2420, 0x01), Opening(scheme_id, truenorth::QRH3_SPEND_KEY_PATH, uint256::ONE, pq_key)}, /*qrh3_active=*/true));
    }

    // A leaf version other than tapscript.
    Stack unknown_leaf{out.ScriptPathStack(spend)};
    unknown_leaf[2][0] = 0xc2;
    BOOST_CHECK(!standard(unknown_leaf));

    // Tapscript stack items: 80 bytes is standard, 81 is not. Policy looks at
    // the shape only, so the leaf need not consume them.
    for (const size_t size : {80, 81}) {
        Stack stack{out.ScriptPathStack(spend)};
        stack.insert(stack.begin(), Bytes(size, 0x01));
        BOOST_CHECK_EQUAL(standard(stack), size <= MAX_STANDARD_TAPSCRIPT_STACK_ITEM_SIZE);
    }

    // A script-path opening of the wrong size.
    Stack long_script_opening{out.ScriptPathStack(spend)};
    long_script_opening.back().push_back(0x00);
    BOOST_CHECK(!standard(long_script_opening));

    // Malformed spends, already invalid by consensus, are refused too. (An
    // empty witness is left to consensus, as for every witness program.)
    BOOST_CHECK(!standard({Bytes(33, 0x01)}));
    BOOST_CHECK(!standard({out.ScriptOpening()}));
    BOOST_CHECK(!standard({Bytes{0x51}, Bytes{}, out.ScriptOpening()}));
}

BOOST_AUTO_TEST_CASE(qrh3_merkle_fold_matches_bip341_vectors)
{
    // v3 trees use BIP-341's TapLeaf and TapBranch unchanged; only the control
    // block differs (no internal key, full-byte leaf version). Convert each
    // control block in Bitcoin's BIP-341 wallet vectors to v3 form and check
    // that it folds to the published Merkle root, then that a v3 output with
    // that root accepts the proof (failing later: at the signature, or at
    // the leaf version, since BIP-341's other example version, 0xfa, is not
    // one v3 keeps for upgrades).
    UniValue tests;
    tests.read(json_tests::bip341_wallet_vectors);
    int checked{0};
    for (const auto& vec : tests["scriptPubKey"].getValues()) {
        if (vec["intermediary"]["merkleRoot"].isNull()) continue;
        const Bytes root_bytes{ParseHex(vec["intermediary"]["merkleRoot"].get_str())};
        const uint256 root{root_bytes};
        const Bytes pubkey(32, 0x42);
        const Spend spend{V3Script(truenorth::QRH_SCHEME_SCHNORR, root, pubkey)};
        std::function<void(const UniValue&)> walk = [&](const UniValue& node) {
            if (node.isNull()) return;
            if (!node.isObject()) {
                walk(node[0]);
                walk(node[1]);
                return;
            }
            const Bytes script{ParseHex(node["script"].get_str())};
            const auto leaf_version{uint8_t(node["leafVersion"].getInt<int>())};
            const Bytes taproot_control{ParseHex(vec["expected"]["scriptPathControlBlocks"][node["id"].getInt<int>()].get_str())};
            Bytes control{uint8_t(taproot_control[0] & TAPROOT_LEAF_MASK)};
            control.insert(control.end(), taproot_control.begin() + TAPROOT_CONTROL_BASE_SIZE, taproot_control.end());
            BOOST_CHECK_EQUAL(control[0], leaf_version);
            BOOST_CHECK_EQUAL(HexStr(ComputeQRH3ScriptRoot(control, ComputeTapleafHash(leaf_version, script))), HexStr(root_bytes));
            const auto [ok, err] = spend.Verify({Bytes(64, 0x01), script, control,
                                                 Opening(truenorth::QRH_SCHEME_SCHNORR, truenorth::QRH3_SPEND_SCRIPT_PATH, root, pubkey)});
            BOOST_CHECK(err != SCRIPT_ERR_QRH3_SCRIPT_ROOT_MISMATCH);
            BOOST_CHECK(err != SCRIPT_ERR_TAPROOT_WRONG_CONTROL_SIZE);
            BOOST_CHECK(!ok);
            BOOST_CHECK_EQUAL(err == SCRIPT_ERR_QRH3_LEAF_VERSION, leaf_version != truenorth::QRH3_LEAF_TAPSCRIPT);
            ++checked;
        };
        walk(vec["given"]["scriptTree"]);
    }
    BOOST_CHECK_GE(checked, 10);
}

BOOST_AUTO_TEST_CASE(qrh3_other_program_lengths_are_not_v3)
{
    const Spend spend{CScript() << OP_3 << Bytes(20, 0x11)};
    auto [ok, err] = spend.Verify({Bytes{0x01}});
    BOOST_CHECK(ok);
    std::tie(ok, err) = spend.Verify({Bytes{0x01}}, FLAGS | SCRIPT_VERIFY_DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM);
    BOOST_CHECK(!ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM);
}

BOOST_AUTO_TEST_CASE(qrh3_p2sh_wrapped_is_not_v3)
{
    const TreeOutput out;
    const CScript redeem{out.ScriptPubKey()};
    const Spend spend{CScript() << OP_HASH160 << ToByteVector(Hash160(redeem)) << OP_EQUAL};
    const CScript script_sig{CScript() << Bytes(redeem.begin(), redeem.end())};
    const auto [ok, err] = spend.Verify({Bytes{0x01}}, FLAGS, &script_sig);
    BOOST_CHECK(ok);
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_OK);
}

// --- Mixed inputs ---------------------------------------------------------

BOOST_AUTO_TEST_CASE(qrh3_mixed_with_v0_input)
{
    // One P2WPKH input and one v3 input in the same transaction, without
    // forcing the precomputation: both the BIP-143 and the BIP-341 data must
    // be prepared, or the checker hits HandleMissingData's assert.
    CKey v0_key;
    v0_key.MakeNewKey(true);
    const CPubKey v0_pubkey{v0_key.GetPubKey()};
    const CScript v0_spk{CScript() << OP_0 << ToByteVector(v0_pubkey.GetID())};
    const TreeOutput out;
    const CAmount amount{10 * COIN};

    CMutableTransaction credit;
    credit.vin.emplace_back();
    credit.vin[0].scriptSig = CScript() << OP_0 << OP_0;
    credit.vout.emplace_back(amount, v0_spk);
    credit.vout.emplace_back(amount, out.ScriptPubKey());

    CMutableTransaction tx;
    tx.vin.emplace_back(COutPoint{credit.GetHash(), 0});
    tx.vin.emplace_back(COutPoint{credit.GetHash(), 1});
    tx.vout.emplace_back(2 * amount, CScript() << OP_TRUE);
    tx.vin[0].scriptWitness.stack = {Bytes{0x00}};
    tx.vin[1].scriptWitness.stack = {Bytes{0x00}};
    PrecomputedTransactionData txdata;
    txdata.Init(CTransaction(tx), std::vector<CTxOut>{credit.vout[0], credit.vout[1]}, /*force=*/false);

    // Input 0: P2WPKH.
    const CScript script_code{CScript() << OP_DUP << OP_HASH160 << ToByteVector(v0_pubkey.GetID()) << OP_EQUALVERIFY << OP_CHECKSIG};
    const uint256 v0_hash{SignatureHash(script_code, tx, 0, SIGHASH_ALL, amount, SigVersion::WITNESS_V0, &txdata)};
    Bytes v0_sig;
    BOOST_REQUIRE(v0_key.Sign(v0_hash, v0_sig));
    v0_sig.push_back(SIGHASH_ALL);
    CScriptWitness v0_witness;
    v0_witness.stack = {v0_sig, Bytes(v0_pubkey.begin(), v0_pubkey.end())};

    // Input 1: v3 key path.
    ScriptExecutionData execdata;
    execdata.m_annex_init = true;
    execdata.m_annex_present = false;
    uint256 v3_hash;
    BOOST_REQUIRE(SignatureHashSchnorr(v3_hash, execdata, CTransaction(tx), 1, SIGHASH_DEFAULT, SigVersion::TAPROOT, txdata, MissingDataBehavior::FAIL));
    Bytes v3_sig(64);
    const uint256 aux{};
    BOOST_REQUIRE(out.out_key.SignSchnorr(v3_hash, v3_sig, nullptr, aux));
    CScriptWitness v3_witness;
    v3_witness.stack = {v3_sig, out.KeyOpening()};

    ScriptError err;
    BOOST_CHECK(VerifyScript(CScript{}, v0_spk, &v0_witness, FLAGS,
                             MutableTransactionSignatureChecker{&tx, 0, amount, txdata, MissingDataBehavior::ASSERT_FAIL}, &err));
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_OK);
    BOOST_CHECK(VerifyScript(CScript{}, out.ScriptPubKey(), &v3_witness, FLAGS,
                             MutableTransactionSignatureChecker{&tx, 1, amount, txdata, MissingDataBehavior::ASSERT_FAIL}, &err));
    BOOST_CHECK_EQUAL(err, SCRIPT_ERR_OK);
}

BOOST_AUTO_TEST_SUITE_END()
