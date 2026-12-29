#!/usr/bin/env python3
# Copyright (c) 2026 The TrueNorth developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://opensource.org/license/mit/.
'''
Independent check of the P2QRH v3 wallet test vectors
(src/test/data/p2qrh3_wallet_vectors.json).

This script shares no code with this tree: not with TrueNorth Core, not with
the functional test framework and not with contrib/testgen/gen_p2qrh3_vectors.py.
It was written from doc/p2qrh-v3.md and BIP-32, BIP-39, BIP-340, BIP-341,
BIP-342, BIP-350 and BIP-380 alone, with the Python standard library only.
That separation is the point: when the vector file changes, anyone can run
the comparison again and see whether a second implementation agrees.

Every value in the file is computed again and compared. The spends in
invalidSpending and upgradeHooks are run through a v3 validator written from
the specification's "Consensus validation" steps, and must fail with the
error the file names, in the order the specification gives.

Usage:
    verify_p2qrh3_vectors.py [PATH]              check the file (default: the
                                                 one in this tree)
    verify_p2qrh3_vectors.py --self-test [PATH]  change one value at a time in
                                                 a copy and check that each
                                                 change is reported

Exit status 0 when there is no difference (or every change was reported).
'''

import copy
import hashlib
import hmac
import json
import os
import struct
import sys

DEFAULT_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                            '..', '..', 'src', 'test', 'data', 'p2qrh3_wallet_vectors.json')

# ------------------------------------------------------------------ secp256k1
P = 2**256 - 2**32 - 977
N = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141
G = (0x79BE667EF9DCBBAC55A06295CE870B07029BFCDB2DCE28D959F2815B16F81798,
     0x483ADA7726A3C4655DA4FBFC0E1108A8FD17B448A68554199C47D08FFB10D4B8)
# BIP-341's point H, used for outputs that can only be spent by script path.
NUMS_H = bytes.fromhex('50929b74c1a04954b78b4b6035e97a5e078a5a0f28ec96d547bfee9ace803ac0')
# doc/p2qrh-v3.md: the key hash of H.
NUMS_H_KEY_HASH = '644b94ec50032d29073fcde3f8743f782e7fee2ffd588a164b701514dc9cdb5c'


def point_add(a, b):
    if a is None:
        return b
    if b is None:
        return a
    if a[0] == b[0] and (a[1] + b[1]) % P == 0:
        return None
    if a == b:
        lam = 3 * a[0] * a[0] * pow(2 * a[1], P - 2, P) % P
    else:
        lam = (b[1] - a[1]) * pow(b[0] - a[0], P - 2, P) % P
    x = (lam * lam - a[0] - b[0]) % P
    return x, (lam * (a[0] - x) - a[1]) % P


def pmul(pt, k):
    r = None
    while k:
        if k & 1:
            r = point_add(r, pt)
        pt = point_add(pt, pt)
        k >>= 1
    return r


def lift_x(x):
    if x >= P:
        return None
    c = (pow(x, 3, P) + 7) % P
    y = pow(c, (P + 1) // 4, P)
    if y * y % P != c:
        return None
    return x, y if y % 2 == 0 else P - y


def b32(i):
    return i.to_bytes(32, 'big')


def sha(b):
    return hashlib.sha256(b).digest()


def tagged(tag, msg):
    t = sha(tag.encode())
    return sha(t + t + msg)


def xonly(k):
    return b32(pmul(G, k)[0])


def schnorr_sign(msg, seckey, aux=bytes(32)):
    pt = pmul(G, seckey)
    d = seckey if pt[1] % 2 == 0 else N - seckey
    t = b32(d ^ int.from_bytes(tagged('BIP0340/aux', aux), 'big'))
    k0 = int.from_bytes(tagged('BIP0340/nonce', t + b32(pt[0]) + msg), 'big') % N
    r = pmul(G, k0)
    k = k0 if r[1] % 2 == 0 else N - k0
    e = int.from_bytes(tagged('BIP0340/challenge', b32(r[0]) + b32(pt[0]) + msg), 'big') % N
    return b32(r[0]) + b32((k + e * d) % N)


def schnorr_verify(msg, pub, sig):
    if len(pub) != 32 or len(sig) != 64:
        return False
    pt = lift_x(int.from_bytes(pub, 'big'))
    r, s = int.from_bytes(sig[:32], 'big'), int.from_bytes(sig[32:], 'big')
    if pt is None or r >= P or s >= N:
        return False
    e = int.from_bytes(tagged('BIP0340/challenge', sig[:32] + pub + msg), 'big') % N
    rr = point_add(pmul(G, s), pmul((pt[0], P - pt[1]), e))
    return rr is not None and rr[1] % 2 == 0 and rr[0] == r


# ------------------------------------------------------------------ bech32 / bech32m (BIP-173, BIP-350)
CHARSET = 'qpzry9x8gf2tvdw0s3jn54khce6mua7l'
BECH32M = 0x2BC830A3


def polymod(values):
    gen = [0x3B6A57B2, 0x26508E6D, 0x1EA119FA, 0x3D4233DD, 0x2A1462B3]
    chk = 1
    for v in values:
        b = chk >> 25
        chk = (chk & 0x1FFFFFF) << 5 ^ v
        for i in range(5):
            chk ^= gen[i] if (b >> i) & 1 else 0
    return chk


def hrp_expand(hrp):
    return [ord(c) >> 5 for c in hrp] + [0] + [ord(c) & 31 for c in hrp]


def convertbits(data, frm, to, pad):
    acc = bits = 0
    out = []
    for v in data:
        acc = (acc << frm) | v
        bits += frm
        while bits >= to:
            bits -= to
            out.append((acc >> bits) & ((1 << to) - 1))
    if pad and bits:
        out.append((acc << (to - bits)) & ((1 << to) - 1))
    elif not pad and (bits >= frm or (acc << (to - bits)) & ((1 << to) - 1)):
        return None
    return out


def segwit_encode(hrp, ver, prog):
    data = [ver] + convertbits(prog, 8, 5, True)
    const = 1 if ver == 0 else BECH32M
    pm = polymod(hrp_expand(hrp) + data + [0] * 6) ^ const
    return hrp + '1' + ''.join(CHARSET[d] for d in data + [(pm >> 5 * (5 - i)) & 31 for i in range(6)])


def segwit_decode(hrp, addr):
    '''Returns (version, program) or None, following BIP-350's decoder.'''
    if any(ord(c) < 33 or ord(c) > 126 for c in addr) or (addr.lower() != addr and addr.upper() != addr):
        return None
    addr = addr.lower()
    pos = addr.rfind('1')
    if pos < 1 or pos + 7 > len(addr) or len(addr) > 90 or addr[:pos] != hrp:
        return None
    if any(c not in CHARSET for c in addr[pos + 1:]):
        return None
    data = [CHARSET.find(c) for c in addr[pos + 1:]]
    pm = polymod(hrp_expand(hrp) + data)
    enc = 1 if pm == 1 else BECH32M if pm == BECH32M else None
    if enc is None:
        return None
    data = data[:-6]
    if not data:
        return None
    ver = data[0]
    prog = convertbits(data[1:], 5, 8, False)
    if prog is None or len(prog) < 2 or len(prog) > 40 or ver > 16:
        return None
    if ver == 0 and len(prog) not in (20, 32):
        return None
    if (ver == 0 and enc != 1) or (ver != 0 and enc != BECH32M):
        return None
    return ver, bytes(prog)


HRP = {'main': 'north', 'test': 'tnorth', 'testnet4': 'tnorth4', 'signet': 'snorth', 'regtest': 'rnorth'}

# ------------------------------------------------------------------ BIP-32 / BIP-39 / base58
B58 = '123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz'


def b58check_decode(s):
    n = 0
    for c in s:
        n = n * 58 + B58.index(c)
    raw = n.to_bytes((n.bit_length() + 7) // 8, 'big')
    raw = b'\x00' * (len(s) - len(s.lstrip('1'))) + raw
    body, chk = raw[:-4], raw[-4:]
    assert sha(sha(body))[:4] == chk, 'base58 checksum'
    return body


def b58check_encode(body):
    raw = body + sha(sha(body))[:4]
    n = int.from_bytes(raw, 'big')
    s = ''
    while n:
        n, r = divmod(n, 58)
        s = B58[r] + s
    return '1' * (len(raw) - len(raw.lstrip(b'\x00'))) + s


def ser_pub(k):
    pt = pmul(G, k)
    return bytes([2 + (pt[1] & 1)]) + b32(pt[0])


def ckd_priv(k, c, i):
    data = (b'\x00' + b32(k) if i >= 0x80000000 else ser_pub(k)) + struct.pack('>I', i)
    h = hmac.new(c, data, hashlib.sha512).digest()
    return (int.from_bytes(h[:32], 'big') + k) % N, h[32:]


def ckd_pub(pt, c, i):
    assert i < 0x80000000
    comp = bytes([2 + (pt[1] & 1)]) + b32(pt[0])
    h = hmac.new(c, comp + struct.pack('>I', i), hashlib.sha512).digest()
    return point_add(pmul(G, int.from_bytes(h[:32], 'big')), pt), h[32:]


def parse_path(path):
    out = []
    for p in path.split('/')[1:]:
        out.append(int(p[:-1]) | 0x80000000 if p[-1] in "h'" else int(p))
    return out


def hash160(b):
    return hashlib.new('ripemd160', sha(b)).digest()


def decode_ext(s):
    body = b58check_decode(s)
    assert len(body) == 78
    return {'ver': body[:4], 'depth': body[4], 'fingerprint': body[5:9], 'child': body[9:13], 'cc': body[13:45], 'key': body[45:]}


def point_from_compressed(b):
    pt = lift_x(int.from_bytes(b[1:], 'big'))
    return pt if pt[1] % 2 == b[0] - 2 else (pt[0], P - pt[1])


# ------------------------------------------------------------------ descriptor checksum (BIP-380)
INPUT_CHARSET = "0123456789()[],'/*abcdefgh@:$%{}IJKLMNOPQRSTUVWXYZ&+-.;<=>?!^_|~ijklmnopqrstuvwxyzABCDEFGH`#\"\\ "


def descsum_polymod(symbols):
    gen = [0xF5DEE51989, 0xA9FDCA3312, 0x1BAB10E32D, 0x3706B1677A, 0x644D626FFD]
    chk = 1
    for v in symbols:
        top = chk >> 35
        chk = (chk & 0x7FFFFFFFF) << 5 ^ v
        for i in range(5):
            chk ^= gen[i] if (top >> i) & 1 else 0
    return chk


def descsum_create(s):
    symbols, groups = [], []
    for c in s:
        v = INPUT_CHARSET.find(c)
        symbols.append(v & 31)
        groups.append(v >> 5)
        if len(groups) == 3:
            symbols.append(groups[0] * 9 + groups[1] * 3 + groups[2])
            groups = []
    if len(groups) == 1:
        symbols.append(groups[0])
    elif len(groups) == 2:
        symbols.append(groups[0] * 3 + groups[1])
    chk = descsum_polymod(symbols + [0] * 8) ^ 1
    return s + '#' + ''.join(CHARSET[(chk >> (5 * (7 - i))) & 31] for i in range(8))


# ------------------------------------------------------------------ v3 commitment, script tree
def key_hash(pub):
    return tagged('TrueNorth/QRH/v3/Key', pub)


def commitment(scheme, root, khash):
    return tagged('TrueNorth/QRH/v3', bytes([scheme]) + root + khash)


def notree_root(cc, pub):
    return tagged('TrueNorth/QRH/v3/NoTree', cc + pub)


def cs(n):
    if n < 0xFD:
        return bytes([n])
    if n <= 0xFFFF:
        return b'\xfd' + struct.pack('<H', n)
    return b'\xfe' + struct.pack('<I', n)


def tapleaf(ver, script):
    return tagged('TapLeaf', bytes([ver]) + cs(len(script)) + script)


def tapbranch(a, b):
    return tagged('TapBranch', min(a, b) + max(a, b))


def tree(node):
    '''BIP-341's taproot_tree_helper: returns ([(leaf dict, leaf hash, path)], root).'''
    if isinstance(node, dict):
        h = tapleaf(node['leafVersion'], bytes.fromhex(node['script']))
        return [(node, h, b'')], h
    if len(node) == 1:
        return tree(node[0])
    left, lh = tree(node[0])
    right, rh = tree(node[1])
    return [(lf, h, p + rh) for lf, h, p in left] + [(lf, h, p + lh) for lf, h, p in right], tapbranch(lh, rh)


# ------------------------------------------------------------------ transactions and BIP-341 signature message
def parse_tx(raw):
    b = bytes.fromhex(raw)
    pos = 0

    def take(n):
        nonlocal pos
        v = b[pos:pos + n]
        pos += n
        return v

    def varint():
        f = take(1)[0]
        return f if f < 0xFD else struct.unpack('<H', take(2))[0] if f == 0xFD else struct.unpack('<I', take(4))[0]

    version = struct.unpack('<i', take(4))[0]
    seg = b[pos:pos + 2] == b'\x00\x01'
    if seg:
        take(2)
    vin = []
    for _ in range(varint()):
        prev = take(36)
        ss = take(varint())
        vin.append({'prev': prev, 'scriptSig': ss, 'seq': struct.unpack('<I', take(4))[0], 'wit': []})
    vout = []
    for _ in range(varint()):
        amt = struct.unpack('<q', take(8))[0]
        vout.append((amt, take(varint())))
    if seg:
        for i in vin:
            i['wit'] = [take(varint()) for _ in range(varint())]
    lock = struct.unpack('<I', take(4))[0]
    assert pos == len(b)
    return {'version': version, 'vin': vin, 'vout': vout, 'lock': lock}


def ser_tx(tx, with_wit):
    w = with_wit and any(i['wit'] for i in tx['vin'])
    b = struct.pack('<i', tx['version']) + (b'\x00\x01' if w else b'') + cs(len(tx['vin']))
    for i in tx['vin']:
        b += i['prev'] + cs(len(i['scriptSig'])) + i['scriptSig'] + struct.pack('<I', i['seq'])
    b += cs(len(tx['vout'])) + b''.join(struct.pack('<q', a) + cs(len(s)) + s for a, s in tx['vout'])
    if w:
        for i in tx['vin']:
            b += cs(len(i['wit'])) + b''.join(cs(len(x)) + x for x in i['wit'])
    return b + struct.pack('<I', tx['lock'])


def ser_out(a, s):
    return struct.pack('<q', a) + cs(len(s)) + s


def shared_hashes(tx, utxos):
    return {'hashPrevouts': sha(b''.join(i['prev'] for i in tx['vin'])),
            'hashAmounts': sha(b''.join(struct.pack('<q', u[0]) for u in utxos)),
            'hashScriptPubkeys': sha(b''.join(cs(len(u[1])) + u[1] for u in utxos)),
            'hashSequences': sha(b''.join(struct.pack('<I', i['seq']) for i in tx['vin'])),
            'hashOutputs': sha(b''.join(ser_out(a, s) for a, s in tx['vout']))}


def sigmsg(tx, utxos, idx, ht, ext_flag=0, annex=None, leaf=None):
    '''BIP-341 SigMsg(hash_type, ext_flag), with BIP-342's extension when ext_flag is 1. None for an invalid one.'''
    if ht not in (0x00, 0x01, 0x02, 0x03, 0x81, 0x82, 0x83):
        return None
    out_type = 1 if ht == 0 else ht & 3
    acp = ht & 0x80
    if out_type == 3 and idx >= len(tx['vout']):
        return None
    h = shared_hashes(tx, utxos)
    m = bytes([ht]) + struct.pack('<i', tx['version']) + struct.pack('<I', tx['lock'])
    if not acp:
        m += h['hashPrevouts'] + h['hashAmounts'] + h['hashScriptPubkeys'] + h['hashSequences']
    if out_type not in (2, 3):
        m += h['hashOutputs']
    m += bytes([ext_flag * 2 + (1 if annex is not None else 0)])
    if acp:
        i = tx['vin'][idx]
        m += i['prev'] + struct.pack('<q', utxos[idx][0]) + cs(len(utxos[idx][1])) + utxos[idx][1] + struct.pack('<I', i['seq'])
    else:
        m += struct.pack('<I', idx)
    if annex is not None:
        m += sha(cs(len(annex)) + annex)
    if out_type == 3:
        m += sha(ser_out(*tx['vout'][idx]))
    if ext_flag == 1:
        m += leaf + b'\x00' + struct.pack('<I', 0xFFFFFFFF)
    return b'\x00' + m


def sighash_from_msg(m):
    return tagged('TapSighash', m)


# ------------------------------------------------------------------ v3 validator, from doc/p2qrh-v3.md "Consensus validation"
class Fail(Exception):
    pass


def check_sig(sig, pub, tx, utxos, idx, annex, leaf=None):
    '''BIP-341/342 signature rules. Returns True, or raises Fail with the script error name.'''
    if len(sig) == 65:
        ht = sig[64]
        if ht == 0:
            raise Fail('SCHNORR_SIG_HASHTYPE')
        sig = sig[:64]
    elif len(sig) == 64:
        ht = 0
    else:
        raise Fail('SCHNORR_SIG_SIZE')
    m = sigmsg(tx, utxos, idx, ht, 1 if leaf is not None else 0, annex, leaf)
    if m is None:
        raise Fail('SCHNORR_SIG_HASHTYPE')
    if not schnorr_verify(sighash_from_msg(m), pub, sig):
        raise Fail('SCHNORR_SIG')
    return True


def run_tapscript(script, stack, tx, utxos, idx, annex, leaf):
    '''Just enough tapscript for the vectors: pushes, OP_TRUE and OP_CHECKSIG.'''
    stack = list(stack)
    pos = 0
    while pos < len(script):
        op = script[pos]
        pos += 1
        if 1 <= op <= 75:
            stack.append(script[pos:pos + op])
            pos += op
        elif op == 0x51:
            stack.append(b'\x01')
        elif op == 0xAC:  # OP_CHECKSIG, BIP-342
            if len(stack) < 2:
                raise Fail('INVALID_STACK_OPERATION')
            pub, sig = stack.pop(), stack.pop()
            if len(pub) == 0:
                raise Fail('PUBKEYTYPE')
            ok = False
            if len(sig):
                if len(pub) == 32:
                    ok = check_sig(sig, pub, tx, utxos, idx, annex, leaf)
                else:
                    ok = True  # unknown public key type
            stack.append(b'\x01' if ok else b'')
        else:
            raise Fail('unsupported opcode 0x%02x in this checker' % op)
    if len(stack) != 1:
        raise Fail('CLEANSTACK')
    if not any(stack[0]):
        raise Fail('EVAL_FALSE')


def validate_v3(spk, witness, tx, utxos, idx, standard=False):
    '''Returns None if valid, else the error name. standard adds the two DISCOURAGE flags used in the vectors.'''
    try:
        assert spk[0] == 0x53 and spk[1] == 32 and len(spk) == 34
        program = spk[2:]
        stack = list(witness)
        if not stack:
            raise Fail('WITNESS_PROGRAM_WITNESS_EMPTY')
        annex = None
        if len(stack) >= 2 and stack[-1] and stack[-1][0] == 0x50:
            annex = stack.pop()
        opening = stack.pop()
        if len(opening) < 34:
            raise Fail('QRH3_OPENING_SIZE')
        scheme, spend_type, root, key_data = opening[0], opening[1], opening[2:34], opening[34:]
        if spend_type == 0x01:
            if len(key_data) != 32:
                raise Fail('QRH3_OPENING_SIZE')
            kh = key_data
        else:
            kh = key_hash(key_data)
        if commitment(scheme, root, kh) != program:
            raise Fail('WITNESS_PROGRAM_MISMATCH')
        if scheme != 0x01:
            if not 0xA0 <= scheme <= 0xA7:
                raise Fail('QRH_SCHEME_UNKNOWN')
            if standard:
                raise Fail('DISCOURAGE_UPGRADABLE_WITNESS_PROGRAM')
            return None
        if spend_type not in (0, 1):
            raise Fail('QRH3_SPEND_TYPE')
        if spend_type == 0:
            if len(key_data) != 32:
                raise Fail('QRH_PUBKEY_SIZE')
            if len(stack) != 1:
                raise Fail('QRH3_KEYPATH_WITNESS_SIZE')
            check_sig(stack[0], key_data, tx, utxos, idx, annex)
            return None
        if len(stack) < 2:
            raise Fail('QRH3_SCRIPTPATH_WITNESS_SIZE')
        control, script = stack.pop(), stack.pop()
        if len(control) < 1 or len(control) > 1 + 32 * 128 or (len(control) - 1) % 32:
            raise Fail('TAPROOT_WRONG_CONTROL_SIZE')
        leaf = tapleaf(control[0], script)
        k = leaf
        for i in range(1, len(control), 32):
            k = tapbranch(k, control[i:i + 32])
        if k != root:
            raise Fail('QRH3_SCRIPT_ROOT_MISMATCH')
        if control[0] != 0xC0:
            if control[0] not in (0xC2, 0xC4, 0xC6, 0xC8, 0xCA, 0xCC, 0xCE):
                raise Fail('QRH3_LEAF_VERSION')
            if standard:
                raise Fail('DISCOURAGE_UPGRADABLE_TAPROOT_VERSION')
            return None
        run_tapscript(script, stack, tx, utxos, idx, annex, leaf)
        return None
    except Fail as e:
        return str(e)


# ------------------------------------------------------------------ the checks
class Count:
    def __init__(self):
        self.n = 0
        self.bad = []

    def eq(self, what, got, want):
        self.n += 1
        if isinstance(got, bytes):
            got = got.hex()
        if got != want:
            self.bad.append((what, got, want))


def check_constants(d, c):
    c.eq('key hash of H (doc/p2qrh-v3.md)', key_hash(NUMS_H), NUMS_H_KEY_HASH)


def check_commitments(d, c):
    for v in d['commitment']:
        g, it, ex = v['given'], v['intermediary'], v['expected']
        pub, root = bytes.fromhex(g['pubkey']), bytes.fromhex(g['scriptRoot'])
        if 'chaincode' in g:
            c.eq('no-tree root from chain code', notree_root(bytes.fromhex(g['chaincode']), pub), g['scriptRoot'])
        kh = key_hash(pub)
        c.eq('keyHash', kh, it['keyHash'])
        c.eq('commitmentMessage', bytes([g['schemeId']]) + root + kh, it['commitmentMessage'])
        cm = commitment(g['schemeId'], root, kh)
        c.eq('commitment', cm, it['commitment'])
        c.eq('scriptPubKey', b'\x53\x20' + cm, ex['scriptPubKey'])
        for chain, addr in ex['addresses'].items():
            c.eq('address ' + chain, segwit_encode(HRP[chain], 3, cm), addr)
            c.eq('address decodes ' + chain, segwit_decode(HRP[chain], addr), (3, cm))
        c.eq('keyPathOpening', bytes([g['schemeId'], 0]) + root + pub, ex['keyPathOpening'])
        c.eq('scriptPathOpening', bytes([g['schemeId'], 1]) + root + kh, ex['scriptPathOpening'])


def check_invalid_addresses(d, c):
    for v in d['invalidAddresses']:
        r = segwit_decode(HRP[v['chain']], v['address'])
        if v.get('valid_but_not_p2qrh3'):
            c.eq('decodes but not v3/32 (%s)' % v['comment'][:40], r is not None and not (r[0] == 3 and len(r[1]) == 32), True)
        else:
            c.eq('refused (%s)' % v['comment'][:40], r, None)


def check_trees(d, c):
    for v in d['scriptTree']:
        g, it, ex = v['given'], v['intermediary'], v['expected']
        leaves, root = tree(g['scriptTree'])
        by_id = sorted(leaves, key=lambda x: x[0]['id'])
        c.eq('leafHashes', [h.hex() for _, h, _ in by_id], it['leafHashes'])
        c.eq('scriptRoot', root, it['scriptRoot'])
        pub = bytes.fromhex(g['pubkey'])
        kh = key_hash(pub)
        c.eq('keyHash', kh, it['keyHash'])
        cm = commitment(g['schemeId'], root, kh)
        c.eq('commitment', cm, it['commitment'])
        c.eq('scriptPubKey', b'\x53\x20' + cm, ex['scriptPubKey'])
        for chain, addr in ex['addresses'].items():
            c.eq('address ' + chain, segwit_encode(HRP[chain], 3, cm), addr)
        c.eq('controlBlocks', [(bytes([lf['leafVersion']]) + p).hex() for lf, _, p in by_id], ex['scriptPathControlBlocks'])
        c.eq('scriptPathOpening', bytes([g['schemeId'], 1]) + root + kh, ex['scriptPathOpening'])
        if g.get('descriptor'):
            body = g['descriptor'].split('#')[0]
            c.eq('descriptor checksum', descsum_create(body), g['descriptor'])


def check_derivation(d, c):
    dv = d['derivation']
    seed = hashlib.pbkdf2_hmac('sha512', dv['mnemonic'].encode(), ('mnemonic' + dv['passphrase']).encode(), 2048)
    c.eq('seed', seed, dv['seed'])
    master = hmac.new(b'Bitcoin seed', seed, hashlib.sha512).digest()
    mk, mc = int.from_bytes(master[:32], 'big'), master[32:]
    master_fingerprint = hash160(ser_pub(mk))[:4]
    for ch in dv['chains']:
        root = decode_ext(ch['rootXprv'])
        c.eq('root xprv ' + ch['chain'], b58check_encode(root['ver'] + bytes([0]) + bytes(4) + bytes(4) + mc + b'\x00' + b32(mk)), ch['rootXprv'])
        k, cc, parent = mk, mc, mk
        for i in parse_path(ch['accountPath']):
            parent = k
            k, cc = ckd_priv(k, cc, i)
        path = parse_path(ch['accountPath'])
        fingerprint = hash160(ser_pub(parent))[:4]
        head = bytes([len(path)]) + fingerprint + struct.pack('>I', path[-1]) + cc
        c.eq('account xprv ' + ch['chain'], b58check_encode(decode_ext(ch['accountXprv'])['ver'] + head + b'\x00' + b32(k)), ch['accountXprv'])
        c.eq('account xpub ' + ch['chain'], b58check_encode(decode_ext(ch['accountXpub'])['ver'] + head + ser_pub(k)), ch['accountXpub'])
        origin = '[%s%s]' % (master_fingerprint.hex(), ch['accountPath'][1:].replace("'", 'h'))
        for branch, name in ((0, 'receiveDescriptor'), (1, 'changeDescriptor')):
            c.eq(name + ' ' + ch['chain'], descsum_create('qrh3(%s%s/%d/*)' % (origin, ch['accountXpub'], branch)), ch[name])
        acc_pt = pmul(G, k)
        for key in ch['keys']:
            kk, kc = k, cc
            for i in parse_path(key['path'])[len(path):]:
                kk, kc = ckd_priv(kk, kc, i)
            # the same key and chain code from the account xpub alone (what a watch-only wallet does)
            pt, pc = acc_pt, cc
            for i in parse_path(key['path'])[len(path):]:
                pt, pc = ckd_pub(pt, pc, i)
            c.eq('public derivation matches private ' + key['path'], (pt[0], pc), (pmul(G, kk)[0], kc))
            pub = xonly(kk)
            c.eq('privkey ' + key['path'], b32(kk), key['privkey'])
            c.eq('xonly ' + key['path'], pub, key['xonlyPubkey'])
            c.eq('odd Y ' + key['path'], pmul(G, kk)[1] % 2 == 1, key['fullPubkeyHasOddY'])
            c.eq('chaincode ' + key['path'], kc, key['chaincode'])
            nt = notree_root(kc, pub)
            c.eq('noTreeRoot ' + key['path'], nt, key['noTreeRoot'])
            kh = key_hash(pub)
            c.eq('keyHash ' + key['path'], kh, key['keyHash'])
            cm = commitment(1, nt, kh)
            c.eq('commitment ' + key['path'], cm, key['commitment'])
            c.eq('scriptPubKey ' + key['path'], b'\x53\x20' + cm, key['scriptPubKey'])
            c.eq('address ' + key['path'], segwit_encode(HRP[ch['chain']], 3, cm), key['address'])


def check_descriptors(d, c):
    for v in d['descriptors']:
        desc = v['descriptor']
        body = desc.split('#')[0]
        c.eq('checksum ' + body[:30], descsum_create(body), desc)
        idx = v['index']
        if body.startswith('rawqrh3('):
            key, root = body[8:-1].split(',')
            pub, root = bytes.fromhex(key), bytes.fromhex(root)
        elif ',' not in body:
            arg = body[5:-1]
            if len(arg) == 64:
                pub, root = bytes.fromhex(arg), bytes(32)
            else:
                e = decode_ext(arg)
                pub, root = e['key'][1:], notree_root(e['cc'], e['key'][1:])
        else:
            key, rest = body[5:-1].split(',', 1)
            pub = bytes.fromhex(key)
            leaves = []
            for part in rest.strip('{}').split('),pk('):
                xp = part.replace('pk(', '').rstrip(')')
                xpub, b, _ = xp.split('/')
                e = decode_ext(xpub)
                pt, cc = point_from_compressed(e['key']), e['cc']
                for i in (int(b), idx):
                    pt, cc = ckd_pub(pt, cc, i)
                leaves.append({'leafVersion': 0xC0, 'script': (b'\x20' + b32(pt[0]) + b'\xac').hex()})
            _, root = tree(leaves)
        c.eq('scriptRoot ' + v['comment'][:40], root, v['scriptRoot'])
        cm = commitment(1, root, key_hash(pub))
        c.eq('scriptPubKey ' + v['comment'][:40], b'\x53\x20' + cm, v['scriptPubKey'])
        c.eq('address ' + v['comment'][:40], segwit_encode('north', 3, cm), v['address'])


def utxo_list(given):
    return [(u['amount'], bytes.fromhex(u['scriptPubKey'])) for u in given['utxosSpent']]


def check_spends(d, c):
    for kind in ('keyPathSpending', 'scriptPathSpending'):
        for v in d[kind]:
            tx = parse_tx(v['given']['rawUnsignedTx'])
            utxos = utxo_list(v['given'])
            for name, val in shared_hashes(tx, utxos).items():
                c.eq(kind + ' ' + name, val, v['intermediary'][name])
            for inp in v['inputSpending']:
                g, it = inp['given'], inp['intermediary']
                idx, ht = g['txinIndex'], g['hashType']
                if kind == 'keyPathSpending':
                    sk = int(g['privkey'], 16)
                    pub = xonly(sk)
                    c.eq('xonly', pub, it['xonlyPubkey'])
                    c.eq('keyHash', key_hash(pub), it['keyHash'])
                    root = bytes.fromhex(g['scriptRoot'])
                    c.eq("spent output is this key's commitment", b'\x53\x20' + commitment(1, root, key_hash(pub)), utxos[idx][1].hex())
                    m = sigmsg(tx, utxos, idx, ht)
                    opening = bytes([1, 0]) + root + pub
                    leaf = None
                else:
                    sk = int(g['leafPrivkey'], 16)
                    leaves, root = tree(g['scriptTree'])
                    lf = [x for x in leaves if x[0]['id'] == g['leafId']][0]
                    c.eq('leafHash', lf[1], it['leafHash'])
                    c.eq('scriptRoot', root, it['scriptRoot'])
                    kh = key_hash(bytes.fromhex(g['pubkey']))
                    c.eq('keyHash', kh, it['keyHash'])
                    cb = bytes([lf[0]['leafVersion']]) + lf[2]
                    c.eq('controlBlock', cb, it['controlBlock'])
                    c.eq("spent output is this tree's commitment", b'\x53\x20' + commitment(1, root, kh), utxos[idx][1].hex())
                    c.eq('leaf key is the signing key', bytes.fromhex(lf[0]['script'])[1:33], xonly(sk).hex())
                    leaf = lf[1]
                    m = sigmsg(tx, utxos, idx, ht, 1, None, leaf)
                    opening = bytes([1, 1]) + root + kh
                c.eq('sigMsg %s %d' % (kind, idx), m, it['sigMsg'])
                sh = sighash_from_msg(m)
                c.eq('sigHash %s %d' % (kind, idx), sh, it['sigHash'])
                sig = schnorr_sign(sh, sk) + (bytes([ht]) if ht else b'')
                wit = [sig, opening] if leaf is None else [sig, bytes.fromhex(lf[0]['script']), cb, opening]
                c.eq('witness %s %d' % (kind, idx), [w.hex() for w in wit], inp['expected']['witness'])
                tx['vin'][idx]['wit'] = wit
                if kind == 'scriptPathSpending':
                    c.eq('script-path witness does not contain the committed key %d' % idx,
                         any(bytes.fromhex(g['pubkey']) in w for w in wit), False)
            signed = ser_tx(tx, True)
            c.eq(kind + ' signedTx', signed, v['expected']['signedTx'])
            c.eq(kind + ' txid', sha(sha(ser_tx(tx, False)))[::-1], v['expected']['txid'])
            c.eq(kind + ' wtxid', sha(sha(signed))[::-1], v['expected']['wtxid'])
            for i in range(len(tx['vin'])):
                c.eq('%s input %d valid under this validator' % (kind, i),
                     validate_v3(utxos[i][1], tx['vin'][i]['wit'], tx, utxos, i), None)


def check_invalid_spending(d, c):
    for spend in ('keyPath', 'scriptPath'):
        base = d[spend + 'Spending'][0]
        tx = parse_tx(base['expected']['signedTx'])
        utxos = utxo_list(base['given'])
        for v in d['invalidSpending']:
            if v['spend'] != spend:
                continue
            wit = [bytes.fromhex(x) for x in v['witness']]
            c.eq('invalid: ' + v['comment'], validate_v3(utxos[0][1], wit, tx, utxos, 0), v['scriptError'])


def check_upgrade_hooks(d, c):
    for v in d['upgradeHooks']:
        tx = parse_tx(v['given']['rawUnsignedTx'])
        utxos = utxo_list(v['given'])
        wit = [bytes.fromhex(x) for x in v['given']['witness']]
        got = validate_v3(utxos[0][1], wit, tx, utxos, 0)
        c.eq('hook consensus: ' + v['comment'][:50], got is None, v['expected']['consensusValid'])
        if not v['expected']['consensusValid']:
            c.eq('hook error: ' + v['comment'][:50], got, v['expected']['scriptError'])
        c.eq('hook policy: ' + v['comment'][:50], validate_v3(utxos[0][1], wit, tx, utxos, 0, standard=True), v['expected']['policyError'])


SECTIONS = [('specification constants', check_constants), ('commitment', check_commitments),
            ('invalidAddresses', check_invalid_addresses), ('scriptTree', check_trees),
            ('derivation', check_derivation), ('descriptors', check_descriptors),
            ('keyPathSpending + scriptPathSpending', check_spends), ('invalidSpending', check_invalid_spending),
            ('upgradeHooks', check_upgrade_hooks)]


def run_checks(d):
    '''Returns ([(section, comparisons, differences)], [(what, got, want)]).'''
    rows, bad = [], []
    for name, fn in SECTIONS:
        c = Count()
        try:
            fn(d, c)
        except (KeyError, IndexError, TypeError, ValueError, AssertionError) as e:
            c.bad.append((name + ': the file could not be read as expected', repr(e), 'a readable section'))
        rows.append((name, c.n, len(c.bad)))
        bad += c.bad
    return rows, bad


# ------------------------------------------------------------------ self-test: is the comparison empty?
FLIP = 'flip the last hex digit'


def get_at(d, path):
    for p in path:
        d = d[p]
    return d


def set_at(d, path, value):
    get_at(d, path[:-1])[path[-1]] = value


def flip(h):
    return h[:-1] + ('0' if h[-1] != '0' else '1')


# (what is changed, where, how): how is FLIP, another path in the file, or ('value', a, b) to set a, or b if
# the file already has a.
MUTATIONS = [
    ('a key hash', ['commitment', 0, 'intermediary', 'keyHash'], FLIP),
    ('a commitment under scheme 0xa0', ['commitment', 3, 'intermediary', 'commitment'], FLIP),
    ('a testnet4 address', ['commitment', 1, 'expected', 'addresses', 'testnet4'], ['commitment', 1, 'expected', 'addresses', 'test']),
    ('a script-path opening that carries the key', ['commitment', 2, 'expected', 'scriptPathOpening'], ['commitment', 2, 'expected', 'keyPathOpening']),
    ('an invalid address made valid', ['invalidAddresses', 0, 'address'], ['commitment', 0, 'expected', 'addresses', 'main']),
    ('a control block', ['scriptTree', 2, 'expected', 'scriptPathControlBlocks', 0], FLIP),
    ('the leaf hash of the 0xc1 leaf', ['scriptTree', 3, 'intermediary', 'leafHashes', 3], FLIP),
    ('a no-tree root', ['derivation', 'chains', 0, 'keys', 1, 'noTreeRoot'], FLIP),
    ('the testnet4 account xpub', ['derivation', 'chains', 1, 'accountXpub'], ['derivation', 'chains', 0, 'accountXpub']),
    ('a descriptor checksum', ['descriptors', 2, 'descriptor'], ('last', 'q', 'p')),
    ("a descriptor's script root", ['descriptors', 4, 'scriptRoot'], ['descriptors', 3, 'scriptRoot']),
    ('a signature hash', ['keyPathSpending', 1, 'inputSpending', 5, 'intermediary', 'sigHash'], FLIP),
    ('hashOutputs', ['keyPathSpending', 1, 'intermediary', 'hashOutputs'], FLIP),
    ('a script-path signature', ['scriptPathSpending', 0, 'inputSpending', 1, 'expected', 'witness', 0], FLIP),
    ('a wtxid', ['scriptPathSpending', 0, 'expected', 'wtxid'], FLIP),
    ('an error name', ['invalidSpending', 9, 'scriptError'], ('value', 'QRH3_SPEND_TYPE', 'SCHNORR_SIG')),
    ('an invalid spend given a valid witness', ['invalidSpending', 11, 'witness'], ['keyPathSpending', 0, 'inputSpending', 0, 'expected', 'witness']),
    ('an upgrade hook said invalid', ['upgradeHooks', 2, 'expected', 'consensusValid'], ('value', False, True)),
    ("an upgrade hook's policy error", ['upgradeHooks', 1, 'expected', 'policyError'], ('value', 'DISCOURAGE_UPGRADABLE_TAPROOT_VERSION', 'SCHNORR_SIG')),
    ('a refused scheme_id said valid', ['upgradeHooks', 8, 'expected', 'consensusValid'], ('value', True, False)),
    ('a refused leaf version said valid', ['upgradeHooks', 11, 'expected', 'consensusValid'], ('value', True, False)),
    ("a refused leaf version's error", ['upgradeHooks', 12, 'expected', 'scriptError'], ('value', 'QRH_SCHEME_UNKNOWN', 'QRH3_LEAF_VERSION')),
]


def mutate(d, path, how):
    old = get_at(d, path)
    if how == FLIP:
        new = flip(old)
    elif isinstance(how, list):
        new = copy.deepcopy(get_at(d, how))
    elif how[0] == 'last':
        new = old[:-1] + (how[1] if old[-1] != how[1] else how[2])
    else:
        new = how[1] if old != how[1] else how[2]
    set_at(d, path, new)
    return old != new


def self_test(d0):
    caught = 0
    for name, path, how in MUTATIONS:
        d = copy.deepcopy(d0)
        try:
            changed = mutate(d, path, how)
        except (KeyError, IndexError, TypeError):
            changed = False
        if not changed:
            print('%-48s NOT APPLIED (the file has another layout)' % name)
            continue
        _, bad = run_checks(d)
        caught += bool(bad)
        print('%-48s %s' % (name, 'reported' if bad else 'NOT REPORTED'))
    print('%d of %d changes reported' % (caught, len(MUTATIONS)))
    return caught == len(MUTATIONS)


def main():
    args = sys.argv[1:]
    test = '--self-test' in args
    args = [a for a in args if a != '--self-test']
    if len(args) > 1 or any(a.startswith('-') for a in args):
        sys.exit(__doc__)
    path = args[0] if args else DEFAULT_PATH
    with open(path, encoding='utf8') as f:
        d = json.load(f)
    if test:
        sys.exit(0 if self_test(d) else 1)
    rows, bad = run_checks(d)
    for name, n, nbad in rows:
        print('%-38s %4d comparisons, %d differences' % (name, n, nbad))
    for what, got, want in bad:
        print('DIFF', what, '\n  got ', got, '\n  want', want)
    print('TOTAL %d comparisons, %d differences' % (sum(r[1] for r in rows), len(bad)))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
