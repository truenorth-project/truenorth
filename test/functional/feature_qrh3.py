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
node0's chain and would also accept a block that breaks them. A block that
breaks them is refused for the same reason with and without script-check
threads.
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


def tapleaf_hash(script):
    return TaggedHash("TapLeaf", bytes([LEAF_TAPSCRIPT]) + ser_string(script))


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
        pq_spk = CScript([OP_3, commitment(0x02, pq_root, pq_key)])
        pq_output = self.fund(pq_spk)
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

        self.log.info("After activation, an inactive scheme is an upgrade hook: valid in a block, not standard")
        hook = self.spend(*pq_output, lambda tx, spent: [opening(0x02, SPEND_KEY_PATH, pq_root, pq_key)])
        self.assert_rejected(hook, "bad-witness-nonstandard")
        self.mine_block_with(node, hook)
        self.sync_blocks()

        self.log.info("After activation, a v3 spend with a wrong signature is refused, in the mempool and in blocks")
        bad_sig = self.spend(*outputs[4], lambda tx, spent: out.key_path(tx, spent, wrong_key=True))
        self.assert_rejected(bad_sig, "script-verify-flag-failed (Invalid Schnorr signature)")
        tip = node.getbestblockhash()
        assert_raises_rpc_error(-25, "block-script-verify-flag-failed (Invalid Schnorr signature)",
                                lambda: self.mine_block_with(node, bad_sig))
        assert_equal(node.getbestblockhash(), tip)

        self.log.info("A node that never activated v3 accepts that block: v3 is a soft fork")
        self.disconnect_nodes(0, 1)
        self.mine_block_with(self.nodes[1], bad_sig)
        assert_equal(self.nodes[1].getblockcount(), node.getblockcount() + 1)
        assert_equal(node.getbestblockhash(), tip)

        self.log.info("Without script-check threads, the block is refused for the same reason")
        # -par=1 runs a block's script checks inline, where the reason depends
        # on SCRIPT_VERIFY_QRH3 being a mandatory flag.
        self.restart_node(0, extra_args=self.extra_args[0] + ["-par=1"])
        assert_equal(node.getbestblockhash(), tip)
        assert_raises_rpc_error(-25, "block-script-verify-flag-failed (Invalid Schnorr signature)",
                                lambda: self.mine_block_with(node, bad_sig))
        assert_equal(node.getbestblockhash(), tip)


if __name__ == "__main__":
    QRH3ActivationTest(__file__).main()
