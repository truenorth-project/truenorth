### P2QRH v3 vector check

`verify_p2qrh3_vectors.py` recomputes every value in
`src/test/data/p2qrh3_wallet_vectors.json` and compares it with the file.

It shares no code with this tree. It was written from `doc/p2qrh-v3.md` and
BIP-32, BIP-39, BIP-340, BIP-341, BIP-342, BIP-350 and BIP-380 alone, with the
Python standard library only. A second implementation that agrees with the
file is the whole point, so please keep it that way: do not import from
`test/functional` or `contrib/testgen`, and do not copy code from them.

Run it from the repository root (about five seconds):

    contrib/p2qrh3-check/verify_p2qrh3_vectors.py

or give it another copy of the file:

    contrib/p2qrh3-check/verify_p2qrh3_vectors.py PATH/p2qrh3_wallet_vectors.json

It checks:

- the key hash of BIP-341's point H given in `doc/p2qrh-v3.md`;
- commitments, openings and addresses on all five chains, and that the invalid
  addresses are refused;
- script trees: leaf hashes, roots and control blocks, including an odd leaf
  version;
- the derivation from the recovery words: account keys, chain codes, no-tree
  roots and addresses, also derived again from the account xpub alone;
- descriptors and their checksums;
- both spending sets: shared hashes, signature messages and hashes for every
  hash type, signatures, witnesses, txid and wtxid;
- the invalid spends and upgrade hooks, through a v3 validator written from the
  specification's "Consensus validation" steps: each must fail with the error
  the file names, the first one the specification reaches.

`--self-test` changes one value at a time in a copy of the file (19 changes)
and checks that each change is reported, so that "no difference" is not the
result of an empty comparison.

The exit status is 0 when there is no difference.
