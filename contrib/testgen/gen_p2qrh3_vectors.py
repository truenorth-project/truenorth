#!/usr/bin/env python3
# Copyright (c) 2026 The TrueNorth developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://opensource.org/license/mit/.
'''
Generate P2QRH v3 wallet test vectors (src/test/data/p2qrh3_wallet_vectors.json).

Everything here is computed with the functional test framework's own
secp256k1, BIP340, bech32m and BIP341 sighash code, not with truenorthd.
src/test/p2qrh3_vector_tests.cpp checks every value against TrueNorth Core,
so the two implementations have to agree. See doc/p2qrh-v3.md.

Usage: gen_p2qrh3_vectors.py > src/test/data/p2qrh3_wallet_vectors.json
'''

import hashlib
import json
import os
import sys

sys.path.append(os.path.dirname(__file__))
sys.path.append(os.path.join(os.path.dirname(__file__), '../../test/functional'))

from gen_p2qrh_vectors import (  # noqa: E402
    AUX_RAND,
    CHAINS,
    HARDENED,
    HRPS,
    MNEMONIC,
    ExtKey,
    compressed_pubkey,
    make_tx,
    p2wpkh_script,
    path_str,
)
from test_framework.descriptors import descsum_create  # noqa: E402
from test_framework.key import H_POINT, TaggedHash, compute_xonly_pubkey, sign_schnorr, verify_schnorr  # noqa: E402
from test_framework.messages import CTxInWitness, CTxOut, ser_string  # noqa: E402
from test_framework.script import (  # noqa: E402
    BIP341_sha_amounts,
    BIP341_sha_outputs,
    BIP341_sha_prevouts,
    BIP341_sha_scriptpubkeys,
    BIP341_sha_sequences,
    CScript,
    OP_3,
    OP_CHECKSIG,
    OP_TRUE,
    TaprootSignatureHash,
    TaprootSignatureMsg,
    hash160,
)
from test_framework.segwit_addr import Encoding, bech32_encode, convertbits, encode_segwit_address  # noqa: E402

COMMITMENT_TAG = "TrueNorth/QRH/v3"
KEY_TAG = "TrueNorth/QRH/v3/Key"
NOTREE_TAG = "TrueNorth/QRH/v3/NoTree"
SCHEME_SCHNORR = 0x01
SPEND_KEY_PATH = 0x00
SPEND_SCRIPT_PATH = 0x01
LEAF_TAPSCRIPT = 0xc0
# Kept for upgrades: an inactive scheme_id of 0xa0 to 0xa7, and the even leaf
# versions 0xc2 to 0xce, succeed at consensus. Every other value fails.
SCHEME_UPGRADE_FIRST = 0xa0
SCHEME_UPGRADE_LAST = 0xa7
LEAF_UPGRADE_FIRST = 0xc2
LEAF_UPGRADE_LAST = 0xce
ZERO_ROOT = bytes(32)
UNSPENDABLE = bytes.fromhex(H_POINT)

# No derivation path is defined for v3 yet. The vectors use account 1 of the
# P2QRH purpose, so that their keys are not those of the v2 vectors.
EXAMPLE_PURPOSE = 88
EXAMPLE_ACCOUNT = 1


def priv(n):
    return n.to_bytes(32, "big")


def xonly(privkey):
    return compute_xonly_pubkey(privkey)[0]


def key_hash(pubkey):
    return TaggedHash(KEY_TAG, pubkey)


def commitment_message(scheme_id, script_root, pubkey):
    return bytes([scheme_id]) + script_root + key_hash(pubkey)


def commitment(scheme_id, script_root, pubkey):
    return TaggedHash(COMMITMENT_TAG, commitment_message(scheme_id, script_root, pubkey))


def no_tree_root(chaincode, pubkey):
    return TaggedHash(NOTREE_TAG, chaincode + pubkey)


def v3_script(scheme_id, script_root, pubkey):
    return CScript([OP_3, commitment(scheme_id, script_root, pubkey)])


def opening(scheme_id, spend_type, script_root, pubkey):
    """scheme_id || spend_type || script_root || key_data: the key hash on the
    script path, the key on any other."""
    key_data = key_hash(pubkey) if spend_type == SPEND_SCRIPT_PATH else pubkey
    return bytes([scheme_id, spend_type]) + script_root + key_data


def addresses(program):
    return {chain: encode_segwit_address(hrp, 3, program) for chain, hrp in HRPS.items()}


def pk_script(pubkey):
    return CScript([pubkey, OP_CHECKSIG])


# --- Script trees (BIP-341's TapLeaf and TapBranch, unchanged) --------------

def leaf(leaf_id, script, version=LEAF_TAPSCRIPT):
    return {"id": leaf_id, "script": bytes(script), "leafVersion": version}


def tapleaf_hash(node):
    return TaggedHash("TapLeaf", bytes([node["leafVersion"]]) + ser_string(node["script"]))


def tapbranch_hash(a, b):
    return TaggedHash("TapBranch", min(a, b) + max(a, b))


def tree_root(tree):
    """Return (root, {leaf id: (leaf hash, path)}) for a leaf or a [left, right] pair."""
    if isinstance(tree, dict):
        return tapleaf_hash(tree), {tree["id"]: (tapleaf_hash(tree), [])}
    left_hash, left = tree_root(tree[0])
    right_hash, right = tree_root(tree[1])
    for _, path in left.values():
        path.append(right_hash)
    for _, path in right.values():
        path.append(left_hash)
    return tapbranch_hash(left_hash, right_hash), {**left, **right}


def control_block(node, path):
    """leaf_version || path: no internal key and no parity bit."""
    return bytes([node["leafVersion"]]) + b"".join(path)


def leaves_of(tree):
    return [tree] if isinstance(tree, dict) else leaves_of(tree[0]) + leaves_of(tree[1])


def tree_json(tree):
    if isinstance(tree, dict):
        return {"id": tree["id"], "script": tree["script"].hex(), "leafVersion": tree["leafVersion"]}
    return [tree_json(tree[0]), tree_json(tree[1])]


def tree_descriptor(tree):
    """TREE as qrh3() writes it, for trees of pk() tapscript leaves."""
    if isinstance(tree, dict):
        assert tree["leafVersion"] == LEAF_TAPSCRIPT and len(tree["script"]) == 34
        return f"pk({tree['script'][1:33].hex()})"
    return "{" + tree_descriptor(tree[0]) + "," + tree_descriptor(tree[1]) + "}"


# --- Vectors ----------------------------------------------------------------

def commitment_vectors():
    key_1, key_3 = xonly(priv(1)), xonly(priv(3))
    key_b7 = xonly(bytes.fromhex("b7e151628aed2a6abf7158809cf4f3c762e7160f38b4da56a784d9045190cfef"))
    chaincode = hashlib.sha256(b"an example chain code").digest()
    large_key = bytes(i % 251 for i in range(1312))
    cases = [
        (SCHEME_SCHNORR, key_1, ZERO_ROOT, None,
         "key of private key 1, with no script tree and no chain code: the script root is zero"),
        (SCHEME_SCHNORR, key_3, bytes(range(32)), None,
         "key of private key 3, whose full public key has odd Y, with an arbitrary script root"),
        (SCHEME_SCHNORR, key_b7, no_tree_root(chaincode, key_b7), chaincode,
         "no script tree, and a key derived with the given chain code: the script root is the no-tree root"),
        (SCHEME_UPGRADE_FIRST, large_key, bytes(reversed(range(32))), None,
         "scheme_id 0xa0, kept for a scheme added later, with a 1312-byte key. No scheme is active under it, "
         "so a wallet must not create this address; the vector shows that a key of any size enters the "
         "commitment through its 32-byte hash"),
    ]
    vectors = []
    for scheme_id, pubkey, script_root, chaincode_given, comment in cases:
        program = commitment(scheme_id, script_root, pubkey)
        given = {"schemeId": scheme_id, "pubkey": pubkey.hex(), "scriptRoot": script_root.hex()}
        if chaincode_given is not None:
            given["chaincode"] = chaincode_given.hex()
        vectors.append({
            "comment": comment,
            "given": given,
            "intermediary": {
                "keyHash": key_hash(pubkey).hex(),
                "commitmentMessage": commitment_message(scheme_id, script_root, pubkey).hex(),
                "commitment": program.hex(),
            },
            "expected": {
                "scriptPubKey": CScript([OP_3, program]).hex(),
                "addresses": addresses(program),
                "keyPathOpening": opening(scheme_id, SPEND_KEY_PATH, script_root, pubkey).hex(),
                "scriptPathOpening": opening(scheme_id, SPEND_SCRIPT_PATH, script_root, pubkey).hex(),
            },
        })
    return vectors


def invalid_address_vectors():
    program = commitment(SCHEME_SCHNORR, ZERO_ROOT, xonly(priv(1)))
    good = encode_segwit_address("north", 3, program)
    return [
        {"address": bech32_encode(Encoding.BECH32, "north", [3] + convertbits(program, 8, 5)), "chain": "main",
         "comment": "witness v3 with a bech32 (BIP173) checksum; v1+ requires bech32m"},
        {"address": encode_segwit_address("tnorth4", 3, program), "chain": "main",
         "comment": "valid testnet4 P2QRH v3 address, so invalid on mainnet"},
        {"address": good.upper()[:10] + good[10:], "chain": "main", "comment": "mixed case"},
        {"address": good[:-1] + ("q" if good[-1] != "q" else "p"), "chain": "main", "comment": "bad checksum"},
        {"address": encode_segwit_address("north", 2, program), "chain": "main", "valid_but_not_p2qrh3": True,
         "comment": "the same 32 bytes as a witness v2 program are a P2QRH v2 address, NOT v3; "
                    "the version is part of the address"},
        {"address": bech32_encode(Encoding.BECH32M, "north", [3] + convertbits(program[:20], 8, 5)), "chain": "main",
         "valid_but_not_p2qrh3": True,
         "comment": "witness v3 with a 20-byte program decodes as an unknown witness program, NOT P2QRH v3; "
                    "a wallet must not treat it as P2QRH v3 or send to it as one"},
    ]


def script_tree_vectors():
    a, b, c, d = (pk_script(xonly(priv(n))) for n in (31, 32, 33, 34))
    committed = xonly(priv(30))
    cases = [
        (committed, leaf(0, a), "a tree of one leaf: the script root is the leaf hash and the path is empty"),
        (committed, [leaf(0, a), leaf(1, b)], "two leaves"),
        (UNSPENDABLE, [leaf(0, a), [leaf(1, b), leaf(2, c)]],
         "three leaves at different depths, under BIP-341's unspendable key H: an output that can only be "
         "spent by script path"),
        (committed, [[leaf(0, a), leaf(1, b)], [leaf(2, c), leaf(3, d, 0xc1)]],
         "four leaves, one with leaf version 0xc1. A v3 control block has no parity bit, so the leaf hash "
         "takes the whole byte and 0xc1 is not 0xc0. 0xc1 is not kept for upgrades: that leaf can never be "
         "spent, the other three can, and a wallet must not create one"),
    ]
    vectors = []
    for pubkey, tree, comment in cases:
        root, proofs = tree_root(tree)
        leaves = leaves_of(tree)
        program = commitment(SCHEME_SCHNORR, root, pubkey)
        vector = {
            "comment": comment,
            "given": {"schemeId": SCHEME_SCHNORR, "pubkey": pubkey.hex(), "scriptTree": tree_json(tree)},
            "intermediary": {
                "leafHashes": [proofs[node["id"]][0].hex() for node in leaves],
                "scriptRoot": root.hex(),
                "keyHash": key_hash(pubkey).hex(),
                "commitment": program.hex(),
            },
            "expected": {
                "scriptPubKey": CScript([OP_3, program]).hex(),
                "addresses": addresses(program),
                "scriptPathControlBlocks": [control_block(node, proofs[node["id"]][1]).hex() for node in leaves],
                "scriptPathOpening": opening(SCHEME_SCHNORR, SPEND_SCRIPT_PATH, root, pubkey).hex(),
            },
        }
        if all(node["leafVersion"] == LEAF_TAPSCRIPT for node in leaves):
            vector["given"]["descriptor"] = descsum_create(f"qrh3({pubkey.hex()},{tree_descriptor(tree)})")
        vectors.append(vector)
    return vectors


def derived_key(master, chain, path):
    key = master.derive_path(path)
    pubkey, negated = compute_xonly_pubkey(key.priv)
    root = no_tree_root(key.chaincode, pubkey)
    program = commitment(SCHEME_SCHNORR, root, pubkey)
    return {
        "path": path_str(path),
        "privkey": key.priv.hex(),
        "xonlyPubkey": pubkey.hex(),
        "fullPubkeyHasOddY": negated,
        "chaincode": key.chaincode.hex(),
        "noTreeRoot": root.hex(),
        "keyHash": key_hash(pubkey).hex(),
        "commitment": program.hex(),
        "scriptPubKey": CScript([OP_3, program]).hex(),
        "address": encode_segwit_address(HRPS[chain], 3, program),
    }


def derivation_vectors():
    seed = hashlib.pbkdf2_hmac("sha512", MNEMONIC.encode(), b"mnemonic", 2048)
    master = ExtKey.from_seed(seed)
    master_fp = hash160(compressed_pubkey(master.priv))[:4]
    out = {
        "comment": "qrh3(KEY) commits to the no-tree root TaggedHash(\"TrueNorth/QRH/v3/NoTree\", chaincode || pubkey), "
                   "with the chain code that the last derivation step produced with the key. No derivation path is "
                   "defined for v3 yet: the account path here is an example.",
        "mnemonic": MNEMONIC, "passphrase": "", "seed": seed.hex(), "chains": [],
    }
    for chain in ("main", "testnet4"):
        account_path = [EXAMPLE_PURPOSE | HARDENED, CHAINS[chain]["coin_type"] | HARDENED, EXAMPLE_ACCOUNT | HARDENED]
        account = master.derive_path(account_path)
        origin = master_fp.hex() + path_str(account_path)[1:]
        entry = {
            "chain": chain,
            "rootXprv": master.xprv(chain),
            "accountPath": path_str(account_path),
            "accountXprv": account.xprv(chain),
            "accountXpub": account.xpub(chain),
            "receiveDescriptor": descsum_create(f"qrh3([{origin}]{account.xpub(chain)}/0/*)"),
            "changeDescriptor": descsum_create(f"qrh3([{origin}]{account.xpub(chain)}/1/*)"),
            "keys": [derived_key(master, chain, account_path + [branch, index])
                     for branch, indexes in ((0, (0, 1, 2)), (1, (0,))) for index in indexes],
        }
        out["chains"].append(entry)
    return out


def descriptor_vectors(derivation):
    """Descriptor forms other than a ranged qrh3(KEY), on mainnet."""
    seed = bytes.fromhex(derivation["seed"])
    master = ExtKey.from_seed(seed)
    main = derivation["chains"][0]
    account_path = [EXAMPLE_PURPOSE | HARDENED, CHAINS["main"]["coin_type"] | HARDENED, EXAMPLE_ACCOUNT | HARDENED]
    account = master.derive_path(account_path)
    account_pubkey = compressed_pubkey(account.priv)[1:]
    raw_key = xonly(priv(41))
    given_root = hashlib.sha256(b"an example script root").digest()

    def entry(descriptor, index, script_root, pubkey, comment):
        program = commitment(SCHEME_SCHNORR, script_root, pubkey)
        return {
            "comment": comment,
            "descriptor": descsum_create(descriptor),
            "index": index,
            "scriptRoot": script_root.hex(),
            "scriptPubKey": CScript([OP_3, program]).hex(),
            "address": encode_segwit_address(HRPS["main"], 3, program),
        }

    vectors = [
        entry(f"qrh3({raw_key.hex()})", 0, ZERO_ROOT, raw_key,
              "a raw key has no chain code: the script root is zero"),
        entry(f"qrh3({main['accountXpub']})", 0, no_tree_root(account.chaincode, account_pubkey), account_pubkey,
              "an extended key used as it is: the no-tree root uses its own chain code"),
        entry(f"rawqrh3({raw_key.hex()},{given_root.hex()})", 0, given_root, raw_key,
              "rawqrh3(KEY,ROOT) commits to the script root as given, in the byte order of the opening"),
    ]
    for index in (0, 1):
        leaf_keys = [xonly(master.derive_path(account_path + [branch, index]).priv) for branch in (2, 3)]
        root, _ = tree_root([leaf(0, pk_script(leaf_keys[0])), leaf(1, pk_script(leaf_keys[1]))])
        vectors.append(entry(
            f"qrh3({H_POINT},{{pk({main['accountXpub']}/2/*),pk({main['accountXpub']}/3/*)}})", index, root, UNSPENDABLE,
            f"a ranged tree of two pk() leaves under the unspendable key H, at index {index}: with a tree, the "
            "script root is the tree's, whatever chain codes the keys have"))
    return vectors


def tx_hashes(tx, utxos):
    return {
        "hashAmounts": BIP341_sha_amounts(utxos).hex(),
        "hashOutputs": BIP341_sha_outputs(tx).hex(),
        "hashPrevouts": BIP341_sha_prevouts(tx).hex(),
        "hashScriptPubkeys": BIP341_sha_scriptpubkeys(utxos).hex(),
        "hashSequences": BIP341_sha_sequences(tx).hex(),
    }


def finish(vector, tx, witnesses):
    tx.wit.vtxinwit = [CTxInWitness() for _ in tx.vin]
    for txinwit, witness in zip(tx.wit.vtxinwit, witnesses):
        txinwit.scriptWitness.stack = witness
    vector["expected"] = {"signedTx": tx.serialize_with_witness().hex(), "txid": tx.txid_hex, "wtxid": tx.wtxid_hex}
    return vector


def schnorr_sign(privkey, sighash, hash_type):
    sig = sign_schnorr(privkey, sighash, AUX_RAND)
    assert verify_schnorr(xonly(privkey), sig, sighash)
    return sig + (bytes([hash_type]) if hash_type != 0 else b"")


def key_path_vector(comment, signers, amounts, hash_types, outputs, inputs, locktime=0):
    """signers: (privkey, script_root) per input."""
    utxos = [CTxOut(amount, v3_script(SCHEME_SCHNORR, root, xonly(privkey))) for (privkey, root), amount in zip(signers, amounts)]
    tx = make_tx(inputs, outputs, locktime)
    vector = {
        "comment": comment,
        "given": {
            "rawUnsignedTx": tx.serialize_without_witness().hex(),
            "utxosSpent": [{"scriptPubKey": u.scriptPubKey.hex(), "amount": u.nValue} for u in utxos],
        },
        "intermediary": tx_hashes(tx, utxos),
        "inputSpending": [],
    }
    witnesses = []
    for index, ((privkey, root), hash_type) in enumerate(zip(signers, hash_types)):
        msg = TaprootSignatureMsg(tx, utxos, hash_type, index)
        sighash = TaprootSignatureHash(tx, utxos, hash_type, index)
        pubkey = xonly(privkey)
        witness = [schnorr_sign(privkey, sighash, hash_type), opening(SCHEME_SCHNORR, SPEND_KEY_PATH, root, pubkey)]
        witnesses.append(witness)
        vector["inputSpending"].append({
            "given": {"txinIndex": index, "privkey": privkey.hex(), "scriptRoot": root.hex(), "hashType": hash_type},
            "intermediary": {"xonlyPubkey": pubkey.hex(), "keyHash": key_hash(pubkey).hex(), "sigMsg": msg.hex(), "sigHash": sighash.hex()},
            "expected": {"witness": [w.hex() for w in witness]},
        })
    return finish(vector, tx, witnesses)


def key_path_vectors(derivation):
    keys = derivation["chains"][0]["keys"]
    derived = [(bytes.fromhex(k["privkey"]), bytes.fromhex(k["noTreeRoot"])) for k in keys]
    receive0, receive1, receive2, change0 = derived
    change_script = CScript(bytes.fromhex(keys[3]["scriptPubKey"]))
    path = derivation["chains"][0]["accountPath"]
    simple = key_path_vector(
        f"one P2QRH v3 input ({path}/0/0) paying a P2WPKH address with P2QRH v3 change ({path}/1/0); SIGHASH_DEFAULT",
        [receive0], [5_000_000_000], [0x00],
        [(1_000_000_000, p2wpkh_script(priv(7))), (3_999_990_000, change_script)],
        [("9a2f6d4e4b3c2a19087f6e5d4c3b2a1908f7e6d5c4b3a29180f7e6d5c4b3a291", 1, 0xfffffffd)],
    )
    # Every sighash type, one per input. SINGLE inputs sit at indexes that have
    # a matching output. The last three keys have no chain code and commit to
    # a zero root.
    hash_types = [0x03, 0x83, 0x00, 0x01, 0x02, 0x81, 0x82]
    signers = [receive0, receive1, receive2, change0, (priv(11), ZERO_ROOT), (priv(12), ZERO_ROOT), (priv(13), ZERO_ROOT)]
    inputs = [(f"{i + 1:02x}" * 32, i % 3, 0xffffffff - i) for i in range(len(signers))]
    every_hash_type = key_path_vector(
        "seven P2QRH v3 inputs, one per sighash type (SINGLE, SINGLE|ANYONECANPAY, DEFAULT, ALL, NONE, ALL|ANYONECANPAY, NONE|ANYONECANPAY)",
        signers, [100_000_000 * (i + 1) for i in range(len(signers))], hash_types,
        [(250_000_000, v3_script(SCHEME_SCHNORR, ZERO_ROOT, xonly(priv(21)))), (300_000_000, p2wpkh_script(priv(22)))],
        inputs, locktime=500_000,
    )
    return [simple, every_hash_type]


def script_path_vector():
    """Two inputs spent through a leaf each: one under the unspendable key,
    one under a key that could have signed."""
    leaf_privs = {0: priv(51), 1: priv(52), 2: priv(53), 3: priv(54), 4: priv(55)}
    tree_a = [leaf(0, pk_script(xonly(leaf_privs[0]))), leaf(1, pk_script(xonly(leaf_privs[1])))]
    tree_b = [leaf(2, pk_script(xonly(leaf_privs[2]))), [leaf(3, pk_script(xonly(leaf_privs[3]))), leaf(4, pk_script(xonly(leaf_privs[4])))]]
    spends = [
        (UNSPENDABLE, tree_a, 0, 0x00, 200_000_000),
        (xonly(priv(50)), tree_b, 4, 0x81, 300_000_000),
    ]
    utxos = []
    for pubkey, tree, _, _, amount in spends:
        root, _ = tree_root(tree)
        utxos.append(CTxOut(amount, v3_script(SCHEME_SCHNORR, root, pubkey)))
    tx = make_tx([("aa" * 32, 0, 0xfffffffd), ("bb" * 32, 3, 0xfffffffe)],
                 [(499_980_000, v3_script(SCHEME_SCHNORR, ZERO_ROOT, xonly(priv(21))))], locktime=0)
    vector = {
        "comment": "two P2QRH v3 inputs spent by script path: a leaf at depth 1 under the unspendable key H with "
                   "SIGHASH_DEFAULT, and a leaf at depth 2 with SIGHASH_ALL|ANYONECANPAY. The opening carries the "
                   "hash of the committed key, so neither witness contains that key",
        "given": {
            "rawUnsignedTx": tx.serialize_without_witness().hex(),
            "utxosSpent": [{"scriptPubKey": u.scriptPubKey.hex(), "amount": u.nValue} for u in utxos],
        },
        "intermediary": tx_hashes(tx, utxos),
        "inputSpending": [],
    }
    witnesses = []
    for index, (pubkey, tree, leaf_id, hash_type, _) in enumerate(spends):
        root, proofs = tree_root(tree)
        node = next(n for n in leaves_of(tree) if n["id"] == leaf_id)
        leaf_hash, path = proofs[leaf_id]
        script = CScript(node["script"])
        msg = TaprootSignatureMsg(tx, utxos, hash_type, index, scriptpath=True, leaf_script=script)
        sighash = TaprootSignatureHash(tx, utxos, hash_type, index, scriptpath=True, leaf_script=script)
        control = control_block(node, path)
        witness = [schnorr_sign(leaf_privs[leaf_id], sighash, hash_type), node["script"], control,
                   opening(SCHEME_SCHNORR, SPEND_SCRIPT_PATH, root, pubkey)]
        assert all(pubkey not in item for item in witness)
        witnesses.append(witness)
        vector["inputSpending"].append({
            "given": {"txinIndex": index, "pubkey": pubkey.hex(), "scriptTree": tree_json(tree), "leafId": leaf_id,
                      "leafPrivkey": leaf_privs[leaf_id].hex(), "hashType": hash_type},
            "intermediary": {"leafHash": leaf_hash.hex(), "scriptRoot": root.hex(), "keyHash": key_hash(pubkey).hex(),
                             "controlBlock": control.hex(), "sigMsg": msg.hex(), "sigHash": sighash.hex()},
            "expected": {"witness": [w.hex() for w in witness]},
        })
    return finish(vector, tx, witnesses)


def invalid_spend_vectors(key_spend, script_spend):
    """Witnesses for input 0 of the first key-path spend and of the script-path
    spend that consensus must reject."""
    sig, key_opening = (bytes.fromhex(w) for w in key_spend["inputSpending"][0]["expected"]["witness"])
    root, pubkey = key_opening[2:34], key_opening[34:]
    other = xonly(priv(2))
    bad_sig = bytes([sig[0] ^ 1]) + sig[1:]
    key_cases = [
        ([], "WITNESS_PROGRAM_WITNESS_EMPTY", "empty witness"),
        ([key_opening], "QRH3_KEYPATH_WITNESS_SIZE", "the opening alone: knowing an opening is not enough to spend"),
        ([b"\x01", sig, key_opening], "QRH3_KEYPATH_WITNESS_SIZE", "an extra element under the signature"),
        ([sig, key_opening[:33]], "QRH3_OPENING_SIZE", "opening shorter than 34 bytes"),
        ([sig, pubkey, b"\x01"], "QRH3_OPENING_SIZE", "a v2 witness [signature, pubkey, scheme_id]: the top element is read as the opening"),
        ([sig, bytes([0x02]) + key_opening[1:]], "WITNESS_PROGRAM_MISMATCH", "scheme_id changed to 0x02: the scheme is committed"),
        ([sig, bytes([SCHEME_UPGRADE_FIRST]) + key_opening[1:]], "WITNESS_PROGRAM_MISMATCH",
         "scheme_id changed to 0xa0, which is kept for upgrades: the hook needs the output's own commitment"),
        ([sig, key_opening[:34] + other], "WITNESS_PROGRAM_MISMATCH", "another public key"),
        ([sig, key_opening[:2] + ZERO_ROOT + pubkey], "WITNESS_PROGRAM_MISMATCH", "another script root"),
        ([sig, key_opening[:34] + key_hash(pubkey)], "WITNESS_PROGRAM_MISMATCH", "the key hash where the key path wants the key: it is hashed again"),
        ([sig, key_opening[:1] + b"\x01" + key_opening[2:]], "WITNESS_PROGRAM_MISMATCH",
         "spend_type changed to script path: the key is read as a key hash"),
        ([sig, key_opening[:1] + b"\x02" + key_opening[2:]], "QRH3_SPEND_TYPE", "spend_type 0x02 is not defined"),
        ([bad_sig, key_opening], "SCHNORR_SIG", "signature does not verify"),
        ([sig + b"\x01", key_opening], "SCHNORR_SIG", "SIGHASH_ALL appended to a signature made with SIGHASH_DEFAULT"),
        ([sig[:-1], key_opening], "SCHNORR_SIG_SIZE", "63-byte signature"),
        ([sig + b"\x00", key_opening], "SCHNORR_SIG_HASHTYPE", "explicit hash type 0x00; SIGHASH_DEFAULT must be implicit"),
        ([sig + b"\x04", key_opening], "SCHNORR_SIG_HASHTYPE", "hash type 0x04 is undefined"),
        ([sig, key_opening, b"\x50\x00"], "SCHNORR_SIG", "an annex the signature did not commit to"),
    ]

    spend = script_spend["inputSpending"][0]
    leaf_sig, script, control, script_opening = (bytes.fromhex(w) for w in spend["expected"]["witness"])
    committed = bytes.fromhex(spend["given"]["pubkey"])
    sibling_script = bytes.fromhex(spend["given"]["scriptTree"][1]["script"])
    bad_leaf_sig = bytes([leaf_sig[0] ^ 1]) + leaf_sig[1:]
    script_cases = [
        ([script_opening], "QRH3_SCRIPTPATH_WITNESS_SIZE", "the opening alone"),
        ([control, script_opening], "QRH3_SCRIPTPATH_WITNESS_SIZE", "no script under the control block"),
        ([leaf_sig, script, control[:-1], script_opening], "TAPROOT_WRONG_CONTROL_SIZE", "control block one byte short"),
        ([leaf_sig, script, control + bytes(32 * 128), script_opening], "TAPROOT_WRONG_CONTROL_SIZE", "a path of 129 nodes"),
        ([leaf_sig, script, control[:1] + bytes(32), script_opening], "QRH3_SCRIPT_ROOT_MISMATCH", "wrong sibling in the path"),
        ([leaf_sig, script, control[:1], script_opening], "QRH3_SCRIPT_ROOT_MISMATCH", "path missing"),
        ([leaf_sig, script, b"\xc1" + control[1:], script_opening], "QRH3_SCRIPT_ROOT_MISMATCH",
         "leaf version 0xc1: the leaf version is part of the leaf hash"),
        ([leaf_sig, sibling_script, control, script_opening], "QRH3_SCRIPT_ROOT_MISMATCH", "the other leaf's script with this leaf's proof"),
        ([leaf_sig, script, control, script_opening[:34] + committed], "WITNESS_PROGRAM_MISMATCH",
         "the committed key where the script path wants its hash: it is read as the key hash"),
        ([leaf_sig, script, control, script_opening + b"\x00"], "QRH3_OPENING_SIZE", "a script-path opening is exactly 66 bytes"),
        ([leaf_sig, script, control, script_opening[:-1]], "QRH3_OPENING_SIZE", "a script-path opening is exactly 66 bytes"),
        ([leaf_sig, script, control, script_opening[:1] + b"\x00" + script_opening[2:]], "WITNESS_PROGRAM_MISMATCH",
         "spend_type changed to key path: the key hash is read as a key"),
        ([leaf_sig, script, control, script_opening[:1] + b"\x02" + script_opening[2:]], "WITNESS_PROGRAM_MISMATCH",
         "spend_type 0x02: the key hash is read as a key, so the commitment fails before the spend_type is looked at"),
        ([bad_leaf_sig, script, control, script_opening], "SCHNORR_SIG", "signature does not verify"),
        ([leaf_sig + b"\x01", script, control, script_opening], "SCHNORR_SIG", "SIGHASH_ALL appended to a signature made with SIGHASH_DEFAULT"),
        ([b"", script, control, script_opening], "EVAL_FALSE", "an empty signature: the script leaves false"),
        ([script, control, script_opening], "INVALID_STACK_OPERATION", "no signature for the script to check"),
    ]
    return ([{"spend": "keyPath", "witness": [w.hex() for w in witness], "scriptError": error, "comment": comment}
             for witness, error, comment in key_cases] +
            [{"spend": "scriptPath", "witness": [w.hex() for w in witness], "scriptError": error, "comment": comment}
             for witness, error, comment in script_cases])


def upgrade_hook_vectors():
    """Outputs committed to a scheme_id or a leaf version that has no rules.
    The values kept for upgrades are hooks: consensus accepts the spend and
    policy refuses it, until a soft fork gives them rules. Every other value
    fails although the opening and the Merkle proof are right, so nobody can
    spend through it. A wallet must not create any of these outputs."""
    large_key = bytes(i % 251 for i in range(1312))
    hook_root = bytes(reversed(range(32)))
    committed = xonly(priv(60))

    def scheme_case(scheme_id, spend_type=SPEND_KEY_PATH):
        return v3_script(scheme_id, hook_root, large_key), [opening(scheme_id, spend_type, hook_root, large_key)]

    def leaf_case(version):
        node = leaf(0, CScript([OP_TRUE]), version)
        return (v3_script(SCHEME_SCHNORR, tapleaf_hash(node), committed),
                [node["script"], control_block(node, []), opening(SCHEME_SCHNORR, SPEND_SCRIPT_PATH, tapleaf_hash(node), committed)])

    hook_scheme, hook_leaf = "DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM", "DISCOURAGE_UPGRADABLE_TAPROOT_VERSION"
    cases = [
        (scheme_case(SCHEME_UPGRADE_FIRST), None, hook_scheme,
         "an inactive scheme kept for upgrades (0xa0): once the opening matches the commitment, anything spends it"),
        (scheme_case(SCHEME_UPGRADE_FIRST, SPEND_SCRIPT_PATH), None, hook_scheme,
         "the same output opened as a script path: the opening carries the key hash and is 66 bytes"),
        (leaf_case(LEAF_UPGRADE_FIRST), None, hook_leaf,
         "a leaf with a leaf version kept for upgrades (0xc2): once the proof matches the script root, the script is not executed"),
        (scheme_case(SCHEME_UPGRADE_LAST), None, hook_scheme, "the last scheme_id kept for upgrades (0xa7)"),
        (leaf_case(LEAF_UPGRADE_LAST), None, hook_leaf, "the last leaf version kept for upgrades (0xce)"),
        (scheme_case(SCHEME_UPGRADE_FIRST - 1), "QRH_SCHEME_UNKNOWN", None,
         "scheme_id 0x9f, one below the values kept for upgrades: the opening matches the commitment and the spend fails"),
        (scheme_case(SCHEME_UPGRADE_LAST + 1), "QRH_SCHEME_UNKNOWN", None, "scheme_id 0xa8, one above them"),
        (scheme_case(0x00), "QRH_SCHEME_UNKNOWN", None, "scheme_id 0x00"),
        (scheme_case(0x02), "QRH_SCHEME_UNKNOWN", None,
         "scheme_id 0x02, which is also a witness version and the first byte of a compressed public key"),
        (scheme_case(0x02, SPEND_SCRIPT_PATH), "QRH_SCHEME_UNKNOWN", None, "the same output opened as a script path"),
        (scheme_case(0xff), "QRH_SCHEME_UNKNOWN", None, "scheme_id 0xff"),
        (leaf_case(0xc1), "QRH3_LEAF_VERSION", None,
         "leaf version 0xc1, tapscript's with the low bit set: the proof matches the script root and the spend fails"),
        (leaf_case(0xc3), "QRH3_LEAF_VERSION", None, "leaf version 0xc3: odd, between two values kept for upgrades"),
        (leaf_case(LEAF_UPGRADE_LAST + 2), "QRH3_LEAF_VERSION", None, "leaf version 0xd0, the even value above them"),
        (leaf_case(LEAF_TAPSCRIPT - 2), "QRH3_LEAF_VERSION", None, "leaf version 0xbe, the even value below tapscript's"),
        (leaf_case(0x00), "QRH3_LEAF_VERSION", None, "leaf version 0x00"),
    ]
    vectors = []
    for index, ((script, witness), script_error, policy_error, comment) in enumerate(cases):
        tx = make_tx([(f"{0xc0 + index:02x}" * 32, 0, 0xffffffff)], [(99_990_000, p2wpkh_script(priv(7)))])
        # A spend that fails at consensus fails with the same error under
        # the standardness flags.
        expected = ({"consensusValid": True, "policyError": policy_error} if script_error is None else
                    {"consensusValid": False, "scriptError": script_error, "policyError": script_error})
        vectors.append({
            "comment": comment,
            "given": {"rawUnsignedTx": tx.serialize_without_witness().hex(),
                      "utxosSpent": [{"scriptPubKey": script.hex(), "amount": 100_000_000}],
                      "witness": [w.hex() for w in witness]},
            "expected": expected,
        })
    return vectors


def main():
    derivation = derivation_vectors()
    key_spends = key_path_vectors(derivation)
    script_spend = script_path_vector()
    vectors = {
        "version": 1,
        "comment": "P2QRH v3 wallet test vectors, scheme_id 0x01, key path and script path. "
                   "Generated by contrib/testgen/gen_p2qrh3_vectors.py; checked against TrueNorth Core by "
                   "src/test/p2qrh3_vector_tests.cpp. key_hash = TaggedHash(\"TrueNorth/QRH/v3/Key\", pubkey) and "
                   "commitment = TaggedHash(\"TrueNorth/QRH/v3\", scheme_id || script_root || key_hash). An opening is "
                   "scheme_id || spend_type || script_root || key_data, with the key as key_data on the key path "
                   "(spend_type 0x00) and the key hash on the script path (0x01). Signatures use 32 zero bytes as "
                   "BIP340 aux_rand, as TrueNorth Core does; any aux_rand gives a valid signature. Amounts are in "
                   "base units (1 NORTH = 100000000). P2QRH v3 is not active on any network. See doc/p2qrh-v3.md.",
        "commitment": commitment_vectors(),
        "invalidAddresses": invalid_address_vectors(),
        "scriptTree": script_tree_vectors(),
        "derivation": derivation,
        "descriptors": descriptor_vectors(derivation),
        "keyPathSpending": key_spends,
        "scriptPathSpending": [script_spend],
        "invalidSpending": invalid_spend_vectors(key_spends[0], script_spend),
        "upgradeHooks": upgrade_hook_vectors(),
    }
    json.dump(vectors, sys.stdout, indent=4)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()
