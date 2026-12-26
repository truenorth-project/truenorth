#!/usr/bin/env python3
# Copyright (c) 2026 The TrueNorth developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Test the PSBT fields for P2QRH v3 (doc/p2qrh-v3.md).

A watch-only wallet that holds qrh3() descriptors writes into a PSBT what a
signer without them needs: for each input and each of its own outputs the
opening, the key derivations, and the leaf scripts or the tree. Two signers
that have never seen a descriptor then sign from the PSBT alone, by key path
and by script path: the node, given a bare private key, and a signer written
here from the specification. finalizepsbt, which holds nothing, builds the
witnesses.
"""

from io import BytesIO
import hmac
import re

from test_framework.address import base58_to_byte
from test_framework.crypto.secp256k1 import G, GE
from test_framework.key import H_POINT, TaggedHash, compute_xonly_pubkey, sign_schnorr
from test_framework.messages import CTxOut, deser_compact_size, from_binary, ser_compact_size, ser_string
from test_framework.psbt import (
    PSBT,
    PSBT_IN_PROPRIETARY,
    PSBT_IN_TAP_BIP32_DERIVATION,
    PSBT_IN_TAP_KEY_SIG,
    PSBT_IN_TAP_SCRIPT_SIG,
    PSBT_IN_WITNESS_UTXO,
)
from test_framework.script import SIGHASH_DEFAULT, TaprootSignatureHash, hash160
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error

ACTIVATION_HEIGHT = 210
FEE_RATE = 20  # sat/vB

SCHEME_SCHNORR = 0x01
SPEND_KEY_PATH = 0x00
SPEND_SCRIPT_PATH = 0x01
LEAF_TAPSCRIPT = 0xc0

# The PSBT fields, from the specification.
IDENTIFIER = b"truenorth"
SUBTYPE_OPENING = 0x00      # in inputs and outputs
SUBTYPE_LEAF_SCRIPT = 0x01  # in inputs


def field_key(subtype, keydata=b""):
    return bytes([PSBT_IN_PROPRIETARY]) + ser_string(IDENTIFIER) + ser_compact_size(subtype) + keydata


def v3_script(scheme_id, script_root, key):
    """The scriptPubKey that commits to a scheme, a script root and a key."""
    key_hash = TaggedHash("TrueNorth/QRH/v3/Key", key)
    return bytes([0x53, 0x20]) + TaggedHash("TrueNorth/QRH/v3", bytes([scheme_id]) + script_root + key_hash)


def script_of_opening(opening):
    return v3_script(opening[0], opening[2:34], opening[34:])


def leaf_hash_of(leaf_version, script):
    return TaggedHash("TapLeaf", bytes([leaf_version]) + ser_string(script))


def script_root_of(control, script):
    """The script root a leaf and its v3 control block (leaf version, path) lead to."""
    node = leaf_hash_of(control[0], script)
    for pos in range(1, len(control), 32):
        sibling = control[pos:pos + 32]
        node = TaggedHash("TapBranch", min(node, sibling) + max(node, sibling))
    return node


def extended_key(descriptor):
    """The first extended key in a descriptor string."""
    return re.search(r"[(\]]([1-9A-HJ-NP-Za-km-z]{100,})", descriptor).group(1)


def decode_extended(key):
    """Chain code and key bytes (33) of an extended key."""
    data, _ = base58_to_byte(key)
    return data[12:44], data[44:77]


def derive_private(tprv, path):
    """BIP-32 private child derivation (CKDpriv), unhardened."""
    chaincode, key = decode_extended(tprv)
    secret = int.from_bytes(key[1:], "big")
    for index in path:
        digest = hmac.new(chaincode, (secret * G).to_bytes_compressed() + index.to_bytes(4, "big"), "sha512").digest()
        secret = (int.from_bytes(digest[:32], "big") + secret) % GE.ORDER
        chaincode = digest[32:]
    return chaincode, secret.to_bytes(32, "big")


def parse_derivation(value):
    """A BIP-371 key derivation value: leaf hashes, master fingerprint, path."""
    stream = BytesIO(value)
    leaf_hashes = [stream.read(32) for _ in range(deser_compact_size(stream))]
    fingerprint = stream.read(4)
    rest = stream.read()
    return leaf_hashes, fingerprint, [int.from_bytes(rest[pos:pos + 4], "little") for pos in range(0, len(rest), 4)]


class Signer:
    """A signer that holds one extended private key and no descriptor.

    It takes from the PSBT what it needs and checks it as the specification
    asks: the opening must be that of the output spent, a key is used only
    if it derives as the PSBT says, and a leaf is signed only if its control
    block leads to the script root.
    """

    def __init__(self, tprv):
        self.tprv = tprv
        self.fingerprint = hash160((int.from_bytes(decode_extended(tprv)[1][1:], "big") * G).to_bytes_compressed())[:4]

    def sign(self, psbt_base64):
        psbt = PSBT.from_base64(psbt_base64)
        spent = [from_binary(CTxOut, item.map[PSBT_IN_WITNESS_UTXO]) for item in psbt.i]
        signatures = 0
        for index, item in enumerate(psbt.i):
            opening = item.map[field_key(SUBTYPE_OPENING)]
            scheme_id, spend_type, script_root, committed_key = opening[0], opening[1], opening[2:34], opening[34:]
            assert_equal(scheme_id, SCHEME_SCHNORR)
            assert_equal(spend_type, SPEND_KEY_PATH)
            assert_equal(spent[index].scriptPubKey, script_of_opening(opening))

            leaves = {}
            prefix = field_key(SUBTYPE_LEAF_SCRIPT)
            for key, script in item.map.items():
                if isinstance(key, bytes) and key.startswith(prefix):
                    control = key[len(prefix):]
                    if script_root_of(control, script) == script_root:
                        leaves[leaf_hash_of(control[0], script)] = (control[0], script)

            for key, value in list(item.map.items()):
                if not isinstance(key, bytes) or key[0] != PSBT_IN_TAP_BIP32_DERIVATION:
                    continue
                leaf_hashes, fingerprint, path = parse_derivation(value)
                if fingerprint != self.fingerprint:
                    continue
                _, secret = derive_private(self.tprv, path)
                xonly = compute_xonly_pubkey(secret)[0]
                assert_equal(xonly, key[1:])
                if xonly == committed_key:
                    # The committed key signs as it is: no tweak.
                    message = TaprootSignatureHash(psbt.tx, spent, SIGHASH_DEFAULT, index)
                    item.map[PSBT_IN_TAP_KEY_SIG] = sign_schnorr(secret, message)
                    signatures += 1
                for leaf_hash in leaf_hashes:
                    if leaf_hash not in leaves:
                        continue
                    leaf_version, script = leaves[leaf_hash]
                    message = TaprootSignatureHash(psbt.tx, spent, SIGHASH_DEFAULT, index, scriptpath=True, leaf_script=script, leaf_ver=leaf_version)
                    item.map[bytes([PSBT_IN_TAP_SCRIPT_SIG]) + xonly + leaf_hash] = sign_schnorr(secret, message)
                    signatures += 1
        return psbt.to_base64(), signatures


class WalletQRH3PSBTTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.extra_args = [[f"-testactivationheight=qrh3@{ACTIVATION_HEIGHT}"]]

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    def with_checksum(self, descriptor):
        return f"{descriptor}#{self.nodes[0].getdescriptorinfo(descriptor)['checksum']}"

    def public_form(self, descriptor):
        return self.nodes[0].getdescriptorinfo(descriptor)["descriptor"]

    def watch_only_wallet(self, name, receive_desc, change_desc):
        node = self.nodes[0]
        node.createwallet(wallet_name=name, blank=True, disable_private_keys=True)
        wallet = node.get_wallet_rpc(name)
        for result in wallet.importdescriptors([
            {"desc": self.public_form(receive_desc), "active": True, "internal": False, "timestamp": "now", "range": [0, 20]},
            {"desc": self.public_form(change_desc), "active": True, "internal": True, "timestamp": "now", "range": [0, 20]},
        ]):
            assert_equal(result["success"], True)
        return wallet

    def witnesses_of(self, txid):
        vin = self.nodes[0].getrawtransaction(txid, True)["vin"]
        return [[bytes.fromhex(item) for item in txin["txinwitness"]] for txin in vin]

    def opening_of(self, decoded):
        """The script root and key of a decoded opening, and the scriptPubKey it stands for."""
        script_root, key = bytes.fromhex(decoded["script_root"]), bytes.fromhex(decoded["key"])
        return script_root, key, v3_script(decoded["scheme_id"], script_root, key).hex()

    def check_derivation(self, derivation, branches, leaf_count):
        """A key derivation entry: the key the path leads to, from the fingerprint of the extended key."""
        assert_equal(derivation["master_fingerprint"], self.fingerprint.hex())
        path = [int(step) for step in derivation["path"].split("/")[1:]]
        assert_equal(len(path), 2)
        assert path[0] in branches, derivation["path"]
        chaincode, secret = derive_private(self.tprv, path)
        assert_equal(derivation["pubkey"], compute_xonly_pubkey(secret)[0].hex())
        assert_equal(len(derivation["leaf_hashes"]), leaf_count)
        return chaincode

    def run_test(self):
        node = self.nodes[0]
        funder = node.get_wallet_rpc(self.default_wallet_name)

        node.createwallet(wallet_name="seed")
        self.tprv = extended_key(node.get_wallet_rpc("seed").listdescriptors(True)["descriptors"][0]["desc"])
        tprv = self.tprv
        self.fingerprint = Signer(tprv).fingerprint

        self.log.info("Watch-only wallets with qrh3() descriptors, with and without a script tree")
        watch = self.watch_only_wallet("watch", f"qrh3({tprv}/0/*)", f"qrh3({tprv}/1/*)")
        tree_watch = self.watch_only_wallet(
            "treewatch",
            f"qrh3({H_POINT},{{pk({tprv}/2/*),pk({tprv}/3/*)}})",
            f"qrh3({H_POINT},{{pk({tprv}/4/*),pk({tprv}/5/*)}})",
        )
        for wallet, count in ((watch, 5), (tree_watch, 3)):
            for _ in range(count):
                address = wallet.getnewaddress()
                assert address.startswith("rnorth1r"), address
                funder.sendtoaddress(address, 1)
        self.generate(node, ACTIVATION_HEIGHT - node.getblockcount())
        assert_equal(node.getdeploymentinfo()["deployments"]["qrh3"]["active"], True)
        assert_equal(watch.getbalance(), 5)
        assert_equal(tree_watch.getbalance(), 3)
        destination = funder.getnewaddress()

        # Signers that hold keys and no qrh3() descriptor.
        key_only = [{"desc": self.with_checksum(f"pkh({tprv}/{branch}/*)"), "range": [0, 20]} for branch in (0, 1)]
        leaf_key_only = [{"desc": self.with_checksum(f"pkh({tprv}/{branch}/*)"), "range": [0, 20]} for branch in (3, 5)]
        signer = Signer(tprv)

        self.log.info("Key path: what the watch-only wallet writes into a PSBT")
        psbt = watch.walletcreatefundedpsbt([], [{destination: 0.25}], 0, {"fee_rate": FEE_RATE})["psbt"]
        decoded = node.decodepsbt(psbt)
        assert_equal(len(decoded["inputs"]), 1)
        for item in decoded["inputs"]:
            script_root, key, script = self.opening_of(item["qrh3_opening"])
            assert_equal(item["qrh3_opening"]["scheme_id"], SCHEME_SCHNORR)
            assert_equal(script, item["witness_utxo"]["scriptPubKey"]["hex"])
            # One derivation, of the committed key, with no leaf hashes. The
            # script root is the no-tree root of that key.
            assert_equal(len(item["taproot_bip32_derivs"]), 1)
            chaincode = self.check_derivation(item["taproot_bip32_derivs"][0], branches=[0], leaf_count=0)
            assert_equal(item["taproot_bip32_derivs"][0]["pubkey"], key.hex())
            assert_equal(script_root, TaggedHash("TrueNorth/QRH/v3/NoTree", chaincode + key))
            # The BIP-371 fields whose meaning differs in v3 are not used.
            for absent in ("taproot_internal_key", "taproot_merkle_root", "taproot_scripts", "qrh3_scripts", "bip32_derivs"):
                assert absent not in item, absent
        change = [out for out in decoded["outputs"] if "qrh3_opening" in out]
        assert_equal(len(decoded["outputs"]), 2)
        assert_equal(len(change), 1)
        script_root, key, script = self.opening_of(change[0]["qrh3_opening"])
        assert script in [out["scriptPubKey"]["hex"] for out in decoded["tx"]["vout"]]
        assert_equal(len(change[0]["taproot_bip32_derivs"]), 1)
        chaincode = self.check_derivation(change[0]["taproot_bip32_derivs"][0], branches=[1], leaf_count=0)
        assert_equal(script_root, TaggedHash("TrueNorth/QRH/v3/NoTree", chaincode + key))
        for absent in ("taproot_internal_key", "taproot_tree"):
            assert absent not in change[0], absent
        payee = [out for out in decoded["outputs"] if "qrh3_opening" not in out]
        assert "taproot_bip32_derivs" not in payee[0]

        self.log.info("Key path: the node signs with a bare key, and finalizepsbt needs nothing")
        signed = node.descriptorprocesspsbt(psbt=psbt, descriptors=key_only, finalize=False)
        assert "hex" not in signed
        for item in node.decodepsbt(signed["psbt"])["inputs"]:
            assert_equal(len(item["taproot_key_path_sig"]), 2 * 64)
            assert "final_scriptwitness" not in item
            assert "qrh3_opening" in item
        final = node.finalizepsbt(signed["psbt"])
        assert_equal(final["complete"], True)
        txids = [node.sendrawtransaction(final["hex"])]
        for witness in self.witnesses_of(txids[-1]):
            assert_equal([len(element) for element in witness], [64, 66])
            assert_equal(witness[1][:2], bytes([SCHEME_SCHNORR, SPEND_KEY_PATH]))

        self.log.info("Key path: without the opening, or with one that is not the output's, nothing is signed")
        psbt = watch.walletcreatefundedpsbt([], [{destination: 0.25}], 0, {"fee_rate": FEE_RATE})["psbt"]
        opening_key = field_key(SUBTYPE_OPENING)
        stripped = PSBT.from_base64(psbt)
        other = PSBT.from_base64(psbt)
        for item in stripped.i:
            del item.map[opening_key]
        for item in other.i:
            opening = bytearray(item.map[opening_key])
            opening[2] ^= 0x01
            item.map[opening_key] = bytes(opening)
        for unusable in (stripped.to_base64(), other.to_base64()):
            unsigned = node.descriptorprocesspsbt(psbt=unusable, descriptors=key_only, finalize=False)
            for item in node.decodepsbt(unsigned["psbt"])["inputs"]:
                assert "taproot_key_path_sig" not in item
            assert_equal(node.finalizepsbt(unsigned["psbt"])["complete"], False)
        malformed = PSBT.from_base64(psbt)
        opening = bytearray(malformed.i[0].map[opening_key])
        opening[1] = SPEND_SCRIPT_PATH
        malformed.i[0].map[opening_key] = bytes(opening)
        assert_raises_rpc_error(-22, "Input P2QRH v3 opening is not a key-path opening of a valid size", node.decodepsbt, malformed.to_base64())

        self.log.info("Key path: a signer written from the specification signs the same PSBT")
        signed, signatures = signer.sign(psbt)
        assert_equal(signatures, len(node.decodepsbt(psbt)["inputs"]))
        final = node.finalizepsbt(signed)
        assert_equal(final["complete"], True)
        txids.append(node.sendrawtransaction(final["hex"]))

        self.log.info("Script path: what the watch-only wallet writes into a PSBT")
        psbt = tree_watch.walletcreatefundedpsbt([], [{destination: 0.25}], 0, {"fee_rate": FEE_RATE})["psbt"]
        decoded = node.decodepsbt(psbt)
        assert_equal(len(decoded["inputs"]), 1)
        for item in decoded["inputs"]:
            script_root, key, script = self.opening_of(item["qrh3_opening"])
            assert_equal(script, item["witness_utxo"]["scriptPubKey"]["hex"])
            # The committed key is given as it is, though no one can sign with it.
            assert_equal(key.hex(), H_POINT)
            # Both leaves, each with a control block of the leaf version and
            # one path element, which leads to the script root.
            assert_equal(len(item["qrh3_scripts"]), 2)
            leaf_hashes = set()
            for leaf in item["qrh3_scripts"]:
                assert_equal(leaf["leaf_ver"], LEAF_TAPSCRIPT)
                assert_equal(len(leaf["control_blocks"]), 1)
                control = bytes.fromhex(leaf["control_blocks"][0])
                assert_equal(len(control), 33)
                assert_equal(control[0], LEAF_TAPSCRIPT)
                assert_equal(script_root_of(control, bytes.fromhex(leaf["script"])), script_root)
                leaf_hashes.add(leaf_hash_of(LEAF_TAPSCRIPT, bytes.fromhex(leaf["script"])).hex())
            # Three keys, as BIP-371 lists them for Taproot: each leaf key
            # with the leaf it is in, and the committed key with none. The
            # committed key was given without an origin, so it is listed as
            # its own master.
            assert_equal(len(item["taproot_bip32_derivs"]), 3)
            for derivation in item["taproot_bip32_derivs"]:
                if derivation["pubkey"] == H_POINT:
                    assert_equal(derivation["path"], "m")
                    assert_equal(derivation["leaf_hashes"], [])
                    continue
                self.check_derivation(derivation, branches=[2, 3], leaf_count=1)
                assert derivation["leaf_hashes"][0] in leaf_hashes
            for absent in ("taproot_internal_key", "taproot_merkle_root", "taproot_scripts"):
                assert absent not in item, absent
        change = [out for out in decoded["outputs"] if "qrh3_opening" in out]
        assert_equal(len(change), 1)
        script_root, key, script = self.opening_of(change[0]["qrh3_opening"])
        assert script in [out["scriptPubKey"]["hex"] for out in decoded["tx"]["vout"]]
        assert_equal(key.hex(), H_POINT)
        # The tree, in BIP-371's field, gives the script root again.
        tree = change[0]["taproot_tree"]
        assert_equal([(leaf["depth"], leaf["leaf_ver"]) for leaf in tree], [(1, LEAF_TAPSCRIPT)] * 2)
        hashes = sorted(leaf_hash_of(LEAF_TAPSCRIPT, bytes.fromhex(leaf["script"])) for leaf in tree)
        assert_equal(TaggedHash("TapBranch", hashes[0] + hashes[1]), script_root)
        assert_equal(len(change[0]["taproot_bip32_derivs"]), 3)
        for derivation in change[0]["taproot_bip32_derivs"]:
            if derivation["pubkey"] != H_POINT:
                self.check_derivation(derivation, branches=[4, 5], leaf_count=1)
        assert "taproot_internal_key" not in change[0]

        self.log.info("Script path: the node signs with one leaf key, and finalizepsbt needs nothing")
        signed = node.descriptorprocesspsbt(psbt=psbt, descriptors=leaf_key_only, finalize=False)
        assert "hex" not in signed
        for item in node.decodepsbt(signed["psbt"])["inputs"]:
            assert "taproot_key_path_sig" not in item
            assert_equal(len(item["taproot_script_path_sigs"]), 1)
            assert_equal(len(item["taproot_script_path_sigs"][0]["sig"]), 2 * 64)
        final = node.finalizepsbt(signed["psbt"])
        assert_equal(final["complete"], True)
        txids.append(node.sendrawtransaction(final["hex"]))
        for witness in self.witnesses_of(txids[-1]):
            assert_equal([len(element) for element in witness], [64, 34, 33, 66])
            assert_equal(witness[3][:2], bytes([SCHEME_SCHNORR, SPEND_SCRIPT_PATH]))
            # The script path publishes the hash of the committed key.
            assert_equal(witness[3][34:], TaggedHash("TrueNorth/QRH/v3/Key", bytes.fromhex(H_POINT)))

        self.log.info("Script path: a signer written from the specification signs for both leaves")
        psbt = tree_watch.walletcreatefundedpsbt([], [{destination: 0.25}], 0, {"fee_rate": FEE_RATE})["psbt"]
        signed, signatures = signer.sign(psbt)
        inputs = node.decodepsbt(signed)["inputs"]
        assert_equal(signatures, 2 * len(inputs))
        for item in inputs:
            assert_equal(len(item["taproot_script_path_sigs"]), 2)
        final = node.finalizepsbt(signed)
        assert_equal(final["complete"], True)
        txids.append(node.sendrawtransaction(final["hex"]))
        for witness in self.witnesses_of(txids[-1]):
            assert_equal([len(element) for element in witness], [64, 34, 33, 66])

        self.log.info("Script path: a leaf with a control block that does not lead to the root is passed over")
        psbt = tree_watch.walletcreatefundedpsbt([], [{destination: 0.25}], 0, {"fee_rate": FEE_RATE})["psbt"]
        padded = PSBT.from_base64(psbt)
        prefix = field_key(SUBTYPE_LEAF_SCRIPT)
        for item, decoded_item in zip(padded.i, node.decodepsbt(psbt)["inputs"]):
            # For the leaf this signer can satisfy, add the control block it
            # would have as the only leaf of a tree. It is the shorter one.
            own = [d["pubkey"] for d in decoded_item["taproot_bip32_derivs"] if d["path"].split("/")[1:2] in (["3"], ["5"])]
            assert_equal(len(own), 1)
            item.map[prefix + bytes([LEAF_TAPSCRIPT])] = bytes.fromhex("20" + own[0] + "ac")
        signed = node.descriptorprocesspsbt(psbt=padded.to_base64(), descriptors=leaf_key_only, finalize=True)
        assert_equal(signed["complete"], True)
        txids.append(node.sendrawtransaction(signed["hex"]))
        for witness in self.witnesses_of(txids[-1]):
            assert_equal(len(witness[2]), 33)

        self.log.info("utxoupdatepsbt writes the fields from a descriptor")
        coin = watch.listunspent()[0]
        raw = node.createpsbt([{"txid": coin["txid"], "vout": coin["vout"]}], [{destination: 0.5}])
        assert "qrh3_opening" not in node.decodepsbt(raw)["inputs"][0]
        updated = node.utxoupdatepsbt(raw, [{"desc": self.public_form(f"qrh3({tprv}/0/*)"), "range": [0, 20]}, {"desc": self.public_form(f"qrh3({tprv}/1/*)"), "range": [0, 20]}])
        item = node.decodepsbt(updated)["inputs"][0]
        assert_equal(self.opening_of(item["qrh3_opening"])[2], coin["scriptPubKey"])
        assert_equal(len(item["taproot_bip32_derivs"]), 1)
        assert "taproot_key_path_sig" not in item

        self.log.info("All of it is mined")
        block = self.generate(node, 1)[0]
        assert_equal(node.getrawmempool(), [])
        for txid in txids:
            assert_equal(node.getrawtransaction(txid, True, block)["confirmations"], 1)


if __name__ == "__main__":
    WalletQRH3PSBTTest(__file__).main()
