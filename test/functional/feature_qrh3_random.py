#!/usr/bin/env python3
# Copyright (c) 2026 The TrueNorth developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Randomized test of P2QRH v3 spends (doc/p2qrh-v3.md), in the style of feature_taproot.py.

Builds many v3 outputs with random script trees (single-key, k-of-n CHECKSIGADD, CLTV and hash-locked
leaves; some outputs script-only through the NUMS key; some with upgrade hooks: inactive schemes or
unknown leaf versions), then spends them in random transactions of 1-4 inputs, by key path or script
path, with every signature hash type.

For every input, random breakages of its witness are tried first, each alone in a transaction with the
other inputs left valid. Each must be refused both by the mempool and in a block, with the script error
the spec gives. Then the valid transaction is checked: a standard one is accepted by the mempool and
mined; a valid but non-standard one (an annex, or a spend through an upgrade hook) is refused by the
mempool and accepted in a block.

Run with --randomseed=<n> to repeat a run.
"""

import random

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
    OP_1,
    OP_3,
    OP_CHECKLOCKTIMEVERIFY,
    OP_CHECKSIG,
    OP_CHECKSIGADD,
    OP_DROP,
    OP_EQUALVERIFY,
    OP_NUMEQUAL,
    OP_SHA256,
    SIGHASH_ALL,
    SIGHASH_ANYONECANPAY,
    SIGHASH_DEFAULT,
    SIGHASH_NONE,
    SIGHASH_SINGLE,
    TaprootSignatureHash,
    sha256,
)
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import (
    assert_equal,
    assert_raises_rpc_error,
)
from test_framework.wallet import MiniWallet

ACTIVATION_HEIGHT = 201
NUM_OUTPUTS = 160
AMOUNT = 400_000
FEE_PER_INPUT = 10_000
LOCKTIME = 150                 # every test transaction's nLockTime: past, so CLTV leaves are spendable

SCHEME_SCHNORR = 0x01
INACTIVE_SCHEMES = (0xa0, 0xa3, 0xa7)                 # among the eight kept for upgrades; any other inactive scheme fails
SPEND_KEY_PATH = 0x00
SPEND_SCRIPT_PATH = 0x01
LEAF_TAPSCRIPT = 0xc0
HOOK_LEAF_VERSIONS = (0xc2, 0xc4, 0xc8, 0xce)         # among the seven kept for upgrades; any other unknown version fails
ANNEX_TAG = 0x50
# BIP-341's provably unspendable point H, for outputs without a key path (doc/p2qrh-v3.md)
NUMS = bytes.fromhex("50929b74c1a04954b78b4b6035e97a5e078a5a0f28ec96d547bfee9ace803ac0")
HASHTYPES = (SIGHASH_DEFAULT, SIGHASH_ALL, SIGHASH_NONE, SIGHASH_SINGLE,
             SIGHASH_ALL | SIGHASH_ANYONECANPAY, SIGHASH_NONE | SIGHASH_ANYONECANPAY,
             SIGHASH_SINGLE | SIGHASH_ANYONECANPAY)

ERR_SIG = "Invalid Schnorr signature"
ERR_PROGRAM = "Witness program hash mismatch"
ERR_SPEND_TYPE = "P2QRH v3 spend type is not key path or script path"
ERR_OPENING = "P2QRH v3 opening is shorter than 34 bytes"
ERR_KEYPATH_SIZE = "P2QRH v3 key path needs exactly one element under the opening"
ERR_SCRIPTPATH_SIZE = "P2QRH v3 script path needs a script and a control block under the opening"
ERR_ROOT = "P2QRH v3 Merkle path does not lead to the committed script root"
ERR_CONTROL = "Invalid Taproot control block size"
ERR_EQUALVERIFY = "Script failed an OP_EQUALVERIFY operation"
NONSTANDARD = "bad-witness-nonstandard"


def tapleaf_hash(script, leaf_ver=LEAF_TAPSCRIPT):
    return TaggedHash("TapLeaf", bytes([leaf_ver]) + ser_string(script))


def tapbranch_hash(a, b):
    return TaggedHash("TapBranch", min(a, b) + max(a, b))


def key_hash(key):
    return TaggedHash("TrueNorth/QRH/v3/Key", key)


def commitment(scheme_id, script_root, key):
    return TaggedHash("TrueNorth/QRH/v3", bytes([scheme_id]) + script_root + key_hash(key))


def opening(scheme_id, spend_type, script_root, key):
    """A script path carries the key's hash, anything else the key."""
    return bytes([scheme_id, spend_type]) + script_root + (key_hash(key) if spend_type == SPEND_SCRIPT_PATH else key)


def flip(data, pos=None):
    data = bytearray(data)
    data[random.randrange(len(data)) if pos is None else pos] ^= 1 << random.randrange(8)
    return bytes(data)


def sign(privkey, tx, spent, i, hashtype, **kwargs):
    sig = sign_schnorr(privkey, TaprootSignatureHash(tx, spent, hashtype, i, **kwargs))
    return sig + (bytes([hashtype]) if hashtype != SIGHASH_DEFAULT else b"")


class Leaf:
    """One leaf of a tree: its script, how to satisfy it, and how it can be broken."""

    def __init__(self, kind):
        self.kind = kind
        self.leaf_ver = LEAF_TAPSCRIPT
        self.keys = []
        if kind == "pk":
            self.keys = [generate_privkey()]
            self.script = CScript([compute_xonly_pubkey(self.keys[0])[0], OP_CHECKSIG])
        elif kind == "multi":
            n = random.randint(2, 4)
            self.k = random.randint(1, n)
            self.keys = [generate_privkey() for _ in range(n)]
            ops = []
            for j, key in enumerate(self.keys):
                ops += [compute_xonly_pubkey(key)[0], OP_CHECKSIG if j == 0 else OP_CHECKSIGADD]
            self.script = CScript(ops + [self.k, OP_NUMEQUAL])
        elif kind == "cltv":
            self.keys = [generate_privkey()]
            self.script = CScript([random.randint(1, LOCKTIME), OP_CHECKLOCKTIMEVERIFY, OP_DROP,
                                   compute_xonly_pubkey(self.keys[0])[0], OP_CHECKSIG])
        elif kind == "hashlock":
            self.keys = [generate_privkey()]
            self.preimage = random.randbytes(32)
            self.script = CScript([OP_SHA256, sha256(self.preimage), OP_EQUALVERIFY,
                                   compute_xonly_pubkey(self.keys[0])[0], OP_CHECKSIG])
        elif kind == "hook":
            # a leaf version kept for upgrades: an upgrade hook once the Merkle proof checks out
            self.leaf_ver = random.choice(HOOK_LEAF_VERSIONS)
            self.script = CScript([OP_1, random.randbytes(random.randint(1, 20))])
        self.hash = tapleaf_hash(self.script, self.leaf_ver)

    def inputs(self, tx, spent, i, hashtype, *, annex=None, keypath_msg=False):
        """The script inputs (bottom first); keypath_msg signs over the key-path message instead."""
        if self.kind == "hook":
            return []
        kw = {"annex": annex} if keypath_msg else {"scriptpath": True, "leaf_script": self.script, "annex": annex}
        if self.kind == "multi":
            signers = set(random.sample(range(len(self.keys)), self.k))
            # the first key's CHECKSIG takes the top element, so the stack holds the last key's signature first
            return [sign(self.keys[j], tx, spent, i, hashtype, **kw) if j in signers else b""
                    for j in reversed(range(len(self.keys)))]
        sig = sign(self.keys[0], tx, spent, i, hashtype, **kw)
        return [sig, self.preimage] if self.kind == "hashlock" else [sig]


class Output:
    """A random v3 output: a key or none (NUMS), a random tree, or an inactive scheme (an upgrade hook)."""

    def __init__(self):
        self.scheme = SCHEME_SCHNORR if random.random() < 0.9 else random.choice(INACTIVE_SCHEMES)
        if self.scheme != SCHEME_SCHNORR:
            # a key of any size: the scheme has no rules yet
            self.key, self.privkey = random.randbytes(random.choice((32, 897, 1312))), None
            self.leaves, self.root = [], random.randbytes(32)
        else:
            if random.random() < 0.75:
                self.privkey = generate_privkey()
                self.key = compute_xonly_pubkey(self.privkey)[0]
            else:
                self.privkey, self.key = None, NUMS
            kinds = ["pk", "multi", "cltv", "hashlock"] + (["hook"] if random.random() < 0.3 else [])
            self.leaves = [Leaf(random.choice(kinds)) for _ in range(random.randint(0 if self.privkey else 1, 6))]
            self.build_tree()
        self.script_pubkey = CScript([OP_3, commitment(self.scheme, self.root, self.key)])

    def build_tree(self):
        """Pair nodes at random into a Merkle tree, recording each leaf's path."""
        if not self.leaves:
            self.root = random.randbytes(32)        # a key-path-only output: any root works
            return
        nodes = [(leaf.hash, [j]) for j, leaf in enumerate(self.leaves)]
        paths = {j: [] for j in range(len(self.leaves))}
        while len(nodes) > 1:
            a, b = random.sample(range(len(nodes)), 2)
            (ha, la), (hb, lb) = nodes[a], nodes[b]
            for j in la:
                paths[j].append(hb)
            for j in lb:
                paths[j].append(ha)
            nodes = [n for k, n in enumerate(nodes) if k not in (a, b)] + [(tapbranch_hash(ha, hb), la + lb)]
        self.root = nodes[0][0]
        self.controls = [bytes([leaf.leaf_ver]) + b"".join(paths[j]) for j, leaf in enumerate(self.leaves)]


class Spend:
    """How one input spends its output, and the ways its witness can be broken."""

    def __init__(self, out):
        self.out = out
        self.hashtype = random.choice(HASHTYPES)
        self.annex = bytes([ANNEX_TAG]) + random.randbytes(random.randint(0, 8)) if random.random() < 0.1 else None
        if out.scheme != SCHEME_SCHNORR:
            self.path, self.leaf = "hook-scheme", None
        elif out.privkey and (not out.leaves or random.random() < 0.4):
            self.path, self.leaf = "key", None
        else:
            self.path = "script"
            self.j = random.randrange(len(out.leaves))
            self.leaf = out.leaves[self.j]
        self.standard = self.annex is None and self.path != "hook-scheme" and not (self.leaf and self.leaf.kind == "hook")

    def kind(self):
        return self.path if self.path != "script" else f"script/{self.leaf.kind}"

    def witness(self, tx, spent, i):
        out = self.out
        if self.path == "hook-scheme":
            stack = [opening(out.scheme, random.choice((SPEND_KEY_PATH, SPEND_SCRIPT_PATH)), out.root, out.key)]
        elif self.path == "key":
            stack = [sign(out.privkey, tx, spent, i, self.hashtype, annex=self.annex),
                     opening(SCHEME_SCHNORR, SPEND_KEY_PATH, out.root, out.key)]
        else:
            stack = self.leaf.inputs(tx, spent, i, self.hashtype, annex=self.annex) + [
                bytes(self.leaf.script), out.controls[self.j], opening(SCHEME_SCHNORR, SPEND_SCRIPT_PATH, out.root, out.key)]
        return stack + ([self.annex] if self.annex else [])

    def breakages(self, tx, spent, i):
        """[(name, broken witness, script error it must fail with)]: each is invalid by consensus."""
        out, good = self.out, self.witness(tx, spent, i)
        annex = [self.annex] if self.annex else []
        body = good[:-1] if self.annex else good          # the witness without its annex
        op = body[-1]
        b = []
        # the commitment is checked before every hook: a wrong opening never succeeds
        b.append(("opening: wrong script root", body[:-1] + [op[:2] + flip(op[2:34]) + op[34:]] + annex, ERR_PROGRAM))
        b.append(("opening: truncated below 34 bytes", body[:-1] + [op[:random.randint(0, 33)]] + annex, ERR_OPENING))
        if self.path == "hook-scheme":
            b.append(("hook scheme: wrong key", body[:-1] + [op[:34] + flip(op[34:])] + annex, ERR_PROGRAM))
            return b
        if self.path == "key":
            sig = body[0]
            b += [
                ("key path: bad signature", [flip(sig, random.randrange(64))] + body[1:] + annex, ERR_SIG),
                ("key path: signature over the script-path message",
                 [sign(out.privkey, tx, spent, i, self.hashtype, scriptpath=True, leaf_script=CScript([OP_1]), annex=self.annex)] + body[1:] + annex, ERR_SIG),
                ("key path: spend_type flipped to script path", [sig, op[:1] + bytes([SPEND_SCRIPT_PATH]) + op[2:]] + annex, ERR_PROGRAM),
                ("key path: unknown spend_type", [sig, op[:1] + bytes([random.randint(2, 255)]) + op[2:]] + annex, ERR_SPEND_TYPE),
                ("key path: opening one byte too long", [sig, op + b"\x00"] + annex, ERR_PROGRAM),
                ("key path: extra element", [random.randbytes(random.randint(0, 40)), sig, op] + annex, ERR_KEYPATH_SIZE),
            ]
            if len(tx.vin) > 1:
                other = (i + 1) % len(tx.vin)
                b.append(("key path: signature for another input",
                          [sign(out.privkey, tx, spent, other, self.hashtype, annex=self.annex)] + body[1:] + annex, ERR_SIG))
            return b
        # script path
        inputs, script, control = body[:-3], body[-3], body[-2]
        b += [
            ("script path: control block one byte too long", inputs + [script, control + b"\x00", op] + annex, ERR_CONTROL),
            ("script path: the key instead of its hash", body[:-1] + [op[:34] + out.key] + annex, ERR_PROGRAM),
            ("script path: spend_type flipped to key path", body[:-1] + [op[:1] + bytes([SPEND_KEY_PATH]) + op[2:]] + annex, ERR_PROGRAM),
            ("script path: no script or control block", [op] + annex, ERR_SCRIPTPATH_SIZE),
            ("script path: another leaf version", inputs + [script, bytes([random.choice([v for v in (LEAF_TAPSCRIPT,) + HOOK_LEAF_VERSIONS if v != control[0]])]) + control[1:], op] + annex, ERR_ROOT),
            ("script path: leaf version with the low bit flipped", inputs + [script, bytes([control[0] ^ 1]) + control[1:], op] + annex, ERR_ROOT),
        ]
        if len(control) > 1:
            b.append(("script path: tampered Merkle path", inputs + [script, control[:1] + flip(control[1:]), op] + annex, ERR_ROOT))
        others = [k for k, leaf in enumerate(out.leaves) if leaf.script != self.leaf.script]
        if others:
            b.append(("script path: another leaf's script", inputs + [bytes(out.leaves[random.choice(others)].script), control, op] + annex, ERR_ROOT))
        if self.leaf.kind != "hook":
            sigs = [k for k, x in enumerate(inputs) if len(x) in (64, 65)]
            if sigs:
                k = random.choice(sigs)
                b.append(("script path: bad signature", inputs[:k] + [flip(inputs[k], random.randrange(64))] + inputs[k + 1:] + [script, control, op] + annex, ERR_SIG))
                b.append(("script path: signatures over the key-path message",
                          self.leaf.inputs(tx, spent, i, self.hashtype, annex=self.annex, keypath_msg=True) + [script, control, op] + annex, ERR_SIG))
        if self.leaf.kind == "hashlock":
            b.append(("script path: wrong preimage", [inputs[0], flip(inputs[1])] + [script, control, op] + annex, ERR_EQUALVERIFY))
        return b


class QRH3RandomTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.extra_args = [[f"-testactivationheight=qrh3@{ACTIVATION_HEIGHT}"]]
        self.setup_clean_chain = False

    def mine(self, tx_hex):
        return self.generateblock(self.nodes[0], output="raw(51)", transactions=[tx_hex], sync_fun=self.no_op)

    def build(self, coins):
        """A transaction spending coins [(outpoint, txout, Spend)] with one output each, so SIGHASH_SINGLE always has one."""
        tx = CTransaction()
        tx.nLockTime = LOCKTIME
        tx.vin = [CTxIn(op, nSequence=0xfffffffe) for op, _, _ in coins]
        tx.vout = [CTxOut(txout.nValue - FEE_PER_INPUT, self.wallet.get_output_script()) for _, txout, _ in coins]
        tx.wit.vtxinwit = [CTxInWitness() for _ in coins]
        return tx, [txout for _, txout, _ in coins]

    def run_test(self):
        node = self.nodes[0]
        self.wallet = MiniWallet(node)
        self.generate(node, ACTIVATION_HEIGHT - node.getblockcount())
        assert_equal(node.getdeploymentinfo()["deployments"]["qrh3"]["active"], True)

        self.log.info(f"Fund {NUM_OUTPUTS} random v3 outputs")
        coins = []
        for _ in range(NUM_OUTPUTS):
            out = Output()
            sent = self.wallet.send_to(from_node=node, scriptPubKey=out.script_pubkey, amount=AMOUNT)
            coins.append((COutPoint(int(sent["txid"], 16), sent["sent_vout"]), CTxOut(AMOUNT, out.script_pubkey), out))
            if len(coins) % 20 == 0:
                self.generate(node, 1)          # keep the wallet's unconfirmed chain under the mempool's limit
        self.generate(node, 1)
        random.shuffle(coins)

        tested, broken, kinds = 0, 0, {}
        while coins:
            n = min(len(coins), random.randint(1, 4))
            batch = [(op, txout, Spend(out)) for op, txout, out in coins[:n]]
            coins = coins[n:]
            tx, spent = self.build(batch)
            good = [s.witness(tx, spent, i) for i, (_, _, s) in enumerate(batch)]

            # every breakage of every input fails, in the mempool and in a block, with the expected error
            for i, (_, _, s) in enumerate(batch):
                kinds[s.kind()] = kinds.get(s.kind(), 0) + 1
                options = s.breakages(tx, spent, i)
                for name, stack, err in random.sample(options, min(3, len(options))):
                    for k in range(n):
                        tx.wit.vtxinwit[k].scriptWitness.stack = stack if k == i else good[k]
                    bad_hex = tx.serialize().hex()
                    result = node.testmempoolaccept([bad_hex])[0]
                    assert not result["allowed"], f"mempool accepted a broken spend: {name} ({s.kind()})"
                    assert_raises_rpc_error(-25, f"({err})", lambda: self.mine(bad_hex))   # exact: "Invalid Schnorr signature" starts other errors
                    broken += 1

            # the valid transaction: standard ones through the mempool, the rest only in a block
            for k in range(n):
                tx.wit.vtxinwit[k].scriptWitness.stack = good[k]
            tx_hex = tx.serialize().hex()
            if all(s.standard for _, _, s in batch):
                result = node.testmempoolaccept([tx_hex])[0]
                assert result["allowed"], f"standard spend refused: {result.get('reject-reason')} {[s.kind() for _, _, s in batch]}"
                node.sendrawtransaction(tx_hex)
            else:
                result = node.testmempoolaccept([tx_hex])[0]
                assert not result["allowed"] and NONSTANDARD in result["reject-reason"], result
                self.mine(tx_hex)
            tested += 1
            if tested % 10 == 0:
                self.generate(node, 1)
        self.generate(node, 1)
        assert_equal(node.getrawmempool(), [])

        self.log.info(f"{tested} transactions, {sum(kinds.values())} inputs, {broken} broken spends refused")
        self.log.info("Spends: " + ", ".join(f"{k} {v}" for k, v in sorted(kinds.items())))


if __name__ == "__main__":
    QRH3RandomTest(__file__).main()
