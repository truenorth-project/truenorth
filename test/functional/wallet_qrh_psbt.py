#!/usr/bin/env python3
# Copyright (c) 2026 The TrueNorth developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Test the PSBT field for P2QRH v2 (doc/p2qrh.md, "PSBT").

A watch-only wallet that holds qrh() descriptors writes into a PSBT what a
signer without them needs: for each input and each of its own outputs the
scheme and key the output commits to, and where the key comes from. Two
signers that have never seen a descriptor then sign from the PSBT alone: the
node, given a bare private key, and a signer written here from the
specification. A wallet that signs without finalizing leaves its signature in
the PSBT, and finalizepsbt, which holds nothing, builds the witnesses.
"""

from io import BytesIO
import hashlib
import hmac
import re

from test_framework.address import base58_to_byte
from test_framework.crypto.secp256k1 import G, GE
from test_framework.key import compute_xonly_pubkey, sign_schnorr
from test_framework.messages import CTxOut, deser_compact_size, from_binary, ser_compact_size, ser_string
from test_framework.psbt import (
    PSBT,
    PSBT_IN_PROPRIETARY,
    PSBT_IN_TAP_BIP32_DERIVATION,
    PSBT_IN_TAP_KEY_SIG,
    PSBT_IN_WITNESS_UTXO,
)
from test_framework.script import SIGHASH_DEFAULT, TaprootSignatureHash, hash160
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error

FEE_RATE = 20  # sat/vB

SCHEME_SCHNORR = 0x01

# The PSBT field, from the specification.
IDENTIFIER = b"truenorth"
SUBTYPE_IN_KEY = 0x02
SUBTYPE_OUT_KEY = 0x01


def field_key(subtype):
    return bytes([PSBT_IN_PROPRIETARY]) + ser_string(IDENTIFIER) + ser_compact_size(subtype)


def v2_script(scheme_id, key):
    """The scriptPubKey that commits to a scheme and a key: v2 has no script
    tree, so the script root in the commitment is 32 zero bytes."""
    commitment = hashlib.sha256(b"TrueNorth/QRH/v1" + bytes([scheme_id]) + key + bytes(32)).digest()
    return bytes([0x52, 0x20]) + commitment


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
    return secret.to_bytes(32, "big")


def parse_derivation(value):
    """A BIP-371 key derivation value: leaf hashes, master fingerprint, path."""
    stream = BytesIO(value)
    leaf_hashes = [stream.read(32) for _ in range(deser_compact_size(stream))]
    fingerprint = stream.read(4)
    rest = stream.read()
    return leaf_hashes, fingerprint, [int.from_bytes(rest[pos:pos + 4], "little") for pos in range(0, len(rest), 4)]


class Signer:
    """A signer that holds one extended private key and no descriptor.

    It takes the scheme and key from the PSBT and checks them as the
    specification asks: they must be those of the output spent, and the key
    must derive as the PSBT says.
    """

    def __init__(self, tprv):
        self.tprv = tprv
        self.fingerprint = hash160((int.from_bytes(decode_extended(tprv)[1][1:], "big") * G).to_bytes_compressed())[:4]

    def sign(self, psbt_base64):
        psbt = PSBT.from_base64(psbt_base64)
        spent = [from_binary(CTxOut, item.map[PSBT_IN_WITNESS_UTXO]) for item in psbt.i]
        signatures = 0
        for index, item in enumerate(psbt.i):
            field = item.map[field_key(SUBTYPE_IN_KEY)]
            scheme_id, committed_key = field[0], field[1:]
            assert_equal(scheme_id, SCHEME_SCHNORR)
            assert_equal(spent[index].scriptPubKey, v2_script(scheme_id, committed_key))
            for key, value in list(item.map.items()):
                if not isinstance(key, bytes) or key[0] != PSBT_IN_TAP_BIP32_DERIVATION:
                    continue
                leaf_hashes, fingerprint, path = parse_derivation(value)
                if fingerprint != self.fingerprint:
                    continue
                assert_equal(leaf_hashes, [])
                secret = derive_private(self.tprv, path)
                xonly = compute_xonly_pubkey(secret)[0]
                assert_equal(xonly, key[1:])
                if xonly == committed_key:
                    # The key signs as it is, over BIP-341's key-path message.
                    message = TaprootSignatureHash(psbt.tx, spent, SIGHASH_DEFAULT, index)
                    item.map[PSBT_IN_TAP_KEY_SIG] = sign_schnorr(secret, message)
                    signatures += 1
        return psbt.to_base64(), signatures


class WalletQRHPSBTTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()

    def with_checksum(self, descriptor):
        return f"{descriptor}#{self.nodes[0].getdescriptorinfo(descriptor)['checksum']}"

    def public_form(self, descriptor):
        return self.nodes[0].getdescriptorinfo(descriptor)["descriptor"]

    def witnesses_of(self, txid):
        vin = self.nodes[0].getrawtransaction(txid, True)["vin"]
        return [[bytes.fromhex(item) for item in txin["txinwitness"]] for txin in vin]

    def check_key(self, item, branch):
        """A decoded input or output with the v2 key field: the script it stands for, checked against its derivation."""
        assert_equal(item["qrh_key"]["scheme_id"], SCHEME_SCHNORR)
        key = bytes.fromhex(item["qrh_key"]["key"])
        assert_equal(len(key), 32)
        # One derivation, of that key, with no leaf hashes.
        assert_equal(len(item["taproot_bip32_derivs"]), 1)
        derivation = item["taproot_bip32_derivs"][0]
        assert_equal(derivation["pubkey"], key.hex())
        assert_equal(derivation["leaf_hashes"], [])
        assert_equal(derivation["master_fingerprint"], self.fingerprint.hex())
        path = [int(step) for step in derivation["path"].split("/")[1:]]
        assert_equal(len(path), 2)
        assert_equal(path[0], branch)
        assert_equal(compute_xonly_pubkey(derive_private(self.tprv, path))[0], key)
        # Fields that are Taproot's or v3's are not used.
        for absent in ("taproot_internal_key", "taproot_merkle_root", "taproot_scripts", "taproot_tree", "qrh3_opening", "qrh3_scripts", "bip32_derivs"):
            assert absent not in item, absent
        return v2_script(SCHEME_SCHNORR, key).hex()

    def run_test(self):
        node = self.nodes[0]
        funder = node.get_wallet_rpc(self.default_wallet_name)

        node.createwallet(wallet_name="seed")
        self.tprv = extended_key(node.get_wallet_rpc("seed").listdescriptors(True)["descriptors"][0]["desc"])
        tprv = self.tprv
        signer = Signer(tprv)
        self.fingerprint = signer.fingerprint
        receive_desc, change_desc = f"qrh({tprv}/0/*)", f"qrh({tprv}/1/*)"

        self.log.info("A watch-only wallet with qrh() descriptors, and one that also holds the keys")
        node.createwallet(wallet_name="watch", blank=True, disable_private_keys=True)
        watch = node.get_wallet_rpc("watch")
        node.createwallet(wallet_name="full", blank=True)
        full = node.get_wallet_rpc("full")
        for wallet, form in ((watch, self.public_form), (full, self.with_checksum)):
            for result in wallet.importdescriptors([
                {"desc": form(receive_desc), "active": True, "internal": False, "timestamp": "now", "range": [0, 20]},
                {"desc": form(change_desc), "active": True, "internal": True, "timestamp": "now", "range": [0, 20]},
            ]):
                assert_equal(result["success"], True)
        for _ in range(6):
            address = watch.getnewaddress()
            assert address.startswith("rnorth1z"), address
            funder.sendtoaddress(address, 1)
        self.generate(node, 1)
        assert_equal(watch.getbalance(), 6)
        destination = funder.getnewaddress()

        # A signer that holds keys and no qrh() descriptor.
        key_only = [{"desc": self.with_checksum(f"pkh({tprv}/{branch}/*)"), "range": [0, 20]} for branch in (0, 1)]

        self.log.info("What the watch-only wallet writes into a PSBT")
        psbt = watch.walletcreatefundedpsbt([], [{destination: 0.25}], 0, {"fee_rate": FEE_RATE})["psbt"]
        decoded = node.decodepsbt(psbt)
        assert_equal(len(decoded["inputs"]), 1)
        for item in decoded["inputs"]:
            assert_equal(self.check_key(item, branch=0), item["witness_utxo"]["scriptPubKey"]["hex"])
            assert "taproot_key_path_sig" not in item
        assert_equal(len(decoded["outputs"]), 2)
        change = [out for out in decoded["outputs"] if "qrh_key" in out]
        assert_equal(len(change), 1)
        assert self.check_key(change[0], branch=1) in [out["scriptPubKey"]["hex"] for out in decoded["tx"]["vout"]]
        payee = [out for out in decoded["outputs"] if "qrh_key" not in out]
        assert "taproot_bip32_derivs" not in payee[0]

        self.log.info("The node signs with a bare key, and finalizepsbt needs nothing")
        signed = node.descriptorprocesspsbt(psbt=psbt, descriptors=key_only, finalize=False)
        assert "hex" not in signed
        for item in node.decodepsbt(signed["psbt"])["inputs"]:
            assert_equal(len(item["taproot_key_path_sig"]), 2 * 64)
            assert "final_scriptwitness" not in item
            assert "qrh_key" in item
        final = node.finalizepsbt(signed["psbt"])
        assert_equal(final["complete"], True)
        txids = [node.sendrawtransaction(final["hex"])]
        for witness in self.witnesses_of(txids[-1]):
            assert_equal([len(element) for element in witness], [64, 32, 1])
            assert_equal(witness[2], bytes([SCHEME_SCHNORR]))

        self.log.info("Without the field, or with a key that is not the output's, nothing is signed")
        psbt = watch.walletcreatefundedpsbt([], [{destination: 0.25}], 0, {"fee_rate": FEE_RATE})["psbt"]
        in_key = field_key(SUBTYPE_IN_KEY)
        stripped = PSBT.from_base64(psbt)
        other = PSBT.from_base64(psbt)
        for item in stripped.i:
            del item.map[in_key]
        for item in other.i:
            field = bytearray(item.map[in_key])
            field[5] ^= 0x01
            item.map[in_key] = bytes(field)
        for unusable in (stripped.to_base64(), other.to_base64()):
            unsigned = node.descriptorprocesspsbt(psbt=unusable, descriptors=key_only, finalize=False)
            for item in node.decodepsbt(unsigned["psbt"])["inputs"]:
                assert "taproot_key_path_sig" not in item
            assert_equal(node.finalizepsbt(unsigned["psbt"])["complete"], False)
        # The key of another of the signer's own outputs: the field is not
        # this output's, so the input is not signed.
        coins = watch.listunspent()
        assert len(coins) >= 2
        swapped = []
        for coin in coins[:2]:
            raw = node.createpsbt([{"txid": coin["txid"], "vout": coin["vout"]}], [{destination: 0.5}])
            swapped.append(PSBT.from_base64(watch.walletprocesspsbt(psbt=raw, sign=False)["psbt"]))
        assert swapped[0].i[0].map[in_key] != swapped[1].i[0].map[in_key]
        swapped[0].i[0].map[in_key] = swapped[1].i[0].map[in_key]
        unsigned = node.descriptorprocesspsbt(psbt=swapped[0].to_base64(), descriptors=key_only, finalize=False)
        assert "taproot_key_path_sig" not in node.decodepsbt(unsigned["psbt"])["inputs"][0]
        malformed = PSBT.from_base64(psbt)
        malformed.i[0].map[in_key] = malformed.i[0].map[in_key][:-1]
        assert_raises_rpc_error(-22, "Input P2QRH v2 key is not a scheme and a key of a valid size", node.decodepsbt, malformed.to_base64())

        self.log.info("A signer written from the specification signs the same PSBT")
        signed, signatures = signer.sign(psbt)
        assert_equal(signatures, len(node.decodepsbt(psbt)["inputs"]))
        final = node.finalizepsbt(signed)
        assert_equal(final["complete"], True)
        txids.append(node.sendrawtransaction(final["hex"]))

        self.log.info("A wallet that signs without finalizing leaves its signature in the PSBT")
        psbt = watch.walletcreatefundedpsbt([], [{destination: 0.25}], 0, {"fee_rate": FEE_RATE})["psbt"]
        processed = full.walletprocesspsbt(psbt=psbt, sign=True, finalize=False)
        assert "hex" not in processed
        for item in node.decodepsbt(processed["psbt"])["inputs"]:
            assert_equal(len(item["taproot_key_path_sig"]), 2 * 64)
            assert "final_scriptwitness" not in item
        # Another party, holding nothing, finishes it.
        final = node.finalizepsbt(processed["psbt"])
        assert_equal(final["complete"], True)
        txids.append(node.sendrawtransaction(final["hex"]))

        self.log.info("Signing and finalizing in one step still works, also with SIGHASH_ALL")
        psbt = watch.walletcreatefundedpsbt([], [{destination: 0.25}], 0, {"fee_rate": FEE_RATE})["psbt"]
        processed = full.walletprocesspsbt(psbt=psbt, sign=True, sighashtype="ALL", finalize=True)
        assert_equal(processed["complete"], True)
        txids.append(node.sendrawtransaction(processed["hex"]))
        for witness in self.witnesses_of(txids[-1]):
            assert_equal([len(element) for element in witness], [65, 32, 1])
            assert_equal(witness[0][-1], 0x01)

        self.log.info("utxoupdatepsbt writes the field from a descriptor")
        coin = watch.listunspent()[0]
        raw = node.createpsbt([{"txid": coin["txid"], "vout": coin["vout"]}], [{destination: 0.5}])
        assert "qrh_key" not in node.decodepsbt(raw)["inputs"][0]
        updated = node.utxoupdatepsbt(raw, [{"desc": self.public_form(receive_desc), "range": [0, 20]}, {"desc": self.public_form(change_desc), "range": [0, 20]}])
        item = node.decodepsbt(updated)["inputs"][0]
        assert_equal(v2_script(item["qrh_key"]["scheme_id"], bytes.fromhex(item["qrh_key"]["key"])).hex(), coin["scriptPubKey"])
        assert_equal(len(item["taproot_bip32_derivs"]), 1)
        assert "taproot_key_path_sig" not in item

        self.log.info("All of it is mined")
        block = self.generate(node, 1)[0]
        assert_equal(node.getrawmempool(), [])
        for txid in txids:
            assert_equal(node.getrawtransaction(txid, True, block)["confirmations"], 1)


if __name__ == "__main__":
    WalletQRHPSBTTest(__file__).main()
