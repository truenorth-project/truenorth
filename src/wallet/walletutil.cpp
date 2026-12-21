// Copyright (c) 2017-2022 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <wallet/walletutil.h>

#include <chainparams.h>
#include <common/args.h>
#include <key_io.h>
#include <logging.h>

namespace wallet {
fs::path GetWalletDir()
{
    fs::path path;

    if (gArgs.IsArgSet("-walletdir")) {
        path = gArgs.GetPathArg("-walletdir");
        if (!fs::is_directory(path)) {
            // If the path specified doesn't exist, we return the deliberately
            // invalid empty string.
            path = "";
        }
    } else {
        path = gArgs.GetDataDirNet();
        // If a wallets directory exists, use that, otherwise default to GetDataDir
        if (fs::is_directory(path / "wallets")) {
            path /= "wallets";
        }
    }

    return path;
}

//! SLIP-44 coin type, as a derivation step. Mainnet uses 1867 (unassigned
//! when chosen); test chains use 1, the SLIP-44 convention for all testnets.
//! Deliberately not Bitcoin's 0: sharing it would derive identical keys from
//! the same seed on both chains, so one key compromise would hit both, and an
//! observer could match a user's TrueNorth addresses to their Bitcoin ones.
static std::string CoinTypePath()
{
    return Params().IsTestChain() ? "/1h" : "/1867h";
}

WalletDescriptor GenerateQRH3WalletDescriptor(const CExtPubKey& master_key, bool internal)
{
    // m/89h/<coin_type>/0h/<0|1>/*: doc/p2qrh-v3.md, "Derivation path".
    // Purpose 89h keeps these keys apart from those of v2 outputs (88h).
    const std::string desc_str{"qrh3(" + EncodeExtPubKey(master_key) + "/89h" + CoinTypePath() + "/0h" + (internal ? "/1" : "/0") + "/*)"};

    FlatSigningProvider keys;
    std::string error;
    std::vector<std::unique_ptr<Descriptor>> desc = Parse(desc_str, keys, error, false);
    return WalletDescriptor(std::move(desc.at(0)), GetTime(), 0, 0, 0);
}

WalletDescriptor GenerateWalletDescriptor(const CExtPubKey& master_key, const OutputType& addr_type, bool internal)
{
    int64_t creation_time = GetTime();

    std::string xpub = EncodeExtPubKey(master_key);

    // Build descriptor string
    std::string desc_prefix;
    std::string desc_suffix = "/*)";
    switch (addr_type) {
    case OutputType::LEGACY: {
        desc_prefix = "pkh(" + xpub + "/44h";
        break;
    }
    case OutputType::P2SH_SEGWIT: {
        desc_prefix = "sh(wpkh(" + xpub + "/49h";
        desc_suffix += ")";
        break;
    }
    case OutputType::BECH32: {
        desc_prefix = "wpkh(" + xpub + "/84h";
        break;
    }
    case OutputType::BECH32M: {
        desc_prefix = "tr(" + xpub + "/86h";
        break;
    }
    case OutputType::BECH32M_QRH: {
        // P2QRH descriptors (see doc/p2qrh.md). Purpose 88h is a fresh
        // derivation path distinct from Taproot's 86h so that a wallet
        // with both descriptor types does not reuse keys across them.
        desc_prefix = "qrh(" + xpub + "/88h";
        break;
    }
    case OutputType::UNKNOWN: {
        // We should never have a DescriptorScriptPubKeyMan for an UNKNOWN OutputType,
        // so if we get to this point something is wrong
        assert(false);
    }
    } // no default case, so the compiler can warn about missing cases
    assert(!desc_prefix.empty());

    desc_prefix += CoinTypePath();

    std::string internal_path = internal ? "/1" : "/0";
    std::string desc_str = desc_prefix + "/0h" + internal_path + desc_suffix;

    // Make the descriptor
    FlatSigningProvider keys;
    std::string error;
    std::vector<std::unique_ptr<Descriptor>> desc = Parse(desc_str, keys, error, false);
    WalletDescriptor w_desc(std::move(desc.at(0)), creation_time, 0, 0, 0);
    return w_desc;
}

bool CanCreateQRH3Outputs(bool is_test_chain, int activation_height, std::optional<int> tip_height)
{
    if (is_test_chain) return true;
    // Active for the next block, as the mempool counts it. An unset height is
    // the largest int, which no tip reaches.
    return tip_height && *tip_height >= activation_height - 1;
}

bool CanSwitchToQRH3(int activation_height, std::optional<int> tip_height)
{
    return CanCreateQRH3Outputs(/*is_test_chain=*/false, activation_height, tip_height);
}

} // namespace wallet
