#!/usr/bin/env python3
# Copyright (c) 2026 The TrueNorth developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Test P2QRH v3 activation on regtest (doc/p2qrh-v3.md).

node0 activates v3 at ACTIVATION_HEIGHT through -testactivationheight=qrh3@<h>.
node1 never activates it, standing in for a node that has not upgraded.

Before activation, consensus does not check v3 spends and policy refuses
them. From the activation height, node0 enforces the v3 rules in blocks and
accepts standard v3 spends into its mempool, while node1 still follows
node0's chain and would also accept a block that breaks them.
"""

from test_framework.key import (
    TaggedHash,
    compute_xonly_pubkey,
    generate_privkey,
    sign_schnorr,
)
from test_framework.messages import (
    COutPoint,
    CTransaction,
    CTxIn,
    CTxInWitness,
    CTxOut,
    ser_string,
)
from test_framework.script import (
    CScript,
    OP_3,
    OP_CHECKSIG,
    OP_FALSE,
    OP_TRUE,
    SIGHASH_DEFAULT,
    TaprootSignatureHash,
)
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import (
    assert_equal,
    assert_raises_rpc_error,
)
from test_framework.wallet import MiniWallet

ACTIVATION_HEIGHT = 250
AMOUNT = 1_000_000
FEE = 20_000

SCHEME_SCHNORR = 0x01
SPEND_KEY_PATH = 0x00
SPEND_SCRIPT_PATH = 0x01
LEAF_TAPSCRIPT = 0xc0
ANNEX_TAG = 0x50
# Kept for upgrades, and so upgrade hooks: an inactive scheme_id of 0xa0 to
# 0xa7 and the even leaf versions 0xc2 to 0xce. Every other value fails.
SCHEME_UPGRADE = 0xa0
LEAF_UPGRADE = 0xc2
SCHEME_REFUSED = 0x02
LEAF_REFUSED = 0xc1


def tapleaf_hash(script, leaf_version=LEAF_TAPSCRIPT):
    return TaggedHash("TapLeaf", bytes([leaf_version]) + ser_string(script))


def tapbranch_hash(a, b):
    return TaggedHash("TapBranch", min(a, b) + max(a, b))


def key_hash(pubkey):
    return TaggedHash("TrueNorth/QRH/v3/Key", pubkey)


def commitment(scheme_id, script_root, pubkey):
    return TaggedHash("TrueNorth/QRH/v3", bytes([scheme_id]) + script_root + key_hash(pubkey))


def opening(scheme_id, spend_type, script_root, pubkey):
    # A script path carries the hash of the key, anything else the key.
    key_data = key_hash(pubkey) if spend_type == SPEND_SCRIPT_PATH else pubkey
    return bytes([scheme_id, spend_type]) + script_root + key_data


class V3Output:
    """A v3 output with a key path and a two-leaf tree:
    leaf A is <leaf_key> OP_CHECKSIG, leaf B is OP_FALSE."""

    def __init__(self):
        self.out_key = generate_privkey()
        self.out_pubkey = compute_xonly_pubkey(self.out_key)[0]
        self.leaf_key = generate_privkey()
        self.leaf_a = CScript([compute_xonly_pubkey(self.leaf_key)[0], OP_CHECKSIG])
        self.leaf_b_hash = tapleaf_hash(CScript([OP_FALSE]))
        self.root = tapbranch_hash(tapleaf_hash(self.leaf_a), self.leaf_b_hash)
        self.script_pubkey = CScript([OP_3, commitment(SCHEME_SCHNORR, self.root, self.out_pubkey)])

    def key_path(self, tx, spent, *, annex=None, wrong_key=False):
        msg = TaprootSignatureHash(tx, [spent], SIGHASH_DEFAULT, 0, annex=annex)
        sig = sign_schnorr(self.leaf_key if wrong_key else self.out_key, msg)
        stack = [sig, opening(SCHEME_SCHNORR, SPEND_KEY_PATH, self.root, self.out_pubkey)]
        return stack + ([annex] if annex is not None else [])

    def script_path(self, tx, spent):
        msg = TaprootSignatureHash(tx, [spent], SIGHASH_DEFAULT, 0, scriptpath=True, leaf_script=self.leaf_a)
        sig = sign_schnorr(self.leaf_key, msg)
        control = bytes([LEAF_TAPSCRIPT]) + self.leaf_b_hash
        return [sig, bytes(self.leaf_a), control, opening(SCHEME_SCHNORR, SPEND_SCRIPT_PATH, self.root, self.out_pubkey)]


class QRH3ActivationTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.extra_args = [[f"-testactivationheight=qrh3@{ACTIVATION_HEIGHT}"], []]

    def fund(self, script_pubkey):
        sent = self.wallet.send_to(from_node=self.nodes[0], scriptPubKey=script_pubkey, amount=AMOUNT)
        return COutPoint(int(sent["txid"], 16), sent["sent_vout"]), CTxOut(AMOUNT, script_pubkey)

    def spend(self, outpoint, spent, make_stack):
        tx = CTransaction()
        tx.vin = [CTxIn(outpoint)]
        tx.vout = [CTxOut(spent.nValue - FEE, self.wallet.get_output_script())]
        tx.wit.vtxinwit = [CTxInWitness()]
        tx.wit.vtxinwit[0].scriptWitness.stack = make_stack(tx, spent)
        return tx.serialize().hex()

    def assert_rejected(self, tx_hex, reason):
        result = self.nodes[0].testmempoolaccept([tx_hex])[0]
        assert_equal(result["allowed"], False)
        assert reason in result["reject-reason"], result["reject-reason"]

    def mine_block_with(self, node, tx_hex):
        self.generateblock(node, output="raw(51)", transactions=[tx_hex], sync_fun=self.no_op)

    def run_test(self):
        node = self.nodes[0]
        self.wallet = MiniWallet(node)
        assert_equal(node.getblockcount(), 200)

        self.log.info("getdeploymentinfo reports qrh3 only where a height is set")
        assert_equal(node.getdeploymentinfo()["deployments"]["qrh3"],
                     {"type": "buried", "active": False, "height": ACTIVATION_HEIGHT})
        assert "qrh3" not in self.nodes[1].getdeploymentinfo()["deployments"]

        self.log.info("Create v3 outputs before activation")
        out = V3Output()
        outputs = [self.fund(out.script_pubkey) for _ in range(6)]
        pq_key = bytes([0x5a]) * 1312
        pq_root = bytes([0x01]) * 32
        pq_output = self.fund(CScript([OP_3, commitment(SCHEME_UPGRADE, pq_root, pq_key)]))
        refused_scheme_output = self.fund(CScript([OP_3, commitment(SCHEME_REFUSED, pq_root, pq_key)]))
        # Outputs with a single leaf, OP_TRUE, under a leaf version without rules.
        any_leaf = CScript([OP_TRUE])
        hook_leaf_output = self.fund(CScript([OP_3, commitment(SCHEME_SCHNORR, tapleaf_hash(any_leaf, LEAF_UPGRADE), out.out_pubkey)]))
        refused_leaf_output = self.fund(CScript([OP_3, commitment(SCHEME_SCHNORR, tapleaf_hash(any_leaf, LEAF_REFUSED), out.out_pubkey)]))

        def leaf_spend(leaf_version):
            root = tapleaf_hash(any_leaf, leaf_version)
            return lambda tx, spent: [bytes(any_leaf), bytes([leaf_version]), opening(SCHEME_SCHNORR, SPEND_SCRIPT_PATH, root, out.out_pubkey)]
        self.generate(node, 1, sync_fun=self.sync_blocks)
        assert_equal(node.decodescript(out.script_pubkey.hex())["type"], "witness_v3_qrh")

        self.log.info("Before activation, a valid v3 spend is not standard")
        valid_key_path = self.spend(*outputs[0], out.key_path)
        self.assert_rejected(valid_key_path, "bad-txns-nonstandard-inputs")

        self.log.info("Before activation, consensus does not check v3 spends")
        self.mine_block_with(node, self.spend(*outputs[1], lambda tx, spent: [b"\x01"]))
        self.sync_blocks()

        self.log.info("v3 is active from the activation height")
        self.generate(node, ACTIVATION_HEIGHT - 1 - node.getblockcount(), sync_fun=self.sync_blocks)
        assert_equal(node.getblockcount(), ACTIVATION_HEIGHT - 1)
        assert_equal(node.getdeploymentinfo()["deployments"]["qrh3"]["active"], True)

        self.log.info("After activation, valid key-path and script-path spends are standard and mined")
        valid_script_path = self.spend(*outputs[2], out.script_path)
        for tx_hex in (valid_key_path, valid_script_path):
            assert_equal(node.testmempoolaccept([tx_hex])[0]["allowed"], True)
            node.sendrawtransaction(tx_hex)
        self.generate(node, 1, sync_fun=self.sync_blocks)
        assert_equal(node.getrawmempool(), [])
        assert_equal(node.getblockcount(), ACTIVATION_HEIGHT)

        self.log.info("After activation, an annex is valid in a block but not standard")
        with_annex = self.spend(*outputs[3], lambda tx, spent: out.key_path(tx, spent, annex=bytes([ANNEX_TAG, 0x00])))
        self.assert_rejected(with_annex, "bad-witness-nonstandard")
        self.mine_block_with(node, with_annex)

        self.log.info("After activation, an inactive scheme kept for upgrades is an upgrade hook: valid in a block, not standard")
        hook = self.spend(*pq_output, lambda tx, spent: [opening(SCHEME_UPGRADE, SPEND_KEY_PATH, pq_root, pq_key)])
        self.assert_rejected(hook, "bad-witness-nonstandard")
        self.mine_block_with(node, hook)

        self.log.info("So is a leaf version kept for upgrades")
        hook_leaf = self.spend(*hook_leaf_output, leaf_spend(LEAF_UPGRADE))
        self.assert_rejected(hook_leaf, "bad-witness-nonstandard")
        self.mine_block_with(node, hook_leaf)
        self.sync_blocks()

        self.log.info("Any other inactive scheme, and any other leaf version, is refused in blocks although its opening is right")
        refused_scheme = self.spend(*refused_scheme_output, lambda tx, spent: [opening(SCHEME_REFUSED, SPEND_KEY_PATH, pq_root, pq_key)])
        refused_leaf = self.spend(*refused_leaf_output, leaf_spend(LEAF_REFUSED))
        tip = node.getbestblockhash()
        for tx_hex, error in ((refused_scheme, "P2QRH scheme id is not active"),
                              (refused_leaf, "P2QRH v3 leaf version is neither tapscript nor kept for an upgrade")):
            self.assert_rejected(tx_hex, "bad-witness-nonstandard")
            assert_raises_rpc_error(-25, f"block-script-verify-flag-failed ({error})", lambda: self.mine_block_with(node, tx_hex))
            assert_equal(node.getbestblockhash(), tip)

        self.log.info("After activation, a v3 spend with a wrong signature is refused, in the mempool and in blocks")
        bad_sig = self.spend(*outputs[4], lambda tx, spent: out.key_path(tx, spent, wrong_key=True))
        self.assert_rejected(bad_sig, "script-verify-flag-failed (Invalid Schnorr signature)")
        tip = node.getbestblockhash()
        assert_raises_rpc_error(-25, "block-script-verify-flag-failed (Invalid Schnorr signature)",
                                lambda: self.mine_block_with(node, bad_sig))
        assert_equal(node.getbestblockhash(), tip)

        self.log.info("A node that never activated v3 accepts that block: v3 is a soft fork")
        self.disconnect_nodes(0, 1)
        for tx_hex in (bad_sig, refused_scheme, refused_leaf):
            self.mine_block_with(self.nodes[1], tx_hex)
        assert_equal(self.nodes[1].getblockcount(), node.getblockcount() + 3)
        assert_equal(node.getbestblockhash(), tip)


if __name__ == "__main__":
    QRH3ActivationTest(__file__).main()
