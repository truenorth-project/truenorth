# Maintainers

TrueNorth Core has two maintainers. This file lists who holds what, so
nobody has to infer it from commit history.

| GitHub | Role | Responsible for |
|---|---|---|
| [`septentrion-dev`](https://github.com/septentrion-dev) | Lead maintainer | Commits and merges to `master`, tags and signs releases, org administration, security reports |
| [`robert-pathy`](https://github.com/robert-pathy) | Maintainer | Review, merging reviewed pull requests, issue triage, two of the compiled-in seeds ([`doc/public-seed-setup.md`](doc/public-seed-setup.md)) |

## What each role can do

- **Merging.** `master` is protected: a pull request needs an approving
  review from someone other than its author before it is merged. Both
  maintainers can review and merge.
- **Direct commits.** The lead maintainer commits small changes directly to
  `master`: documentation, tests, and fixes that change no behaviour a user
  or another node can see. Anything larger goes in as a pull request that
  the other maintainer reviews: changes to consensus or policy rules, to the
  wallet's handling of keys and funds, to the peer-to-peer protocol, and to
  how releases are built and signed.
- **Releases.** Only the lead maintainer creates release tags and signs
  releases.
- **Consensus changes** follow the process in
  [`doc/consensus-changes.md`](doc/consensus-changes.md), whoever proposes
  them.

## Releases are signed by one key

Every release is signed with the key in
[`contrib/keys/septentrion-dev.asc`](contrib/keys/septentrion-dev.asc),
primary fingerprint

    3F0BAE0458615427B8CA935E3E242DF5E4478AE5

[`SECURITY.md`](SECURITY.md) says how to check it.

Having a second maintainer does not change that. A release, tag or binary
signed with any other key is not a TrueNorth Core release, whoever posts
it. If a second release key is ever added, it will be added to
`contrib/keys/` and announced in the project's channels, in a message
signed with the key above, before anything is signed with it.

## Security reports

Report vulnerabilities as described in [`SECURITY.md`](SECURITY.md). They
go to the lead maintainer only.
