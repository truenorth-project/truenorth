// Copyright (c) 2009-2018 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qt/test/uritests.h>

#include <consensus/amount.h>
#include <qt/guiutil.h>
#include <qt/walletmodel.h>

#include <QUrl>

void URITests::uriTests()
{
    // Vectors from doc/payment-uri.md. The parser does not check the address against the network (callers
    // decode it with the active chain's parameters), so a placeholder address is enough here.
    const QString addr{"north1zexample"};
    const auto parse = [&](const QString& query, SendCoinsRecipient* rv = nullptr) {
        SendCoinsRecipient tmp;
        return GUIUtil::parseBitcoinURI(QUrl("truenorth:" + addr + query), rv ? rv : &tmp);
    };
    SendCoinsRecipient rv;

    // No amount, and the basic parameters
    QVERIFY(parse("", &rv));
    QCOMPARE(rv.address, addr);
    QCOMPARE(rv.amount, CAmount{0});
    QVERIFY(parse("?label=Example Shop&message=Order 42", &rv));
    QCOMPARE(rv.label, QString("Example Shop"));
    QCOMPARE(rv.message, QString("Order 42"));

    // Amounts are in NORTH, at most 8 decimals
    QVERIFY(parse("?amount=1", &rv));
    QCOMPARE(rv.amount, CAmount{100'000'000});
    QVERIFY(parse("?amount=1.5", &rv));
    QCOMPARE(rv.amount, CAmount{150'000'000});
    QVERIFY(parse("?amount=0.12345678", &rv));
    QCOMPARE(rv.amount, CAmount{12'345'678});
    QVERIFY(parse("?amount=0.00000001", &rv));
    QCOMPARE(rv.amount, CAmount{1});
    QVERIFY(parse("?amount=10000000000", &rv)); // MAX_MONEY
    QCOMPARE(rv.amount, MAX_MONEY);

    // Keys and the scheme are case-insensitive
    QVERIFY(parse("?AMOUNT=2", &rv));
    QCOMPARE(rv.amount, CAmount{200'000'000});
    QVERIFY(GUIUtil::parseBitcoinURI(QUrl("TRUENORTH:" + addr + "?amount=2"), &rv));
    QCOMPARE(rv.amount, CAmount{200'000'000});

    // Invalid amounts: locale forms, precision, sign, exponent, zero, empty, missing digits, over MAX_MONEY
    QVERIFY(!parse("?amount=1,5"));
    QVERIFY(!parse("?amount=1,000"));
    QVERIFY(!parse("?amount=0.123456789"));
    QVERIFY(!parse("?amount=1e3"));
    QVERIFY(!parse("?amount=-1"));
    QVERIFY(!parse("?amount=0"));
    QVERIFY(!parse("?amount="));
    QVERIFY(!parse("?amount=.5"));
    QVERIFY(!parse("?amount=1."));
    QVERIFY(!parse("?amount=10000000000.00000001"));

    // amount, label and message may each appear once, even with the same value
    QVERIFY(!parse("?amount=1&amount=1"));
    QVERIFY(!parse("?label=Shop&label=Shop"));
    QVERIFY(!parse("?message=a&message=a"));
    QVERIFY(!parse("?amount=100&amount=1,000"));

    // label and message are percent-encoded UTF-8
    QVERIFY(parse("?message=Caf%C3%A9", &rv));
    QCOMPARE(rv.message, QString::fromUtf8("Café"));
    QVERIFY(parse("?amount=100&label=%3F", &rv));
    QCOMPARE(rv.label, QString("?"));
    QVERIFY(parse("?amount=100&label=?", &rv));
    QCOMPARE(rv.label, QString("?"));

    // Unknown parameters are ignored; an unknown req- parameter invalidates the URI
    QVERIFY(parse("?foo=bar"));
    QVERIFY(parse("?bc=bc1qexample", &rv));
    QCOMPARE(rv.address, addr);
    QVERIFY(!parse("?req-foo=bar"));
    QVERIFY(parse("?req-message=Example", &rv));
    QCOMPARE(rv.message, QString("Example"));

    // No address, and other schemes
    QVERIFY(!GUIUtil::parseBitcoinURI(QUrl("truenorth:"), &rv));
    QVERIFY(!GUIUtil::parseBitcoinURI(QUrl("bitcoin:" + addr), &rv));
    QVERIFY(!GUIUtil::parseBitcoinURI(QString("bitcoin:" + addr + "?amount=1"), &rv));
}
