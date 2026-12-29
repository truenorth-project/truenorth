#!/usr/bin/env python3
# Copyright (c) 2026 The TrueNorth developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Test that a mainnet wallet creates no P2QRH v3 output before activation.

Until v3 is active, consensus does not protect v3 outputs, so a wallet on
mainnet must not hand out addresses for them or pay to one (doc/p2qrh-v3.md,
"No mainnet use before activation"). The node runs on mainnet without peers
and mines nothing.
"""

import re

from test_framework.key import H_POINT
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import (
    assert_equal,
    assert_raises_rpc_error,
)


class WalletQRH3MainnetTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.setup_clean_chain = True
        self.chain = ""  # main
        self.extra_args = [["-connect=0"]]
        self.wallet_names = []

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    def with_checksum(self, descriptor):
        return f"{descriptor}#{self.nodes[0].getdescriptorinfo(descriptor)['checksum']}"

    def run_test(self):
        node = self.nodes[0]
        assert_equal(node.getblockchaininfo()["chain"], "main")
        assert_equal(node.getblockcount(), 0)
        assert "qrh3" not in node.getdeploymentinfo()["deployments"]

        node.createwallet(wallet_name="seed")
        desc = node.get_wallet_rpc("seed").listdescriptors(True)["descriptors"][0]["desc"]
        xprv = re.search(r"[(\]]([1-9A-HJ-NP-Za-km-z]{100,})", desc).group(1)
        node.createwallet(wallet_name="v3", blank=True)
        v3 = node.get_wallet_rpc("v3")

        self.log.info("Descriptors for v3 outputs are refused")
        refused = [
            f"qrh3({xprv}/0/*)",
            f"qrh3({H_POINT},pk({xprv}/1/*))",
            f"rawqrh3({xprv}/2/*,{'11' * 32})",
        ]
        for descriptor in refused:
            result = v3.importdescriptors([{"desc": self.with_checksum(descriptor), "timestamp": "now", "range": [0, 5]}])[0]
            assert_equal(result["success"], False)
            assert_equal(result["error"]["code"], -4)
            assert "P2QRH v3 is not active on this network" in result["error"]["message"], result["error"]["message"]

        self.log.info("The wallet does not make them from its own key either")
        seed = node.get_wallet_rpc("seed")
        assert_raises_rpc_error(-4, "P2QRH v3 is not active on this network. A descriptor for v3 outputs cannot be created before it activates",
                                seed.createwalletdescriptor, "bech32m-qrh", {"qrh_version": 3})
        assert not any(d["desc"].startswith("qrh3(") for d in seed.listdescriptors()["descriptors"])
        assert seed.getnewaddress(address_type="bech32m-qrh").startswith("north1z")

        self.log.info("So is a v3 address, in a watch-only wallet")
        address = node.deriveaddresses(node.getdescriptorinfo(f"qrh3({xprv}/0/0)")["descriptor"])[0]
        assert address.startswith("north1r"), address
        assert_equal(len(address), 65)
        node.createwallet(wallet_name="watch", blank=True, disable_private_keys=True)
        watch = node.get_wallet_rpc("watch")
        result = watch.importdescriptors([{"desc": self.with_checksum(f"addr({address})"), "timestamp": "now"}])[0]
        assert_equal(result["success"], False)
        assert "P2QRH v3 is not active on this network" in result["error"]["message"], result["error"]["message"]

        self.log.info("The wallet does not pay to a v3 address")
        not_active = "P2QRH v3 is not active on this network. Coins sent to a v3 address before it activates can be spent by any miner"
        # sendtoaddress and sendmany report any failure to create the
        # transaction under the code for insufficient funds.
        assert_raises_rpc_error(-6, not_active, seed.sendtoaddress, address, 1)
        assert_raises_rpc_error(-6, not_active, seed.sendmany, "", {seed.getnewaddress(): 1, address: 1})
        assert_raises_rpc_error(-4, not_active, seed.walletcreatefundedpsbt, [], [{address: 1}])
        # sendall builds its transaction without coin selection.
        assert_raises_rpc_error(-4, not_active, seed.sendall, [address])
        assert_raises_rpc_error(-4, not_active, seed.sendall, [{address: 1}, seed.getnewaddress()])
        # The refusal is about the address: paying a v2 address gets as far as
        # finding that this wallet has no coins.
        v2_address = seed.getnewaddress()
        assert v2_address.startswith("north1z"), v2_address
        assert_raises_rpc_error(-6, "Insufficient funds", seed.sendtoaddress, v2_address, 1)

        self.log.info("A v2 descriptor is imported as before")
        result = v3.importdescriptors([{"desc": self.with_checksum(f"qrh({xprv}/3/*)"), "timestamp": "now", "range": [0, 5]}])[0]
        assert_equal(result["success"], True)
        assert_equal([d["desc"][:4] for d in v3.listdescriptors()["descriptors"]], ["qrh("])
        assert_equal(watch.listdescriptors()["descriptors"], [])


if __name__ == "__main__":
    WalletQRH3MainnetTest(__file__).main()
