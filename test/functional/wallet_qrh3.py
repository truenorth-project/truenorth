#!/usr/bin/env python3
# Copyright (c) 2026 The TrueNorth developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Test P2QRH v3 in the wallet (doc/p2qrh-v3.md).

A wallet imports qrh3() descriptors and hands out v3 addresses, whose
commitment this test recomputes from the extended public key alone. Its
spends are refused until v3 activates and are relayed and mined after: by
key path, through a PSBT made by a watch-only wallet, and by script path
from a wallet that holds only a leaf key.
"""

import hmac
import re

from test_framework.address import base58_to_byte
from test_framework.crypto.secp256k1 import G, GE
from test_framework.key import H_POINT, TaggedHash
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import (
    assert_equal,
    assert_greater_than_or_equal,
)

ACTIVATION_HEIGHT = 230
FEE_RATE = 20  # sat/vB
COIN = 100_000_000

SCHEME_SCHNORR = 0x01
SPEND_KEY_PATH = 0x00
SPEND_SCRIPT_PATH = 0x01
LEAF_TAPSCRIPT = 0xc0


def extended_key(descriptor):
    """The first extended key in a descriptor string."""
    return re.search(r"[(\]]([1-9A-HJ-NP-Za-km-z]{100,})", descriptor).group(1)


def derive_public(chaincode, pubkey, index):
    """BIP-32 public child derivation (CKDpub), unhardened."""
    digest = hmac.new(chaincode, pubkey + index.to_bytes(4, "big"), "sha512").digest()
    child = int.from_bytes(digest[:32], "big") * G + GE.from_bytes(pubkey)
    return digest[32:], child.to_bytes_compressed()


def v3_script_for(xpub, path):
    """The scriptPubKey of qrh3(xpub/path), from the specification."""
    data, _ = base58_to_byte(xpub)
    chaincode, pubkey = data[12:44], data[44:77]
    for index in path:
        chaincode, pubkey = derive_public(chaincode, pubkey, index)
    xonly = pubkey[1:]
    root = TaggedHash("TrueNorth/QRH/v3/NoTree", chaincode + xonly)
    key_hash = TaggedHash("TrueNorth/QRH/v3/Key", xonly)
    commitment = TaggedHash("TrueNorth/QRH/v3", bytes([SCHEME_SCHNORR]) + root + key_hash)
    return "5320" + commitment.hex()


class WalletQRH3Test(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.extra_args = [[f"-testactivationheight=qrh3@{ACTIVATION_HEIGHT}"]]

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    def with_checksum(self, descriptor):
        return f"{descriptor}#{self.nodes[0].getdescriptorinfo(descriptor)['checksum']}"

    def import_descriptors(self, wallet, requests):
        for result in wallet.importdescriptors(requests):
            assert_equal(result["success"], True)

    def witness_of(self, txid):
        vin = self.nodes[0].getrawtransaction(txid, True)["vin"]
        assert_equal(len(vin), 1)
        return [bytes.fromhex(item) for item in vin[0]["txinwitness"]]

    def run_test(self):
        node = self.nodes[0]
        funder = node.get_wallet_rpc(self.default_wallet_name)
        assert_equal(node.getdeploymentinfo()["deployments"]["qrh3"]["active"], False)

        self.log.info("Import qrh3() descriptors into a wallet")
        node.createwallet(wallet_name="seed")
        tprv = extended_key(node.get_wallet_rpc("seed").listdescriptors(True)["descriptors"][0]["desc"])
        receive_desc = f"qrh3({tprv}/0/*)"
        change_desc = f"qrh3({tprv}/1/*)"
        node.createwallet(wallet_name="v3", blank=True)
        v3 = node.get_wallet_rpc("v3")
        self.import_descriptors(v3, [
            {"desc": self.with_checksum(receive_desc), "active": True, "internal": False, "timestamp": "now", "range": [0, 20]},
            {"desc": self.with_checksum(change_desc), "active": True, "internal": True, "timestamp": "now", "range": [0, 20]},
        ])

        self.log.info("The wallet's P2QRH addresses are now v3 addresses")
        addresses = [v3.getnewaddress(address_type="bech32m-qrh"), v3.getnewaddress(), v3.getnewaddress()]
        for address in addresses:
            assert address.startswith("rnorth1r"), address
            assert_equal(len(address), 66)
        info = v3.getaddressinfo(addresses[0])
        assert_equal(info["ismine"], True)
        assert_equal(info["solvable"], True)
        assert_equal(info["witness_version"], 3)
        assert "pubkey" in info
        assert info["parent_desc"].startswith("qrh3("), info["parent_desc"]
        # The no-tree root cannot be recomputed from the key alone, so the
        # descriptor of a single output carries it.
        assert info["desc"].startswith("rawqrh3("), info["desc"]
        assert_equal(node.decodescript(info["scriptPubKey"])["type"], "witness_v3_qrh")

        self.log.info("Anyone holding the extended public key can compute the commitment")
        receive_pub = node.getdescriptorinfo(receive_desc)["descriptor"]
        change_pub = node.getdescriptorinfo(change_desc)["descriptor"]
        tpub = extended_key(receive_pub)
        for index, address in enumerate(addresses):
            assert_equal(v3.getaddressinfo(address)["scriptPubKey"], v3_script_for(tpub, [0, index]))
        assert_equal(node.deriveaddresses(receive_pub, [0, 2]), addresses)

        self.log.info("A watch-only wallet derives the same addresses")
        node.createwallet(wallet_name="v3watch", blank=True, disable_private_keys=True)
        watch = node.get_wallet_rpc("v3watch")
        self.import_descriptors(watch, [
            {"desc": receive_pub, "active": True, "internal": False, "timestamp": "now", "range": [0, 20]},
            {"desc": change_pub, "active": True, "internal": True, "timestamp": "now", "range": [0, 20]},
        ])
        assert_equal(watch.getnewaddress(), addresses[0])

        self.log.info("A wallet holding only a leaf key of a script tree")
        tree_desc = f"qrh3({H_POINT},{{pk({tprv}/2/*),pk({tprv}/3/*)}})"
        node.createwallet(wallet_name="v3tree", blank=True)
        tree = node.get_wallet_rpc("v3tree")
        self.import_descriptors(tree, [{"desc": self.with_checksum(tree_desc), "timestamp": "now", "range": [0, 5]}])
        tree_address = node.deriveaddresses(node.getdescriptorinfo(tree_desc)["descriptor"], [0, 0])[0]
        assert tree_address.startswith("rnorth1r"), tree_address
        tree_info = tree.getaddressinfo(tree_address)
        assert_equal(tree_info["ismine"], True)
        assert_equal(tree_info["solvable"], True)
        assert tree_info["desc"].startswith("qrh3(") and ",{pk(" in tree_info["desc"], tree_info["desc"]

        self.log.info("Fund the v3 outputs")
        for address in addresses + [tree_address]:
            funder.sendtoaddress(address, 1)
        self.generate(node, 1)
        assert_equal(v3.getbalance(), 3)
        assert_equal(watch.getbalance(), 3)
        assert_equal(tree.getbalance(), 1)
        destination = funder.getnewaddress()

        self.log.info("Before activation the wallet signs a valid spend, and the mempool refuses it")
        early = v3.send(outputs={destination: 0.5}, fee_rate=FEE_RATE, add_to_wallet=False)
        assert_equal(early["complete"], True)
        result = node.testmempoolaccept([early["hex"]])[0]
        assert_equal(result["allowed"], False)
        assert_equal(result["reject-reason"], "bad-txns-nonstandard-inputs")

        self.log.info("Activate v3")
        self.generate(node, ACTIVATION_HEIGHT - 1 - node.getblockcount())
        assert_equal(node.getdeploymentinfo()["deployments"]["qrh3"]["active"], True)
        assert_equal(node.testmempoolaccept([early["hex"]])[0]["allowed"], True)

        self.log.info("Key-path spend, with change to a v3 address")
        txid = v3.sendtoaddress(address=destination, amount=0.5, fee_rate=FEE_RATE)
        witness = self.witness_of(txid)
        assert_equal(len(witness), 2)
        assert_equal(len(witness[0]), 64)
        assert_equal(len(witness[1]), 66)
        assert_equal(witness[1][0], SCHEME_SCHNORR)
        assert_equal(witness[1][1], SPEND_KEY_PATH)
        tx = node.getrawtransaction(txid, True)
        change = [out["scriptPubKey"] for out in tx["vout"] if out["scriptPubKey"]["address"] != destination]
        assert_equal(len(change), 1)
        assert_equal(change[0]["type"], "witness_v3_qrh")
        assert_equal(v3.getaddressinfo(change[0]["address"])["ischange"], True)
        # The transaction made before activation, and not sent, used a
        # change index as well.
        assert change[0]["hex"] in [v3_script_for(tpub, [1, index]) for index in range(3)]
        # The wallet budgets a 65-byte signature and signs with 64, so it
        # pays the rate asked for, and at most a little more.
        entry = node.getmempoolentry(txid)
        rate = entry["fees"]["base"] * COIN / entry["vsize"]
        assert_greater_than_or_equal(rate, FEE_RATE)
        assert_greater_than_or_equal(FEE_RATE + 0.5, rate)

        self.log.info("A PSBT made by the watch-only wallet and signed by the wallet with the keys")
        psbt = watch.walletcreatefundedpsbt([], [{destination: 0.25}], 0, {"fee_rate": FEE_RATE})["psbt"]
        processed = v3.walletprocesspsbt(psbt)
        assert_equal(processed["complete"], True)
        psbt_txid = node.sendrawtransaction(processed["hex"])
        for item in node.getrawtransaction(psbt_txid, True)["vin"]:
            assert_equal(len(item["txinwitness"]), 2)
            # A PSBT signer uses SIGHASH_DEFAULT for v3 as for Taproot.
            assert_equal(len(item["txinwitness"][0]), 2 * 64)

        self.log.info("Signing and finalizing a PSBT in separate wallets")
        psbt = watch.walletcreatefundedpsbt([], [{destination: 0.25}], 0, {"fee_rate": FEE_RATE})["psbt"]
        signed = v3.walletprocesspsbt(psbt=psbt, finalize=False)
        assert "hex" not in signed
        for item in node.decodepsbt(signed["psbt"])["inputs"]:
            assert_equal(len(item["taproot_key_path_sig"]), 2 * 64)
            assert "final_scriptwitness" not in item
        # Finalizing needs the opening, which the watch-only wallet has.
        finalized = watch.walletprocesspsbt(psbt=signed["psbt"], sign=False, finalize=True)
        assert_equal(finalized["complete"], True)
        two_step_txid = node.sendrawtransaction(finalized["hex"])

        self.log.info("Script-path spend by the wallet that holds a leaf key")
        swept = tree.sendall(recipients=[destination], fee_rate=FEE_RATE)
        assert_equal(swept["complete"], True)
        # Nobody can sign for H, so the wallet budgets for the script path
        # and this spend pays the rate asked for as well.
        entry = node.getmempoolentry(swept["txid"])
        rate = entry["fees"]["base"] * COIN / entry["vsize"]
        assert_greater_than_or_equal(rate, FEE_RATE)
        assert_greater_than_or_equal(FEE_RATE + 0.5, rate)
        witness = self.witness_of(swept["txid"])
        assert_equal(len(witness), 4)
        assert_equal(len(witness[0]), 64)
        assert_equal(len(witness[1]), 34)
        assert_equal(len(witness[2]), 33)
        assert_equal(witness[2][0], LEAF_TAPSCRIPT)
        assert_equal(witness[3][0], SCHEME_SCHNORR)
        assert_equal(witness[3][1], SPEND_SCRIPT_PATH)
        # A script-path spend publishes the hash of the committed key, and
        # the key nowhere.
        assert_equal(len(witness[3]), 66)
        assert_equal(witness[3][34:], TaggedHash("TrueNorth/QRH/v3/Key", bytes.fromhex(H_POINT)))
        assert all(bytes.fromhex(H_POINT) not in item for item in witness)

        block = self.generate(node, 1)[0]
        assert_equal(node.getrawmempool(), [])
        for confirmed in (txid, psbt_txid, two_step_txid, swept["txid"]):
            assert_equal(node.getrawtransaction(confirmed, True, block)["confirmations"], 1)
        assert_equal(tree.getbalance(), 0)

        self.log.info("The wallet still knows and spends its v3 coins after a restart")
        balance = v3.getbalance()
        self.restart_node(0)
        node.loadwallet("v3")
        v3 = node.get_wallet_rpc("v3")
        assert_equal(v3.getbalance(), balance)
        assert_equal(v3.getaddressinfo(addresses[2])["solvable"], True)
        swept = v3.sendall(recipients=[destination], fee_rate=FEE_RATE)
        assert_equal(swept["complete"], True)
        for item in node.getrawtransaction(swept["txid"], True)["vin"]:
            assert_equal(len(item["txinwitness"]), 2)
        self.generate(node, 1)
        assert_equal(v3.getbalance(), 0)


if __name__ == "__main__":
    WalletQRH3Test(__file__).main()
