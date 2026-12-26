// Copyright (c) 2026 The TrueNorth developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://opensource.org/license/mit/.

#include <chainparams.h>
#include <kernel/chainparams.h>
#include <key.h>
#include <key_io.h>
#include <outputtype.h>
#include <script/descriptor.h>
#include <test/util/setup_common.h>
#include <util/chaintype.h>
#include <wallet/walletutil.h>

#include <boost/test/unit_test.hpp>

#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace wallet {
BOOST_FIXTURE_TEST_SUITE(qrh3_wallet_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(qrh3_outputs_wait_for_activation_on_mainnet)
{
    // doc/p2qrh-v3.md "No mainnet use before activation": a wallet creates
    // v3 outputs of its own on mainnet only once v3 is active for the next
    // block, and on a test chain at any time.
    const int unset{std::numeric_limits<int>::max()};
    for (const std::optional<int> tip : {std::optional<int>{}, std::optional<int>{0}, std::optional<int>{1'000'000}, std::optional<int>{unset - 2}}) {
        BOOST_CHECK(!CanCreateQRH3Outputs(/*is_test_chain=*/false, unset, tip));
        BOOST_CHECK(CanCreateQRH3Outputs(/*is_test_chain=*/true, unset, tip));
    }

    // With a height of 1000 the first block under v3 rules is block 1000,
    // which a transaction can enter once the tip is 999.
    BOOST_CHECK(!CanCreateQRH3Outputs(false, 1000, std::nullopt));
    BOOST_CHECK(!CanCreateQRH3Outputs(false, 1000, 0));
    BOOST_CHECK(!CanCreateQRH3Outputs(false, 1000, 998));
    BOOST_CHECK(CanCreateQRH3Outputs(false, 1000, 999));
    BOOST_CHECK(CanCreateQRH3Outputs(false, 1000, 1000));
    BOOST_CHECK(CanCreateQRH3Outputs(true, 1000, 0));
    // Active from genesis.
    BOOST_CHECK(CanCreateQRH3Outputs(false, 0, 0));

    // Mainnet has no height set, so its wallets refuse today; the test chains
    // do not have one either, and their wallets do not need it.
    const auto main{CreateChainParams(*m_node.args, ChainType::MAIN)};
    BOOST_CHECK(!main->IsTestChain());
    BOOST_CHECK_EQUAL(main->GetConsensus().QRH3Height, unset);
    BOOST_CHECK(!CanCreateQRH3Outputs(main->IsTestChain(), main->GetConsensus().QRH3Height, 1'000'000));
    for (const ChainType chain : {ChainType::TESTNET4, ChainType::REGTEST}) {
        const auto params{CreateChainParams(*m_node.args, chain)};
        BOOST_CHECK(CanCreateQRH3Outputs(params->IsTestChain(), params->GetConsensus().QRH3Height, 0));
    }
}

BOOST_AUTO_TEST_CASE(qrh3_switch_waits_for_activation_on_every_chain)
{
    // createwalletdescriptor with qrh_version 3 makes a wallet's receiving
    // and change addresses v3. Until v3 is active for the next block its
    // spends are not standard, on a test chain too, so the switch waits
    // where importing a descriptor or paying to an address does not.
    const int unset{std::numeric_limits<int>::max()};
    for (const std::optional<int> tip : {std::optional<int>{}, std::optional<int>{0}, std::optional<int>{1'000'000}}) {
        BOOST_CHECK(!CanSwitchToQRH3(unset, tip));
    }
    BOOST_CHECK(!CanSwitchToQRH3(1000, std::nullopt));
    BOOST_CHECK(!CanSwitchToQRH3(1000, 998));
    BOOST_CHECK(CanSwitchToQRH3(1000, 999));
    BOOST_CHECK(CanSwitchToQRH3(1000, 1000));
    BOOST_CHECK(CanSwitchToQRH3(0, 0));
    // No chain has a height today, so no wallet switches by itself yet:
    // regtest sets one with -testactivationheight=qrh3@<height>.
    for (const ChainType chain : {ChainType::MAIN, ChainType::TESTNET4, ChainType::REGTEST}) {
        const auto params{CreateChainParams(*m_node.args, chain)};
        BOOST_CHECK(!CanSwitchToQRH3(params->GetConsensus().QRH3Height, 1'000'000));
    }
    // A test chain still takes an imported descriptor before activation.
    BOOST_CHECK(CanCreateQRH3Outputs(/*is_test_chain=*/true, unset, 0));
}

BOOST_AUTO_TEST_CASE(qrh3_wallet_descriptor_path)
{
    // doc/p2qrh-v3.md "Derivation path": qrh3(KEY) on
    // m/89h/<coin_type>/0h/<0|1>/*, with the coin type the wallet uses for
    // v2 on the same chain and a purpose that v2 does not use.
    const std::vector<unsigned char> seed(32, 0x2a);
    CExtKey master;
    master.SetSeed(std::as_bytes(std::span{seed}));
    for (const auto& [chain, coin_type] : {std::pair{ChainType::MAIN, "1867h"}, std::pair{ChainType::TESTNET4, "1h"}, std::pair{ChainType::REGTEST, "1h"}}) {
        SelectParams(chain);
        const std::string xpub{EncodeExtPubKey(master.Neuter())};
        for (const bool internal : {false, true}) {
            const std::string branch{internal ? "1" : "0"};
            const WalletDescriptor v3{GenerateQRH3WalletDescriptor(master.Neuter(), internal)};
            BOOST_CHECK(v3.descriptor->ToString().starts_with("qrh3(" + xpub + "/89h/" + coin_type + "/0h/" + branch + "/*)#"));
            BOOST_CHECK(v3.descriptor->IsRange());
            BOOST_CHECK(v3.descriptor->GetOutputType() == OutputType::BECH32M_QRH);

            const WalletDescriptor v2{GenerateWalletDescriptor(master.Neuter(), OutputType::BECH32M_QRH, internal)};
            BOOST_CHECK(v2.descriptor->ToString().starts_with("qrh(" + xpub + "/88h/" + coin_type + "/0h/" + branch + "/*)#"));
            BOOST_CHECK(v2.id != v3.id);
        }
    }
    SelectParams(ChainType::MAIN);
}

BOOST_AUTO_TEST_SUITE_END()
} // namespace wallet
