// Copyright (c) 2021-2022 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <chainparams.h>
#include <consensus/amount.h>
#include <policy/fees.h>
#include <script/solver.h>
#include <validation.h>
#include <wallet/coincontrol.h>
#include <wallet/spend.h>
#include <wallet/test/util.h>
#include <wallet/test/wallet_test_fixture.h>

#include <boost/test/unit_test.hpp>

namespace wallet {
BOOST_FIXTURE_TEST_SUITE(spend_tests, WalletTestingSetup)

BOOST_FIXTURE_TEST_CASE(SubtractFee, TestChain100Setup)
{
    CreateAndProcessBlock({}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
    auto wallet = CreateSyncedWallet(*m_node.chain, WITH_LOCK(Assert(m_node.chainman)->GetMutex(), return m_node.chainman->ActiveChain()), coinbaseKey);

    // Check that a subtract-from-recipient transaction slightly less than the
    // coinbase input amount does not create a change output (because it would
    // be uneconomical to add and spend the output), and make sure it pays the
    // leftover input amount which would have been change to the recipient
    // instead of the miner.
    // The only mature coinbase is the one from block 1, so that is the single
    // input every transaction below spends.
    const CAmount coinbase_amount{m_coinbase_txns.at(0)->vout[0].nValue};
    auto check_tx = [&wallet, coinbase_amount](CAmount leftover_input_amount) {
        CRecipient recipient{PubKeyDestination({}), coinbase_amount - leftover_input_amount, /*subtract_fee=*/true};
        CCoinControl coin_control;
        coin_control.m_feerate.emplace(10000);
        coin_control.fOverrideFeeRate = true;
        // We need to use a change type with high cost of change so that the leftover amount will be dropped to fee instead of added as a change output
        coin_control.m_change_type = OutputType::LEGACY;
        auto res = CreateTransaction(*wallet, {recipient}, /*change_pos=*/std::nullopt, coin_control);
        BOOST_CHECK(res);
        const auto& txr = *res;
        BOOST_CHECK_EQUAL(txr.tx->vout.size(), 1);
        BOOST_CHECK_EQUAL(txr.tx->vout[0].nValue, recipient.nAmount + leftover_input_amount - txr.fee);
        BOOST_CHECK_GT(txr.fee, 0);
        return txr.fee;
    };

    // Send full input amount to recipient, check that only nonzero fee is
    // subtracted (to_reduce == fee).
    const CAmount fee{check_tx(0)};

    // Send slightly less than full input amount to recipient, check leftover
    // input amount is paid to recipient not the miner (to_reduce == fee - 123)
    BOOST_CHECK_EQUAL(fee, check_tx(123));

    // Send full input minus fee amount to recipient, check leftover input
    // amount is paid to recipient not the miner (to_reduce == 0)
    BOOST_CHECK_EQUAL(fee, check_tx(fee));

    // Send full input minus more than the fee amount to recipient, check
    // leftover input amount is paid to recipient not the miner (to_reduce ==
    // -123). This overpays the recipient instead of overpaying the miner more
    // than double the necessary fee.
    BOOST_CHECK_EQUAL(fee, check_tx(fee + 123));
}

BOOST_FIXTURE_TEST_CASE(wallet_duplicated_preset_inputs_test, TestChain100Setup)
{
    // Verify that the wallet's Coin Selection process does not include pre-selected inputs twice in a transaction.

    // Add 4 spendable UTXO, one block subsidy each, to the wallet
    for (int i = 0; i < 4; i++) CreateAndProcessBlock({}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
    auto wallet = CreateSyncedWallet(*m_node.chain, WITH_LOCK(Assert(m_node.chainman)->GetMutex(), return m_node.chainman->ActiveChain()), coinbaseKey);

    LOCK(wallet->cs_wallet);
    auto available_coins = AvailableCoins(*wallet);
    std::vector<COutput> coins = available_coins.All();
    // Preselect 3 of the 4 UTXO
    std::set<COutPoint> preset_inputs = {coins[0].outpoint, coins[1].outpoint, coins[2].outpoint};
    const CAmount utxo_amount{m_coinbase_txns.at(0)->vout[0].nValue};
    const CAmount wallet_balance{4 * utxo_amount};
    const CAmount preset_amount{3 * utxo_amount};
    // More than the wallet holds, but comfortably less than it would appear to
    // hold if the preset inputs were counted twice (balance + preset).
    const CAmount target{wallet_balance + preset_amount - utxo_amount};

    // Try to create a tx that spends more than what preset inputs + wallet selected inputs are covering for.
    std::vector<CRecipient> recipients{{*Assert(wallet->GetNewDestination(OutputType::BECH32, "dummy")),
                                           /*nAmount=*/target, /*fSubtractFeeFromAmount=*/true}};
    CCoinControl coin_control;
    coin_control.m_allow_other_inputs = true;
    for (const auto& outpoint : preset_inputs) {
        coin_control.Select(outpoint);
    }

    // Attempt to send more than the wallet holds. The wallet should exclude
    // the preset inputs from the pool of available coins, realize that there is not enough
    // money to fund the payment, and fail with "Insufficient funds".
    //
    // Even with SFFO, the wallet can only afford to send its balance.
    // If the wallet does not properly exclude preset inputs from the pool of available coins
    // prior to coin selection, it may create a transaction that does not fund the full payment
    // amount or, through SFFO, incorrectly reduce the recipient's amount by the difference
    // between the original target and the wrongly counted inputs, so that the
    // recipient's amount is no longer equal to the user's selected target.

    // First case, use 'subtract_fee_from_outputs=true'
    BOOST_CHECK(!CreateTransaction(*wallet, recipients, /*change_pos=*/std::nullopt, coin_control));

    // Second case, don't use 'subtract_fee_from_outputs'.
    recipients[0].fSubtractFeeFromAmount = false;
    BOOST_CHECK(!CreateTransaction(*wallet, recipients, /*change_pos=*/std::nullopt, coin_control));
}

BOOST_FIXTURE_TEST_CASE(qrh3_change_waits_for_activation_on_mainnet, TestChain100Setup)
{
    // The wallet's rule reads the selected chain, so mainnet is selected over
    // the regtest chain that provides the coin. SelectParams destroys the
    // parameters m_node.chainman refers to, so don't use it after that.
    CreateAndProcessBlock({}, GetScriptForRawPubKey(coinbaseKey.GetPubKey()));
    auto wallet = CreateSyncedWallet(*m_node.chain, WITH_LOCK(Assert(m_node.chainman)->GetMutex(), return m_node.chainman->ActiveChain()), coinbaseKey);
    const CAmount coin{m_coinbase_txns.at(0)->vout[0].nValue};

    const auto create = [&](const CTxDestination& change, CAmount amount, bool subtract_fee) {
        CCoinControl coin_control;
        coin_control.m_feerate.emplace(10000);
        coin_control.fOverrideFeeRate = true;
        coin_control.destChange = change;
        return CreateTransaction(*wallet, {{PubKeyDestination({}), amount, subtract_fee}}, /*change_pos=*/std::nullopt, coin_control);
    };
    const CTxDestination v2{WitnessV2QRH{uint256::ONE}};
    const CTxDestination v3{WitnessV3QRH{uint256::ONE}};

    BOOST_CHECK(create(v3, coin / 2, false)); // a test chain, at any time
    SelectParams(ChainType::MAIN);
    const auto refused{create(v3, coin / 2, false)};
    BOOST_REQUIRE(!refused);
    BOOST_CHECK(util::ErrorString(refused).original.starts_with("P2QRH v3 is not active on this network"));
    BOOST_CHECK(create(v2, coin / 2, false));
    // Without a change output there is nothing to refuse.
    const auto no_change{create(v3, coin, true)};
    BOOST_REQUIRE(no_change);
    BOOST_CHECK(!no_change->change_pos);
    SelectParams(ChainType::REGTEST);
}

BOOST_AUTO_TEST_SUITE_END()
} // namespace wallet
