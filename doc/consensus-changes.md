# Consensus changes

How a change to TrueNorth's consensus rules is proposed, reviewed, tested and
activated. It applies to every such change, whoever proposes it, the
maintainer included.

The rules are in the end whatever miners and node operators run, and no
document changes that. This one puts each step where anyone can check it, with
minimum periods that nobody can shorten, so that a change reaches mainnet only
after the people who have to enforce it have seen it, tested it and said so.

## What counts

A consensus change is any change to which blocks or transactions a node
accepts as valid: a script rule, a block rule, proof of work or difficulty,
the subsidy, or the height at which one of them takes effect.

Not covered here:

- Relay and mempool policy, the wallet, RPCs and the peer-to-peer protocol.
  None of them decides validity.
- Checkpoints, which have their own runbook:
  [`checkpoint-process.md`](checkpoint-process.md).
- Fixes for a vulnerability. See [Urgent fixes](#urgent-fixes).

## Soft fork by default

A change is made as a soft fork wherever a soft fork can do the job: it only
tightens the rules, so a node that does not upgrade stays on the chain.

A hard fork follows the same steps. Its design record must also show why no
soft fork does the same thing, and it sets longer periods than the minimums
below, since every node has to upgrade before the height and not only the
miners.

## Activation is by height

A consensus change activates at a fixed block height that ships in a release.
There is no miner signalling. With hashrate concentrated in a few miners,
signalling would measure two or three parties and give each of them a veto.

`getdeploymentinfo` lists a change on every chain where its height is set.

## The steps

| | Step | What exists at the end | Minimum |
|---|---|---|---|
| 1 | Design record | `doc/design/<name>.md` | |
| 2 | Specification | `doc/<name>.md`, with its test list | public for 7 days before step 4 |
| 3 | Implementation | on `master`, set on no network | |
| 4 | Testnet4 | a release that sets the testnet4 height | active for 14 days before step 5 |
| 5 | Mainnet height | a release that sets the mainnet height | 20,160 blocks of notice |
| 6 | Miner confirmation | a public count of enforcing miners | counted 10,080 blocks before the height |
| 7 | Activation | the rule is enforced | |

Mainnet periods are counted in blocks so that anyone can check them from the
chain. At the 120-second target, 5,040 blocks are one week, 10,080 are two
and 20,160 are four.

### 1. Design record

States the problem, the options considered with the cost of each, the one
chosen, and the risks with how the plan handles them. A proposal that is
declined gets its reason in writing, in the issue or discussion that raised
it.

### 2. Specification

States the rules exactly enough for a second implementation, and lists the
tests that must exist before activation. Test vectors are published with it.

For every rule, new or changed, the specification says what a later soft fork
could add on top of it. See the review rule in
[`design/p2qrh-upgrade-path.md`](design/p2qrh-upgrade-path.md#review-rule).

The specification is public for at least 7 days before a release sets a
testnet4 height.

### 3. Implementation

The code is merged to `master` set on no network: behind a script flag and a
per-chain height that is unset everywhere. Regtest sets the height with
`-testactivationheight=<name>@<height>`. With the height unset, the consensus
rules are what they were before the merge, and a test shows it.

Every test the specification lists exists and passes before step 4.

### 4. Testnet4

A release sets the testnet4 height. The rule is active on testnet4 for at
least 14 days before a mainnet height is chosen. In that time each valid form
the specification lists is confirmed in a block, and each invalid form is
submitted and refused.

A change to the rules themselves during this step restarts the 14 days.

### 5. Mainnet height

A signed release sets the mainnet height. The height is at least 20,160
blocks above the mainnet tip on the day the release is published.

The release notes give the height, the estimated date in UTC, and what miners
and node operators have to do. The same goes out on the channels the README
lists.

### 6. Miner confirmation

A pinned thread in the repository's Discussions lists the miners and pools
that say they run the enforcing release. Each gives the addresses or the
coinbase text that identify its blocks, so the count below can be made from
the chain.

With `H` the activation height, the count is made at height `H - 10,080`, over
the 5,040 blocks before it: how many of them were found by miners on the
list. The count is posted in the thread with the heights it covers, and
anyone can repeat it.

The height does not depend on the count. The count is information: it tells
node operators, exchanges and the miners themselves how much of the hashrate
enforces the rule from the height on. A soft fork is safe when more than half
of it does.

If miners on the list found half or fewer of those blocks, the lead
maintainer either moves the height with a release, in which case step 5
applies to the new one, or says in the thread why it stands.

Two limits, stated plainly:

- A confirmation is a statement. Nothing on the chain proves which release
  mined a block.
- Moving a height has a cost. A node that stays on the earlier release
  enforces the rule from the earlier height, and its wallet treats the rule
  as active. For a soft fork that node stays on the chain unless a block
  breaks the rule before the new height; if one does, the node rejects it and
  splits from the nodes not yet enforcing. The release that moves a height
  says so, and the count is made two weeks ahead so that operators have time
  to install it.

### 7. Activation

From the height on, every node running the enforcing release checks the rule.
The height stays in the chain parameters and is not changed once reached.

## Who decides

Anyone can propose a change, in an issue or a discussion.

The lead maintainer decides whether a proposal moves to the next step, and
tags and signs the releases of steps 4 and 5
([`release-process.md`](release-process.md)). Neither the lead maintainer nor
anyone else can skip a step or shorten a minimum.

Where the project has more than one maintainer, the changes of steps 3, 4 and
5 are merged as pull requests approved by a maintainer other than their
author.

A change to this document is made in public like any other. It does not apply
to a consensus change that has already reached step 4.

## If the lead maintainer is unavailable

- A height already in a release stands. Nothing more is needed for it to
  activate.
- No new height is set and none is moved, because only the lead maintainer
  signs releases today. The count of step 6 needs no maintainer: anyone can
  make it from the thread and the chain.
- Changes to consensus rules wait. Other changes do not have to, once a
  second maintainer holds a release key.
- The code is under the MIT license. Anyone can carry it forward.

## Urgent fixes

A vulnerability that puts funds or the chain at risk is handled under
[`SECURITY.md`](../SECURITY.md) and can ship without the steps or the periods
above. The release notes then say which rule changed and why, as soon as that
is safe to disclose.

This exception is for fixes. A new feature never qualifies.

## Changes under this process

| Change | Deployment | Design record | Specification | Implementation | Testnet4 height | Mainnet height |
|---|---|---|---|---|---|---|
| P2QRH v3 | `qrh3` | [`design/p2qrh-upgrade-path.md`](design/p2qrh-upgrade-path.md), 2026-11-24 | [`p2qrh-v3.md`](p2qrh-v3.md), 2026-11-25 | `de0adf5`, `ae86f7a`, `c6cca34` | not set | not set |
