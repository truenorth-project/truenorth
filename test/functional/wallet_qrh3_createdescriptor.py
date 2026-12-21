#!/usr/bin/env python3
# Copyright (c) 2026 The TrueNorth developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Test createwalletdescriptor with qrh_version 3 (doc/p2qrh-v3.md).

A wallet makes the descriptors of its P2QRH v3 outputs from its own HD key,
on the path m/89h/<coin_type>/0h. A wallet built on the key of the test
vectors must then hand out the outputs the vector file lists. The new
descriptors become the active ones for bech32m-qrh, the v2 descriptors stay,
and coins of both versions are spent together. Before v3 is active the move
is refused, on a test chain too: the wallet could not spend what it received.
"""

import json
import os
import re

from test_framework.address import (
    base58_to_byte,
    byte_to_base58,
)
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import (
    assert_equal,
    assert_raises_rpc_error,
)
from test_framework.wallet_util import WalletUnlock

ACTIVATION_HEIGHT = 230
FEE_RATE = 20  # sat/vB
VECTORS = "src/test/data/p2qrh3_wallet_vectors.json"


def extended_key(descriptor):
    """The first extended key in a descriptor string."""
    return re.search(r"[(\]]([1-9A-HJ-NP-Za-km-z]{100,})", descriptor).group(1)


def with_version_of(key, model):
    """An extended key re-encoded with the four version bytes of another."""
    key_data, _ = base58_to_byte(key)
    model_data, model_version = base58_to_byte(model)
    return byte_to_base58(model_data[:3] + key_data[3:], model_version)


class WalletQRH3CreateDescriptorTest(BitcoinTestFramework):
    def set_test_params(self):
        # node1 has no height for v3, as testnet4 has none today.
        self.num_nodes = 2
        self.extra_args = [[f"-testactivationheight=qrh3@{ACTIVATION_HEIGHT}"], []]

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    def with_checksum(self, descriptor):
        return f"{descriptor}#{self.nodes[0].getdescriptorinfo(descriptor)['checksum']}"

    def check_descriptors(self, descs, branches):
        """The public descriptors createwalletdescriptor returned: one per branch, on the v3 path."""
        assert_equal(len(descs), len(branches))
        for desc, branch in zip(descs, branches):
            assert re.fullmatch(rf"qrh3\(\[[0-9a-f]{{8}}/89h/1h/0h\][1-9A-HJ-NP-Za-km-z]{{100,}}/{branch}/\*\)#[a-z0-9]{{8}}", desc), desc

    def version_of(self, wallet, address):
        return wallet.getaddressinfo(address)["witness_version"]

    def run_test(self):
        node = self.nodes[0]
        funder = node.get_wallet_rpc(self.default_wallet_name)

        self.log.info("Before v3 is active a wallet does not move to it, on a test chain either")
        # Its v3 spends would not be standard, so what it received, change
        # included, would be stuck.
        not_active = "P2QRH v3 is not active on this network. A descriptor for v3 outputs cannot be created before it activates"
        node.createwallet(wallet_name="early")
        early = node.get_wallet_rpc("early")
        assert_equal(node.getdeploymentinfo()["deployments"]["qrh3"]["active"], False)
        assert_raises_rpc_error(-4, not_active, early.createwalletdescriptor, "bech32m-qrh", {"qrh_version": 3})
        # One block short of the tip from which the next block is under the v3 rules.
        self.generate(node, ACTIVATION_HEIGHT - 2 - node.getblockcount())
        assert_raises_rpc_error(-4, not_active, early.createwalletdescriptor, "bech32m-qrh", {"qrh_version": 3})
        assert not any(d["desc"].startswith("qrh3(") for d in early.listdescriptors()["descriptors"])
        assert_equal(self.version_of(early, early.getnewaddress()), 2)
        self.generate(node, 1)
        assert_equal(node.getdeploymentinfo()["deployments"]["qrh3"]["active"], True)
        self.check_descriptors(early.createwalletdescriptor("bech32m-qrh", {"qrh_version": 3})["descs"], [0, 1])
        assert_equal(self.version_of(early, early.getnewaddress()), 3)

        self.log.info("A chain with no height for v3 never allows it")
        assert "qrh3" not in self.nodes[1].getdeploymentinfo()["deployments"]
        self.nodes[1].createwallet(wallet_name="noheight")
        assert_raises_rpc_error(-4, not_active, self.nodes[1].get_wallet_rpc("noheight").createwalletdescriptor, "bech32m-qrh", {"qrh_version": 3})

        self.log.info("A wallet on the key of the test vectors makes the outputs the vectors list")
        with open(os.path.join(self.config["environment"]["SRCDIR"], VECTORS), encoding="utf-8") as f:
            chain = next(c for c in json.load(f)["derivation"]["chains"] if c["chain"] == "testnet4")
        assert_equal(chain["accountPath"], "m/89h/1h/0h")
        expected = {key["path"]: key["scriptPubKey"] for key in chain["keys"]}
        node.createwallet(wallet_name="own")
        own = node.get_wallet_rpc("own")
        # The vectors' keys are written for testnet4, whose extended keys
        # have other version bytes than regtest's.
        root = with_version_of(chain["rootXprv"], extended_key(own.listdescriptors(True)["descriptors"][0]["desc"]))
        account = with_version_of(chain["accountXpub"], extended_key(own.listdescriptors()["descriptors"][0]["desc"]))
        origin = chain["receiveDescriptor"].split("]")[0] + "]"
        assert origin.endswith("/89h/1h/0h]"), origin
        node.createwallet(wallet_name="vectors", blank=True)
        vectors = node.get_wallet_rpc("vectors")
        for result in vectors.importdescriptors([
            {"desc": self.with_checksum(f"wpkh({root}/84h/1h/0h/{branch}/*)"), "active": True, "internal": branch == 1,
             "timestamp": "now", "range": [0, 5]} for branch in (0, 1)
        ]):
            assert_equal(result["success"], True)
        assert_raises_rpc_error(-12, "No bech32m-qrh addresses available", vectors.getnewaddress, "", "bech32m-qrh")
        descs = vectors.createwalletdescriptor("bech32m-qrh", {"qrh_version": 3})["descs"]
        self.check_descriptors(descs, [0, 1])
        assert_equal([desc.split("#")[0] for desc in descs], [f"{origin}{account}/{branch}/*)" for branch in (0, 1)])
        for index in range(3):
            info = vectors.getaddressinfo(vectors.getnewaddress(address_type="bech32m-qrh"))
            assert_equal(info["scriptPubKey"], expected[f"m/89h/1h/0h/0/{index}"])
            assert_equal(info["witness_version"], 3)
        change = vectors.getaddressinfo(vectors.getrawchangeaddress("bech32m-qrh"))
        assert_equal(change["scriptPubKey"], expected["m/89h/1h/0h/1/0"])

        self.log.info("qrh_version is checked")
        assert_raises_rpc_error(-8, "qrh_version is only for the address type bech32m-qrh",
                                own.createwalletdescriptor, "bech32m", {"qrh_version": 3})
        assert_raises_rpc_error(-8, "qrh_version must be 2 or 3", own.createwalletdescriptor, "bech32m-qrh", {"qrh_version": 4})
        # A new wallet has its v2 descriptors already.
        assert_raises_rpc_error(-4, "Descriptor already exists", own.createwalletdescriptor, "bech32m-qrh", {"qrh_version": 2})
        assert_raises_rpc_error(-4, "Descriptor already exists", own.createwalletdescriptor, "bech32m-qrh")

        self.log.info("An ordinary wallet starts on v2 and moves to v3")
        v2_address = own.getnewaddress(address_type="bech32m-qrh")
        assert_equal(self.version_of(own, v2_address), 2)
        before = own.listdescriptors()["descriptors"]
        assert not any(d["desc"].startswith("qrh3(") for d in before)
        created = own.createwalletdescriptor("bech32m-qrh", {"qrh_version": 3})["descs"]
        self.check_descriptors(created, [0, 1])
        v3_address = own.getnewaddress()
        assert_equal(self.version_of(own, v3_address), 3)
        assert_equal(self.version_of(own, own.getnewaddress(address_type="bech32m-qrh")), 3)
        assert_equal(self.version_of(own, own.getrawchangeaddress()), 3)
        assert_equal(own.getaddressinfo(v3_address)["parent_desc"], created[0])
        assert_raises_rpc_error(-4, "Descriptor already exists", own.createwalletdescriptor, "bech32m-qrh", {"qrh_version": 3})

        self.log.info("The v3 descriptors are active, and the v2 ones are kept")
        after = {d["desc"]: d for d in own.listdescriptors()["descriptors"]}
        assert_equal(len(after), len(before) + 2)
        for desc in created:
            assert_equal(after[desc]["active"], True)
        v2_descs = [d for d in after.values() if d["desc"].startswith("qrh(")]
        assert_equal(len(v2_descs), 2)
        for d in v2_descs:
            assert "/88h/1h/0h]" in d["desc"], d["desc"]
            assert_equal(d["active"], False)
        assert_equal(own.getaddressinfo(v2_address)["ismine"], True)

        self.log.info("One branch at a time")
        node.createwallet(wallet_name="half")
        half = node.get_wallet_rpc("half")
        self.check_descriptors(half.createwalletdescriptor("bech32m-qrh", {"qrh_version": 3, "internal": True})["descs"], [1])
        assert_equal(self.version_of(half, half.getnewaddress()), 2)
        assert_equal(self.version_of(half, half.getrawchangeaddress()), 3)
        self.check_descriptors(half.createwalletdescriptor("bech32m-qrh", {"qrh_version": 3})["descs"], [0])
        assert_equal(self.version_of(half, half.getnewaddress()), 3)

        self.log.info("An encrypted wallet has to be unlocked")
        node.createwallet(wallet_name="locked", passphrase="pass")
        locked = node.get_wallet_rpc("locked")
        assert_raises_rpc_error(-13, "Please enter the wallet passphrase", locked.createwalletdescriptor, "bech32m-qrh", {"qrh_version": 3})
        with WalletUnlock(locked, "pass"):
            self.check_descriptors(locked.createwalletdescriptor("bech32m-qrh", {"qrh_version": 3})["descs"], [0, 1])
            assert_equal(self.version_of(locked, locked.getnewaddress()), 3)

        self.log.info("Coins of both versions are spent together, with change to a v3 address")
        funder.sendtoaddress(v2_address, 1)
        funder.sendtoaddress(v3_address, 1)
        self.generate(node, 1)
        destination = funder.getnewaddress()
        txid = own.sendtoaddress(address=destination, amount=1.5, fee_rate=FEE_RATE)
        tx = node.getrawtransaction(txid, True)
        assert_equal(len(tx["vin"]), 2)
        change_outputs = [out for out in tx["vout"] if out["scriptPubKey"]["address"] != destination]
        assert_equal(len(change_outputs), 1)
        assert_equal(change_outputs[0]["scriptPubKey"]["type"], "witness_v3_qrh")
        self.generate(node, 1)
        assert_equal(own.gettransaction(txid)["confirmations"], 1)
        unspent = own.listunspent()
        assert_equal(len(unspent), 1)
        assert_equal(unspent[0]["address"], change_outputs[0]["scriptPubKey"]["address"])

        self.log.info("The wallet is still on v3 after a restart, and spends its v3 change")
        self.restart_node(0)
        self.connect_nodes(0, 1)
        node.loadwallet("own")
        own = node.get_wallet_rpc("own")
        assert_equal(self.version_of(own, own.getnewaddress()), 3)
        swept = own.sendall(recipients=[destination], fee_rate=FEE_RATE)
        assert_equal(swept["complete"], True)
        self.generate(node, 1)
        assert_equal(own.getbalance(), 0)


if __name__ == "__main__":
    WalletQRH3CreateDescriptorTest(__file__).main()
