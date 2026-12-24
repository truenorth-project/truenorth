// Copyright (c) 2010 Satoshi Nakamoto
// Copyright (c) 2009-present The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <kernel/chainparams.h>

#include <chainparamsseeds.h>
#include <consensus/amount.h>
#include <consensus/merkle.h>
#include <consensus/params.h>
#include <hash.h>
#include <kernel/messagestartchars.h>
#include <logging.h>
#include <primitives/block.h>
#include <primitives/transaction.h>
#include <script/interpreter.h>
#include <script/script.h>
#include <truenorth/genesis_spec.h>
#include <uint256.h>
#include <util/chaintype.h>
#include <util/strencodings.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <type_traits>

using namespace util::hex_literals;

// Workaround MSVC bug triggering C7595 when calling consteval constructors in
// initializer lists.
// https://developercommunity.visualstudio.com/t/Bogus-C7595-error-on-valid-C20-code/10906093
#if defined(_MSC_VER)
auto consteval_ctor(auto&& input) { return input; }
#else
#define consteval_ctor(input) (input)
#endif

static CBlock CreateGenesisBlock(const char* pszTimestamp, const CScript& genesisOutputScript, uint32_t nTime, uint32_t nNonce, uint32_t nBits, int32_t nVersion, const CAmount& genesisReward)
{
    CMutableTransaction txNew;
    txNew.version = 1;
    txNew.vin.resize(1);
    txNew.vout.resize(1);
    txNew.vin[0].scriptSig = CScript() << 486604799 << CScriptNum(4) << std::vector<unsigned char>((const unsigned char*)pszTimestamp, (const unsigned char*)pszTimestamp + strlen(pszTimestamp));
    txNew.vout[0].nValue = genesisReward;
    txNew.vout[0].scriptPubKey = genesisOutputScript;

    CBlock genesis;
    genesis.nTime    = nTime;
    genesis.nBits    = nBits;
    genesis.nNonce   = nNonce;
    genesis.nVersion = nVersion;
    genesis.vtx.push_back(MakeTransactionRef(std::move(txNew)));
    genesis.hashPrevBlock.SetNull();
    genesis.hashMerkleRoot = BlockMerkleRoot(genesis);
    return genesis;
}

/**
 * Build the genesis block. Note that the output of its generation
 * transaction cannot be spent since it did not originally exist in the
 * database.
 *
 * CBlock(hash=000000000019d6, ver=1, hashPrevBlock=00000000000000, hashMerkleRoot=4a5e1e, nTime=1231006505, nBits=1d00ffff, nNonce=2083236893, vtx=1)
 *   CTransaction(hash=4a5e1e, ver=1, vin.size=1, vout.size=1, nLockTime=0)
 *     CTxIn(COutPoint(000000, -1), coinbase 04ffff001d0104455468652054696d65732030332f4a616e2f32303039204368616e63656c6c6f72206f6e206272696e6b206f66207365636f6e64206261696c6f757420666f722062616e6b73)
 *     CTxOut(nValue=50.00000000, scriptPubKey=0x5F1DF16B2B704C8A578D0B)
 *   vMerkleTree: 4a5e1e
 */
static CBlock CreateGenesisBlock(const char* pszTimestamp, uint32_t nTime, uint32_t nNonce, uint32_t nBits, int32_t nVersion, const CAmount& genesisReward)
{
    // pszTimestamp + OP_RETURN coinbase: the source of truth for the strings is
    // `src/truenorth/genesis_spec.h`, which keeps mainnet's separate from the
    // test chains' so a ceremony edit cannot move a test chain's genesis. The
    // mine-genesis tool includes that same header, so the runtime
    // CreateGenesisBlock and the tool cannot diverge.
    const CScript genesisOutputScript = CScript() << OP_RETURN;
    return CreateGenesisBlock(pszTimestamp, genesisOutputScript, nTime, nNonce, nBits, nVersion, genesisReward);
}

/**
 * Main network on which people trade goods and services.
 */
class CMainParams : public CChainParams {
public:
    CMainParams() {
        m_chain_type = ChainType::MAIN;
        consensus.signet_blocks = false;
        consensus.signet_challenge.clear();
        consensus.nSubsidyHalvingInterval = 1051200;
        // TrueNorth mainnet activates all BIPs from genesis. The inherited
        // Bitcoin mainnet heights (BIP34=227931 through Segwit=481824) and the
        // script_flag_exceptions for two specific historical Bitcoin block
        // hashes don't apply to a freshly-mined TrueNorth chain. Same fix
        // shape as testnet3.
        consensus.BIP34Height = 1;
        consensus.BIP34Hash = uint256{};
        consensus.BIP65Height = 1;
        consensus.BIP66Height = 1;
        consensus.CSVHeight = 1;
        consensus.SegwitHeight = 1;
        consensus.QRH3Height = std::numeric_limits<int>::max(); // P2QRH v3: not scheduled
        consensus.MinBIP9WarningHeight = 0;
        // Difficulty floor. NOT Bitcoin's value: Bitcoin's mainnet powLimit
        // (00000000ffff...) assumes SHA256 ASICs and demands ~4.3e9 hashes per
        // block. RandomX on CPUs cannot reach that at launch scale -- at the
        // ~2 kH/s a small CPU network actually produces, that floor is ~23 days
        // per block, and LWMA cannot correct it because powLimit is the easiest
        // target permitted. The chain would stall at genesis.
        //
        // 0000ffff... (~2^240, nBits 0x1f00ffff, 65536 hashes/block) is a floor
        // that only binds when the network is nearly dead: 500 H/s gives ~131s
        // blocks, 100 H/s gives ~655s. In normal operation LWMA settles well
        // above it, so it costs nothing. The launch difficulty is set by the
        // genesis nBits below, not by this.
        consensus.powLimit = uint256{"0000ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"};
        consensus.nPowTargetTimespan = 90 * 120; // 90-block LWMA window (informational; LWMA retargets per block)
        consensus.nPowTargetSpacing = 120; // 2 minutes
        consensus.fPowAllowMinDifficultyBlocks = false;
        consensus.enforce_BIP94 = false;
        consensus.fPowNoRetargeting = false;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].bit = 28;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nStartTime = Consensus::BIP9Deployment::NEVER_ACTIVE;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].min_activation_height = 0; // No activation delay
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].threshold = 1815; // 90%
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].period = 2016;

        // Deployment of Taproot (BIPs 340-342). ALWAYS_ACTIVE for TrueNorth
        // mainnet -- the chain starts fresh post-Taproot-era so there's no
        // signalling phase to run. Inheriting Bitcoin's 2021 start/timeout
        // dates would mean BIP9 fails for our chain (timeout in the past,
        // no blocks signal) and Taproot would never activate; we want it
        // live from height 0.
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].bit = 2;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].nStartTime = Consensus::BIP9Deployment::ALWAYS_ACTIVE;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].min_activation_height = 0;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].threshold = 1815; // 90%
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].period = 2016;

        // Mainnet defence-in-depth values (nMinimumChainWork,
        // defaultAssumeValid, m_checkpoint_data) are assigned below,
        // after the genesis block is created and its hash is known.
        // Post-launch releases update the first two to a recent
        // checkpoint's chain work + hash per doc/checkpoint-process.md.

        /**
         * The message start string is designed to be unlikely to occur in normal data.
         * The characters are rarely used upper ASCII, not valid as UTF-8, and produce
         * a large 32-bit integer with any alignment.
         */
        // TrueNorth mainnet network magic (rarely used upper ASCII, not valid UTF-8).
        pchMessageStart[0] = 0xfa;
        pchMessageStart[1] = 0xc4;
        pchMessageStart[2] = 0xb8;
        pchMessageStart[3] = 0xd2;
        nDefaultPort = 9555;
        nPruneAfterHeight = 100000;
        // Mainnet was just genesis-mined; no realistic disk planning numbers
        // yet. Bump these as the chain grows.
        m_assumed_blockchain_size = 1;
        m_assumed_chain_state_size = 1;

        // nTime == consensus.nLaunchTime (1791763200 = 2026-10-12 00:00:00 UTC),
        // as the runbook requires. nBits is the launch difficulty rather than
        // powLimit so the chain does not open with a burst of near-free blocks
        // before LWMA has a window.
        //
        // Genesis was mined at the launch ceremony on 2026-10-05. The coinbase
        // message is a Government of Canada news release of that date, held in
        // GENESIS_TIMESTAMP_MSG_MAIN (src/truenorth/genesis_spec.h). That
        // message fixes the merkle root and hence the block hash, so neither it
        // nor nTime changes again.
        //
        // Do not edit GENESIS_TIMESTAMP_MSG_TEST to match: it is shared by
        // testnet3, testnet4, signet and regtest, and changing it breaks all
        // four genesis asserts at once.
        //
        // The message is 84 bytes, giving a 92-byte coinbase scriptSig against
        // the consensus ceiling of 100 (src/consensus/tx_check.cpp,
        // bad-cb-length). The scriptSig is not just the message: a 5-byte push
        // of 486604799, a 1-byte OP_4, then the message's push prefix. So the
        // message ceiling is 92 bytes, not 100 -- a 95-byte first attempt mined
        // a genesis the daemon then refused to load. truenorth-mine-genesis now
        // checks this before mining.
        //
        // Expected work at 0x1e1179ec is ~960k hashes; this nonce took 741580
        // attempts, and the placeholder draws before it took 466603 and 61124.
        // It is a geometric draw -- do not plan around a lucky run. The mining
        // tool returns the lowest winning nonce, so the value below reproduces
        // at any thread count.
        genesis = CreateGenesisBlock(truenorth::GENESIS_TIMESTAMP_MSG_MAIN, 1791763200, 741213, 0x1e1179ec, 1, 512 * COIN);
        consensus.hashGenesisBlock = genesis.GetHash();
        assert(consensus.hashGenesisBlock == uint256{"470c8b8ae824c06575cfae0851282c495b861829211194842590dc6a2c829981"});
        assert(genesis.hashMerkleRoot == uint256{"2e4de71a24b24ac64cea9bbc52cb6a588c9a0bb53b6745a603240fd9efc6b289"});

        // Minimum chain work and assumeValid track the most recent
        // checkpoint in m_checkpoint_data below. Update all three
        // together per doc/checkpoint-process.md.
        consensus.nMinimumChainWork = uint256{"000000000000000000000000000000000000000000000000000001eae120efcf"}; // block 35000
        consensus.defaultAssumeValid = uint256{"a51bece82b479f2ded13993d08d0273fde570bf40878295fd755c71e35f4bfa5"}; // block 35000
        // Reorg-depth cap: reject any reorg deeper than 72 blocks
        // (~2h 24min at 2-minute block time). Defence-in-depth
        // between checkpoints. See src/consensus/params.h.
        consensus.max_reorg_depth = 72;
        // Mainnet launch time: 2026-10-12 00:00:00 UTC, equal to the
        // genesis nTime. Blocks with nTime < this are rejected. See
        // src/consensus/params.h and
        // src/validation.cpp::ContextualCheckBlockHeader.
        //
        // Verify with: date -u -d @1791763200
        consensus.nLaunchTime = 1791763200;
        m_checkpoint_data = {
            /* .mapCheckpoints = */ {
                {0, consensus.hashGenesisBlock},
                {5000, uint256{"fe463395b07f86911618c7433966a76f63991dc12e5f72ca361eb3637bdb1815"}},
                {10000, uint256{"977134e7389adb12a64894ecad657c5ed35b5afb3b7a433e7f22a01af9a0e991"}},
                {15000, uint256{"9d4a1eccf44f0d32dbc93c84c9cf5b437993cb969a2a0d55154a2ab3503c4506"}},
                {20000, uint256{"e889ca9299bf4409fdbb5ad0590401be374da9c3dc63cd6ecd9decb7b1411993"}},
                {25000, uint256{"ca80003d688a166d331b9f838cf75fd8fac419a4ab8dd899c34ca99e27b5ae4c"}},
                {30000, uint256{"dfa968e382abbff79b402e1581e2eee7aa658030b3b490e66fc18c51e38d01cc"}},
                {35000, uint256{"a51bece82b479f2ded13993d08d0273fde570bf40878295fd755c71e35f4bfa5"}},
            },
        };

        // Note that of those which support the service bits prefix, most only support a subset of
        // possible options.
        // This is fine at runtime as we'll fall back to using them as an addrfetch if they don't support the
        // service bits we want, but we should get them updated to support all service bits wanted by any
        // release ASAP to avoid it where possible.
        // TrueNorth: no DNS seeds yet -- to be added once seed nodes are deployed.

        // TrueNorth address prefixes -- deliberately distinct from Bitcoin's
        // to prevent cross-chain address confusion and wallet-restore mistakes.
        //   P2PKH version byte 53 -> legacy addresses start with 'N'.
        //     (52 would give 'M' or 'N' depending on the hash; 53 is the
        //     only byte whose full 25-byte range encodes to 'N'.)
        //   P2SH  version byte 65 -> P2SH addresses start with 'T'.
        //   SECRET_KEY 180 -> compressed WIF keys start with 'T'. (Originally
        //     PUBKEY_ADDRESS + 128 when P2PKH was 52; left at 180 since 181
        //     encodes identically.)
        //   BIP32 extended keys encode as "Tpub..." / "Tprv..." (visible
        //   4-char prefix in base58), verified consistent across random
        //   payloads via contrib/seeds-style precomputation.
        base58Prefixes[PUBKEY_ADDRESS] = std::vector<unsigned char>(1, 53);
        base58Prefixes[SCRIPT_ADDRESS] = std::vector<unsigned char>(1, 65);
        base58Prefixes[SECRET_KEY] =     std::vector<unsigned char>(1, 180);
        base58Prefixes[EXT_PUBLIC_KEY] = {0x7E, 0x5D, 0x5A, 0x83};
        base58Prefixes[EXT_SECRET_KEY] = {0x7E, 0x5C, 0x65, 0x44};

        bech32_hrp = "north";

        // Compiled-in bootstrap of last resort, generated from
        // contrib/seeds/nodes_main.txt by contrib/seeds/generate-seeds.py.
        // Without this assignment the generated array is dead code and a
        // fresh node with no -addnode and no DNS seed cannot find the
        // network at all.
        vFixedSeeds = std::vector<uint8_t>(std::begin(chainparams_seed_main), std::end(chainparams_seed_main));

        vSeeds.clear();
        // DNS seeds resolve at runtime and degrade gracefully when a host is
        // down, whereas a stale fixed seed ships until the next tag. The
        // client queries x9.<name> (SeedsServiceFlags), so an operator's
        // record must cover that label as well as the bare name.
        // seed.tor.tncoin.xyz is a wildcard record for its operator's
        // mainnet node, not a crawler, so it returns that one address.
        vSeeds.emplace_back("seed.tor.tncoin.xyz.");

        fDefaultConsistencyChecks = false;
        m_is_mockable_chain = false;

        // No UTXO snapshots until the chain has accumulated history.
        // The Bitcoin-mainnet snapshot hashes at heights 840k/880k/910k
        // were inherited; they don't apply to our chain and shouldn't ship.
        m_assumeutxo_data = {};

        // Used to estimate sync progress (verificationprogress, the GUI's
        // progress bar). Refresh every release; see doc/release-process.md.
        chainTxData = ChainTxData{
            // Data from RPC: getchaintxstats 21600 4593780096254263023744661d14abf29bc938125f181378e0c915680e360879
            .nTime = 1796096759,
            .tx_count = 44018,
            .dTxRate = 0.01068818094055992,
        };
    }
};

/**
 * Testnet (v3): public test network which is reset from time to time.
 */
class CTestNetParams : public CChainParams {
public:
    CTestNetParams() {
        m_chain_type = ChainType::TESTNET;
        consensus.signet_blocks = false;
        consensus.signet_challenge.clear();
        consensus.nSubsidyHalvingInterval = 1051200;
        // TrueNorth testnet3 activates all BIPs from genesis. The inherited
        // Bitcoin testnet3 heights (BIP34=21111, BIP65=581885, BIP66=330776,
        // CSV=770112, Segwit=834624) referred to a chain that started in 2011
        // and reached those heights organically. On a freshly-mined TrueNorth
        // testnet that won't approach those heights for years, the same values
        // would leave segwit deactive at block 1, causing CheckWitnessMalleation
        // to reject any block containing a witness commitment. The inherited
        // script_flag_exceptions for one specific historical Bitcoin testnet
        // block hash also gets dropped here -- not relevant on TrueNorth.
        consensus.BIP34Height = 1;
        consensus.BIP34Hash = uint256{};
        consensus.BIP65Height = 1;
        consensus.BIP66Height = 1;
        consensus.CSVHeight = 1;
        consensus.SegwitHeight = 1;
        consensus.QRH3Height = std::numeric_limits<int>::max(); // P2QRH v3: not scheduled
        consensus.MinBIP9WarningHeight = 0;
        // TrueNorth testnet3 powLimit -- permissive (regtest-style) so a
        // single CPU miner can keep the chain alive even at low hashrate.
        // LWMA still drives practical difficulty up if hashrate is higher;
        // this is just the floor.
        consensus.powLimit = uint256{"7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"};
        consensus.nPowTargetTimespan = 90 * 120; // 90-block LWMA window (informational; LWMA retargets per block)
        consensus.nPowTargetSpacing = 120; // 2 minutes
        // Off, as on mainnet and testnet4. Under LWMA a powLimit block dominates
        // the 90-block average for its whole residency; see doc/testnet4-reset.md.
        consensus.fPowAllowMinDifficultyBlocks = false;
        consensus.enforce_BIP94 = false;
        consensus.fPowNoRetargeting = false;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].bit = 28;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nStartTime = Consensus::BIP9Deployment::NEVER_ACTIVE;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].min_activation_height = 0; // No activation delay
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].threshold = 1512; // 75%
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].period = 2016;

        // Deployment of Taproot (BIPs 340-342)
        // Same ALWAYS_ACTIVE fix as mainnet -- the inherited 2021 dates
        // would leave Taproot in BIP9 FAILED state on a fresh chain.
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].bit = 2;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].nStartTime = Consensus::BIP9Deployment::ALWAYS_ACTIVE;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].min_activation_height = 0;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].threshold = 1512; // 75%
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].period = 2016;

        // TrueNorth testnet3 has no historical chain yet; no minimum
        // chainwork / assume-valid until the chain has accumulated meaningful
        // history.
        consensus.nMinimumChainWork = uint256{};
        consensus.defaultAssumeValid = uint256{};
        consensus.max_reorg_depth = 72;
        consensus.nLaunchTime = 0; // testnet: rule not enforced

        // TrueNorth testnet3 network magic. Pattern: mainnet (fa c4 b8 d2)
        // + last byte incremented per chain. None collides with Bitcoin's
        // testnet magics (0b 11 09 07 / 1c 16 3f 28).
        pchMessageStart[0] = 0xfa;
        pchMessageStart[1] = 0xc4;
        pchMessageStart[2] = 0xb8;
        pchMessageStart[3] = 0xd3;
        nDefaultPort = 19555; // mainnet 9555 + 10000
        nPruneAfterHeight = 1000;
        m_assumed_blockchain_size = 1;
        m_assumed_chain_state_size = 1;

        // testnet3 genesis placeholder. Re-mined at launch with the real
        // pszTimestamp and launch-day nTime.
        genesis = CreateGenesisBlock(truenorth::GENESIS_TIMESTAMP_MSG_TEST, 1748000010, 1, 0x207fffff, 1, 512 * COIN);
        consensus.hashGenesisBlock = genesis.GetHash();
        assert(consensus.hashGenesisBlock == uint256{"11f93a5dbb90014c9c1eda190e7bb1a6587f7938fb8be98fd9d780c3f0068052"});
        assert(genesis.hashMerkleRoot == uint256{"bedb5be1cd03ead77e25a27dbf4ffbd4fe8496f085cf42e4d1ce935b153dc565"});

        vFixedSeeds.clear();
        vSeeds.clear();
        // testnet3 DNS seed. The real domain gets resolved by a DNS
        // seeder process pointing at currently-online peers. Until that
        // seeder is deployed, nodes bootstrap via -addnode= on first run.
        // vSeeds.emplace_back("seed.testnet.truenorth.example.");

        // Base58 prefixes distinct from both Bitcoin (testnet 111/196/239)
        // and TrueNorth mainnet (52/5/180). What matters is that nothing
        // collides; the specific values here are arbitrary.
        base58Prefixes[PUBKEY_ADDRESS] = std::vector<unsigned char>(1, 125);
        base58Prefixes[SCRIPT_ADDRESS] = std::vector<unsigned char>(1, 16);
        base58Prefixes[SECRET_KEY] =     std::vector<unsigned char>(1, 253);
        // BIP32 extended-key prefixes -- shifted last byte from Bitcoin
        // testnet's tprv/tpub family so cross-chain mistakes can't ever
        // silently decode.
        base58Prefixes[EXT_PUBLIC_KEY] = {0x04, 0x35, 0x87, 0xCE};
        base58Prefixes[EXT_SECRET_KEY] = {0x04, 0x35, 0x83, 0x93};

        // Addresses look like tnorth1q... (segwit) / tnorthN... (legacy).
        bech32_hrp = "tnorth";

        // No hardcoded fixed-seed IP list. Once we have testnet seed nodes
        // deployed, regenerate src/chainparamsseeds.h and wire a testnet
        // array in here (see contrib/seeds/generate-seeds.py).
        // (The .clear() above leaves vFixedSeeds empty.)

        fDefaultConsistencyChecks = false;
        m_is_mockable_chain = false;

        // No UTXO snapshot for a fresh chain.
        m_assumeutxo_data = {};

        // No accumulated tx data yet; dTxRate=0 means "no data" to fee
        // estimation. Refresh once the chain has accumulated history.
        chainTxData = ChainTxData{
            .nTime    = 0,
            .tx_count = 0,
            .dTxRate  = 0.0,
        };
    }
};

/**
 * Testnet (v4): public test network which is reset from time to time.
 */
class CTestNet4Params : public CChainParams {
public:
    CTestNet4Params() {
        m_chain_type = ChainType::TESTNET4;
        consensus.signet_blocks = false;
        consensus.signet_challenge.clear();
        consensus.nSubsidyHalvingInterval = 1051200;
        consensus.BIP34Height = 1;
        consensus.BIP34Hash = uint256{};
        consensus.BIP65Height = 1;
        consensus.BIP66Height = 1;
        consensus.CSVHeight = 1;
        consensus.SegwitHeight = 1;
        consensus.QRH3Height = std::numeric_limits<int>::max(); // P2QRH v3: not scheduled
        consensus.MinBIP9WarningHeight = 0;
        // testnet4 powLimit -- same permissive floor as testnet3 for the same
        // reason (no realistic hashrate floor yet).
        consensus.powLimit = uint256{"7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"};
        consensus.nPowTargetTimespan = 90 * 120; // 90-block LWMA window (informational; LWMA retargets per block)
        consensus.nPowTargetSpacing = 120; // 2 minutes
        // Off as of the 2026-09-23 reset. The rule exists for Bitcoin's
        // 2016-block retarget, where a departing miner can strand the chain for
        // weeks. LWMA retargets every block, so the stall it guards against is
        // short (a 10x hashrate loss recovers in ~39 blocks), while a powLimit
        // block sits in the 90-block average and dominates it -- one late block
        // inflated the target ~607000x in simulation, with 89 of the next 90
        // blocks solving in under ten seconds. See doc/testnet4-reset.md.
        consensus.fPowAllowMinDifficultyBlocks = false;
        consensus.enforce_BIP94 = true;
        consensus.fPowNoRetargeting = false;

        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].bit = 28;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nStartTime = Consensus::BIP9Deployment::NEVER_ACTIVE;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].min_activation_height = 0; // No activation delay
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].threshold = 1512; // 75%
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].period = 2016;

        // Deployment of Taproot (BIPs 340-342)
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].bit = 2;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].nStartTime = Consensus::BIP9Deployment::ALWAYS_ACTIVE;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].min_activation_height = 0; // No activation delay
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].threshold = 1512; // 75%
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].period = 2016;

        // No historical chain yet; cleared until we have meaningful work.
        consensus.nMinimumChainWork = uint256{};
        consensus.defaultAssumeValid = uint256{};
        consensus.max_reorg_depth = 72;
        consensus.nLaunchTime = 0; // testnet4: rule not enforced

        // TrueNorth testnet4 magic. Bumped from 0xd4 to 0xd5 at the 2026-09-23
        // reset so nodes on the abandoned chain cannot handshake with nodes on
        // the new one and then disagree about genesis -- they simply do not
        // connect, which is far easier to diagnose.
        pchMessageStart[0] = 0xfa;
        pchMessageStart[1] = 0xc4;
        pchMessageStart[2] = 0xb8;
        pchMessageStart[3] = 0xd5;
        nDefaultPort = 49555; // mainnet 9555 + 40000
        nPruneAfterHeight = 1000;
        m_assumed_blockchain_size = 1;
        m_assumed_chain_state_size = 1;

        // TrueNorth testnet4 genesis, re-mined for the 2026-09-23 chain reset.
        // This is the live public test chain, not a placeholder. Its coinbase
        // message comes from GENESIS_TIMESTAMP_MSG_TEST, which testnet3, signet
        // and regtest also use -- editing that constant invalidates this genesis
        // and theirs, so it must not be touched at the mainnet ceremony.
        genesis = CreateGenesisBlock(truenorth::GENESIS_TIMESTAMP_MSG_TEST, 1790186400, 2, 0x207fffff, 1, 512 * COIN);
        consensus.hashGenesisBlock = genesis.GetHash();
        assert(consensus.hashGenesisBlock == uint256{"ab30dfbf9dd9e1ecca22d845bcd5df40feb2d03547906cd039b412dd55d12750"});
        assert(genesis.hashMerkleRoot == uint256{"bedb5be1cd03ead77e25a27dbf4ffbd4fe8496f085cf42e4d1ce935b153dc565"});

        vFixedSeeds = std::vector<uint8_t>(std::begin(chainparams_seed_testnet4), std::end(chainparams_seed_testnet4));
        vSeeds.clear();
        // No DNS seeds for testnet4 yet. Bootstrap uses the compiled-in
        // fallback list of currently-known operator seeds; see
        // contrib/seeds/nodes_testnet4.txt and the "Known operator seeds"
        // section of doc/public-seed-setup.md.

        // Distinct base58 / bech32 from Bitcoin testnet AND from our own
        // testnet3 -- different testnets should be visually-distinguishable
        // at the address layer to prevent accidental cross-chain sends.
        base58Prefixes[PUBKEY_ADDRESS] = std::vector<unsigned char>(1, 126);
        base58Prefixes[SCRIPT_ADDRESS] = std::vector<unsigned char>(1, 17);
        base58Prefixes[SECRET_KEY] =     std::vector<unsigned char>(1, 254);
        base58Prefixes[EXT_PUBLIC_KEY] = {0x04, 0x35, 0x87, 0xCD};
        base58Prefixes[EXT_SECRET_KEY] = {0x04, 0x35, 0x83, 0x92};

        // Addresses look like tnorth41q... -- distinct from testnet3's
        // tnorth1q... so cross-testnet sends fail at the encoding layer.
        bech32_hrp = "tnorth4";

        // No hardcoded fixed-seed IP list (would be Bitcoin's testnet4
        // peers).

        fDefaultConsistencyChecks = false;
        m_is_mockable_chain = false;

        m_assumeutxo_data = {};

        // Used to estimate sync progress. Refresh every release; see
        // doc/release-process.md.
        chainTxData = ChainTxData{
            // Data from RPC: getchaintxstats 21600 63290d7ffe3285d2f924e3b155330356a67535976b5f3cc6b9a0dcc3176070ad
            .nTime = 1796096961,
            .tx_count = 49140,
            .dTxRate = 0.00821358278372874,
        };
    }
};

/**
 * Signet: test network with an additional consensus parameter (see BIP325).
 */
class SigNetParams : public CChainParams {
public:
    explicit SigNetParams(const SigNetOptions& options)
    {
        std::vector<uint8_t> bin;
        vFixedSeeds.clear();
        vSeeds.clear();

        if (!options.challenge) {
            // TrueNorth signet placeholder challenge -- a single OP_RETURN
            // byte. Renders blocks unvalidatable by design (no real signet
            // operator key set yet), AND derives TrueNorth-distinct magic
            // bytes via BIP325 so we don't accidentally peer with Bitcoin
            // signet over the wire. To stand up a real TrueNorth signet,
            // pass -signetchallenge=<real challenge script> when starting
            // bitcoind.
            bin = "6a"_hex_v_u8;
            // TrueNorth: do NOT load Bitcoin's signet IP seeds or DNS
            // seeds here. The inherited defaults would route a user
            // running -signet on our binary to Bitcoin signet peers --
            // same default challenge means same magic bytes, so a
            // cross-chain connection would actually succeed. Cleared.
            //
            // TrueNorth signet has no public default seeds yet. Pass
            // -signetchallenge=<challenge> + -addnode=<peer> explicitly
            // to use signet; otherwise the chain is unreachable by
            // design.
            consensus.nMinimumChainWork = uint256{};
            consensus.defaultAssumeValid = uint256{};
            consensus.max_reorg_depth = 72;
            consensus.nLaunchTime = 0; // signet: rule not enforced
            m_assumed_blockchain_size = 0;
            m_assumed_chain_state_size = 0;
            chainTxData = ChainTxData{
                .nTime    = 0,
                .tx_count = 0,
                .dTxRate  = 0.0,
            };
        } else {
            bin = *options.challenge;
            consensus.nMinimumChainWork = uint256{};
            consensus.defaultAssumeValid = uint256{};
            consensus.max_reorg_depth = 72;
            consensus.nLaunchTime = 0; // signet: rule not enforced
            m_assumed_blockchain_size = 0;
            m_assumed_chain_state_size = 0;
            chainTxData = ChainTxData{
                0,
                0,
                0,
            };
            LogInfo("Signet with challenge %s", HexStr(bin));
        }

        if (options.seeds) {
            vSeeds = *options.seeds;
        }

        m_chain_type = ChainType::SIGNET;
        consensus.signet_blocks = true;
        consensus.signet_challenge.assign(bin.begin(), bin.end());
        consensus.nSubsidyHalvingInterval = 1051200;
        consensus.BIP34Height = 1;
        consensus.BIP34Hash = uint256{};
        consensus.BIP65Height = 1;
        consensus.BIP66Height = 1;
        consensus.CSVHeight = 1;
        consensus.SegwitHeight = 1;
        consensus.QRH3Height = std::numeric_limits<int>::max(); // P2QRH v3: not scheduled
        consensus.nPowTargetTimespan = 90 * 120; // 90-block LWMA window (informational; LWMA retargets per block)
        consensus.nPowTargetSpacing = 120; // 2 minutes
        consensus.fPowAllowMinDifficultyBlocks = false;
        consensus.enforce_BIP94 = false;
        consensus.fPowNoRetargeting = false;
        consensus.MinBIP9WarningHeight = 0;
        // Permissive powLimit (regtest-style) for the same reason as
        // testnet3/4 -- a fresh chain has no realistic hashrate floor.
        // LWMA still drives practical difficulty; this is just the bound.
        // The Bitcoin signet value of 00000377ae... + our trivial-target
        // genesis would mismatch and reject the chain on boot.
        consensus.powLimit = uint256{"7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"};
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].bit = 28;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nStartTime = Consensus::BIP9Deployment::NEVER_ACTIVE;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].min_activation_height = 0; // No activation delay
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].threshold = 1815; // 90%
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].period = 2016;

        // Activation of Taproot (BIPs 340-342)
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].bit = 2;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].nStartTime = Consensus::BIP9Deployment::ALWAYS_ACTIVE;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].min_activation_height = 0; // No activation delay
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].threshold = 1815; // 90%
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].period = 2016;

        // message start is defined as the first 4 bytes of the sha256d of the block script
        HashWriter h{};
        h << consensus.signet_challenge;
        uint256 hash = h.GetHash();
        std::copy_n(hash.begin(), 4, pchMessageStart.begin());

        // TrueNorth signet default P2P port. Distinct from Bitcoin's
        // signet 38333 so a -signet node with an incorrectly-configured
        // -addnode can't accidentally land on the wrong network.
        nDefaultPort = 39555; // mainnet 9555 + 30000
        nPruneAfterHeight = 1000;

        // TrueNorth signet genesis -- mined under RandomNorth.
        genesis = CreateGenesisBlock(truenorth::GENESIS_TIMESTAMP_MSG_TEST, 1748000030, 0, 0x207fffff, 1, 512 * COIN);
        consensus.hashGenesisBlock = genesis.GetHash();
        assert(consensus.hashGenesisBlock == uint256{"bf936c69831c079eeef29f3da092f96d6b1088dc530e46317a2b722c543fafff"});
        assert(genesis.hashMerkleRoot == uint256{"bedb5be1cd03ead77e25a27dbf4ffbd4fe8496f085cf42e4d1ce935b153dc565"});

        // No UTXO snapshot available -- the Bitcoin-signet snapshot
        // entry that was here doesn't apply.
        m_assumeutxo_data = {};

        // TrueNorth-distinct base58 + bech32; same shape as testnet3/4 but
        // shifted further so cross-chain decodes can't silently succeed.
        base58Prefixes[PUBKEY_ADDRESS] = std::vector<unsigned char>(1, 127);
        base58Prefixes[SCRIPT_ADDRESS] = std::vector<unsigned char>(1, 18);
        base58Prefixes[SECRET_KEY] =     std::vector<unsigned char>(1, 255);
        base58Prefixes[EXT_PUBLIC_KEY] = {0x04, 0x35, 0x87, 0xCC};
        base58Prefixes[EXT_SECRET_KEY] = {0x04, 0x35, 0x83, 0x91};

        // Addresses look like snorth1q... -- distinct from testnet3's
        // tnorth1q... and testnet4's tnorth41q... so cross-chain sends
        // fail at the encoding layer.
        bech32_hrp = "snorth";

        fDefaultConsistencyChecks = false;
        m_is_mockable_chain = false;
    }
};

/**
 * Regression test: intended for private networks only. Has minimal difficulty to ensure that
 * blocks can be found instantly.
 */
class CRegTestParams : public CChainParams
{
public:
    explicit CRegTestParams(const RegTestOptions& opts)
    {
        m_chain_type = ChainType::REGTEST;
        consensus.signet_blocks = false;
        consensus.signet_challenge.clear();
        consensus.nSubsidyHalvingInterval = 150;
        consensus.BIP34Height = 1; // Always active unless overridden
        consensus.BIP34Hash = uint256();
        consensus.BIP65Height = 1;  // Always active unless overridden
        consensus.BIP66Height = 1;  // Always active unless overridden
        consensus.CSVHeight = 1;    // Always active unless overridden
        consensus.SegwitHeight = 0; // Always active unless overridden
        consensus.QRH3Height = std::numeric_limits<int>::max(); // Never, unless set by -testactivationheight=qrh3@<height>
        consensus.MinBIP9WarningHeight = 0;
        consensus.powLimit = uint256{"7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"};
        consensus.nPowTargetTimespan = 24 * 60 * 60; // one day
        consensus.nPowTargetSpacing = 120; // 2 minutes
        consensus.fPowAllowMinDifficultyBlocks = true;
        consensus.enforce_BIP94 = opts.enforce_bip94;
        consensus.fPowNoRetargeting = true;

        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].bit = 28;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nStartTime = 0;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].min_activation_height = 0; // No activation delay
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].threshold = 108; // 75%
        consensus.vDeployments[Consensus::DEPLOYMENT_TESTDUMMY].period = 144; // Faster than normal for regtest (144 instead of 2016)

        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].bit = 2;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].nStartTime = Consensus::BIP9Deployment::ALWAYS_ACTIVE;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].nTimeout = Consensus::BIP9Deployment::NO_TIMEOUT;
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].min_activation_height = 0; // No activation delay
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].threshold = 108; // 75%
        consensus.vDeployments[Consensus::DEPLOYMENT_TAPROOT].period = 144;

        consensus.nMinimumChainWork = uint256{};
        consensus.defaultAssumeValid = uint256{};
        // Regtest: no reorg cap so regression scripts can force
        // arbitrary-depth reorgs during testing. See
        // consensus/params.h::max_reorg_depth.
        consensus.max_reorg_depth = 0;
        // Regtest leaves the launch-time rule off by default, as the other
        // test chains do, but allows -testlaunchtime so the mainnet rule can
        // actually be exercised. See ContextualCheckBlockHeader().
        consensus.nLaunchTime = opts.launchtime;
        // Ten hours of work-equivalent time -- about 300 blocks at the 120s
        // target -- instead of the two weeks the real chains use. Two weeks is
        // 10,080 blocks here, and mining that many RandomX blocks in a test
        // takes over half an hour. The window still has to sit above the ~98
        // blocks feature_assumevalid buries its bad block under for the
        // negative case, and below the chain it builds for the positive one.
        consensus.assumevalid_bury_time = 60 * 60 * 10;

        pchMessageStart[0] = 0xfa;
        pchMessageStart[1] = 0xbf;
        pchMessageStart[2] = 0xb5;
        pchMessageStart[3] = 0xda;
        nDefaultPort = 18444;
        nPruneAfterHeight = opts.fastprune ? 100 : 1000;
        m_assumed_blockchain_size = 0;
        m_assumed_chain_state_size = 0;

        for (const auto& [dep, height] : opts.activation_heights) {
            switch (dep) {
            case Consensus::BuriedDeployment::DEPLOYMENT_SEGWIT:
                consensus.SegwitHeight = int{height};
                break;
            case Consensus::BuriedDeployment::DEPLOYMENT_HEIGHTINCB:
                consensus.BIP34Height = int{height};
                break;
            case Consensus::BuriedDeployment::DEPLOYMENT_DERSIG:
                consensus.BIP66Height = int{height};
                break;
            case Consensus::BuriedDeployment::DEPLOYMENT_CLTV:
                consensus.BIP65Height = int{height};
                break;
            case Consensus::BuriedDeployment::DEPLOYMENT_CSV:
                consensus.CSVHeight = int{height};
                break;
            case Consensus::BuriedDeployment::DEPLOYMENT_QRH3:
                consensus.QRH3Height = int{height};
                break;
            }
        }

        for (const auto& [deployment_pos, version_bits_params] : opts.version_bits_parameters) {
            consensus.vDeployments[deployment_pos].nStartTime = version_bits_params.start_time;
            consensus.vDeployments[deployment_pos].nTimeout = version_bits_params.timeout;
            consensus.vDeployments[deployment_pos].min_activation_height = version_bits_params.min_activation_height;
        }

        // TrueNorth regtest genesis -- mined under RandomNorth.
        genesis = CreateGenesisBlock(truenorth::GENESIS_TIMESTAMP_MSG_TEST, 1296688602, 0, 0x207fffff, 1, 512 * COIN);
        consensus.hashGenesisBlock = genesis.GetHash();
        assert(consensus.hashGenesisBlock == uint256{"d911bd3ec7ba0f597643c3920f4d6e01ffd872fcae38e0aaab13eb42718aed2f"});
        assert(genesis.hashMerkleRoot == uint256{"bedb5be1cd03ead77e25a27dbf4ffbd4fe8496f085cf42e4d1ce935b153dc565"});

        vFixedSeeds.clear(); //!< Regtest mode doesn't have any fixed seeds.
        vSeeds.clear();
        vSeeds.emplace_back("dummySeed.invalid.");

        fDefaultConsistencyChecks = true;
        m_is_mockable_chain = true;

        m_assumeutxo_data = {
            {   // For use by unit tests
                .height = 110,
                .hash_serialized = AssumeutxoHash{uint256{"11c9581d6c4bf78e7311fdc2223e2abfde357581a22889de26a66a9ad3bd8e9f"}},
                .m_chain_tx_count = 111,
                .blockhash = consteval_ctor(uint256{"635e110a2f30b4857c6f0eb93e099e1881e8a43cfe25595ac02e4b6e88943521"}),
            },
            {
                // For use by fuzz target src/test/fuzz/utxo_snapshot.cpp: the
                // chain it builds in a fuzz build, where a block's proof of
                // work is one bit of its RandomX hash (see CheckProofOfWork).
                .height = 200,
                .hash_serialized = AssumeutxoHash{uint256{"c5d1793cd1538bb3ab6907366fc413767c07c78ed8dedc9605a34da29600e2cf"}},
                .m_chain_tx_count = 201,
                .blockhash = consteval_ctor(uint256{"11bbea31ece76a88419df08b5f1d0562c11e5bc238a2b600b764a7e77d8567ab"}),
            },
            {
                // For use by test/functional/feature_assumeutxo.py
                .height = 299,
                .hash_serialized = AssumeutxoHash{uint256{"04a8c7899981c53e9af24916c5a9916597d7eabb0d7360c5c82ece16b522a29f"}},
                .m_chain_tx_count = 334,
                .blockhash = consteval_ctor(uint256{"3e712838d81231dd44c631c80ec48d1206ba66a513f35600a07e37a6d181e46e"}),
            },
        };

        chainTxData = ChainTxData{
            .nTime = 0,
            .tx_count = 0,
            .dTxRate = 0.001, // Set a non-zero rate to make it testable
        };

        // Distinct from Bitcoin's regtest and testnet and from every other
        // TrueNorth chain, so an address or key from any of them fails to
        // decode here instead of being accepted. P2PKH and P2SH addresses
        // start with 'r'. The WIF and extended-key versions continue the
        // testnets' sequence down from Bitcoin's testnet values.
        base58Prefixes[PUBKEY_ADDRESS] = std::vector<unsigned char>(1, 122);
        base58Prefixes[SCRIPT_ADDRESS] = std::vector<unsigned char>(1, 123);
        base58Prefixes[SECRET_KEY] =     std::vector<unsigned char>(1, 252);
        base58Prefixes[EXT_PUBLIC_KEY] = {0x04, 0x35, 0x87, 0xCB};
        base58Prefixes[EXT_SECRET_KEY] = {0x04, 0x35, 0x83, 0x90};

        bech32_hrp = "rnorth";
    }
};

std::unique_ptr<const CChainParams> CChainParams::SigNet(const SigNetOptions& options)
{
    return std::make_unique<const SigNetParams>(options);
}

std::unique_ptr<const CChainParams> CChainParams::RegTest(const RegTestOptions& options)
{
    return std::make_unique<const CRegTestParams>(options);
}

std::unique_ptr<const CChainParams> CChainParams::Main()
{
    return std::make_unique<const CMainParams>();
}

std::unique_ptr<const CChainParams> CChainParams::TestNet()
{
    return std::make_unique<const CTestNetParams>();
}

std::unique_ptr<const CChainParams> CChainParams::TestNet4()
{
    return std::make_unique<const CTestNet4Params>();
}

std::vector<int> CChainParams::GetAvailableSnapshotHeights() const
{
    std::vector<int> heights;
    heights.reserve(m_assumeutxo_data.size());

    for (const auto& data : m_assumeutxo_data) {
        heights.emplace_back(data.height);
    }
    return heights;
}

std::optional<ChainType> GetNetworkForMagic(const MessageStartChars& message)
{
    const auto mainnet_msg = CChainParams::Main()->MessageStart();
    const auto testnet_msg = CChainParams::TestNet()->MessageStart();
    const auto testnet4_msg = CChainParams::TestNet4()->MessageStart();
    const auto regtest_msg = CChainParams::RegTest({})->MessageStart();
    const auto signet_msg = CChainParams::SigNet({})->MessageStart();

    if (std::ranges::equal(message, mainnet_msg)) {
        return ChainType::MAIN;
    } else if (std::ranges::equal(message, testnet_msg)) {
        return ChainType::TESTNET;
    } else if (std::ranges::equal(message, testnet4_msg)) {
        return ChainType::TESTNET4;
    } else if (std::ranges::equal(message, regtest_msg)) {
        return ChainType::REGTEST;
    } else if (std::ranges::equal(message, signet_msg)) {
        return ChainType::SIGNET;
    }
    return std::nullopt;
}
