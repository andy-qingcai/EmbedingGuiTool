#include "tools/plot/application/ParserRegistry.h"

#include <QtTest>

using egt::plot::ParseKind;
using egt::plot::ParserRegistry;
using egt::plot::ParserSpec;

namespace {

ParserSpec regexSpec(const QString &pattern = QStringLiteral("t=(?<t>[\\d.]+) temp=(?<temp>[\\d.]+)"))
{
    ParserSpec spec;
    spec.kind = ParseKind::Regex;
    spec.pattern = pattern;
    return spec;
}

ParserSpec delimitedSpec(const QString &delimiter = QStringLiteral(","))
{
    ParserSpec spec;
    spec.kind = ParseKind::Delimited;
    spec.delimiter = delimiter;
    return spec;
}

ParserSpec printfSpec(const QString &pattern = QStringLiteral("temp=%f hum=%f | temp hum"))
{
    ParserSpec spec;
    spec.kind = ParseKind::Printf;
    spec.pattern = pattern;
    return spec;
}

int kindOf(const ParserSpec &spec)
{
    return static_cast<int>(spec.kind);
}

int kindOf(ParseKind kind)
{
    return static_cast<int>(kind);
}

} // namespace

class TestPlotParserRegistry : public QObject {
    Q_OBJECT
private slots:
    void aFreshRegistryFallsBackToAuto();
    void setAndGetPerKey();
    void specsAreIndependentPerKey();
    void keysAreSorted();
    void defaultSpecIsTheFallbackForUnknownKeys();
    void invalidRegexIsRejectedWithoutOverwriting();
    void invalidPrintfIsRejectedWithoutOverwriting();
    void oversizedDelimiterIsRejected();
    void invalidDefaultSpecIsRejected();
    void removeAndClear();
    void emptyKeysAreRejected();
    void copiesAreIndependentValues();
};

void TestPlotParserRegistry::aFreshRegistryFallsBackToAuto()
{
    ParserRegistry registry;
    QCOMPARE(registry.size(), 0);
    QVERIFY(registry.keys().isEmpty());
    QCOMPARE(kindOf(registry.defaultSpec()), kindOf(ParserSpec{}));
    QCOMPARE(kindOf(registry.spec(QStringLiteral("serial|serial-3"))), kindOf(ParseKind::Auto));
}

void TestPlotParserRegistry::setAndGetPerKey()
{
    ParserRegistry registry;
    QVERIFY(registry.setSpec(QStringLiteral("serial|serial-3"), regexSpec()));
    QVERIFY(registry.setSpec(QStringLiteral("net|net-1"), delimitedSpec()));

    QVERIFY(registry.contains(QStringLiteral("serial|serial-3")));
    QVERIFY(registry.contains(QStringLiteral("net|net-1")));
    QVERIFY(!registry.contains(QStringLiteral("serial|serial-9")));
    QCOMPARE(registry.size(), 2);

    const ParserSpec serial = registry.spec(QStringLiteral("serial|serial-3"));
    QCOMPARE(kindOf(serial), kindOf(ParseKind::Regex));
    QCOMPARE(serial.pattern, QStringLiteral("t=(?<t>[\\d.]+) temp=(?<temp>[\\d.]+)"));

    const ParserSpec net = registry.spec(QStringLiteral("net|net-1"));
    QCOMPARE(kindOf(net), kindOf(ParseKind::Delimited));
    QCOMPARE(net.delimiter, QStringLiteral(","));

    // Overwriting a key replaces only that key.
    QVERIFY(registry.setSpec(QStringLiteral("net|net-1"), printfSpec()));
    QCOMPARE(kindOf(registry.spec(QStringLiteral("net|net-1"))), kindOf(ParseKind::Printf));
    QCOMPARE(registry.size(), 2);
    QCOMPARE(kindOf(registry.spec(QStringLiteral("serial|serial-3"))), kindOf(ParseKind::Regex));
}

void TestPlotParserRegistry::specsAreIndependentPerKey()
{
    // Two sources with genuinely different rules: the classic mixed setup.
    ParserRegistry registry;
    QVERIFY(registry.setSpec(QStringLiteral("serial|serial-3"), delimitedSpec(QStringLiteral(";"))));
    QVERIFY(registry.setSpec(QStringLiteral("serial|serial-4"), regexSpec()));

    QCOMPARE(registry.spec(QStringLiteral("serial|serial-3")).delimiter, QStringLiteral(";"));
    QVERIFY(registry.spec(QStringLiteral("serial|serial-3")).pattern.isEmpty());
    QCOMPARE(kindOf(registry.spec(QStringLiteral("serial|serial-4"))), kindOf(ParseKind::Regex));
    QVERIFY(registry.spec(QStringLiteral("serial|serial-4")).delimiter.isEmpty());
}

void TestPlotParserRegistry::keysAreSorted()
{
    ParserRegistry registry;
    QVERIFY(registry.setSpec(QStringLiteral("serial|serial-3"), regexSpec()));
    QVERIFY(registry.setSpec(QStringLiteral("net|net-1"), delimitedSpec()));
    QVERIFY(registry.setSpec(QStringLiteral("serial|serial-1"), printfSpec()));

    const QStringList expected{
        QStringLiteral("net|net-1"),
        QStringLiteral("serial|serial-1"),
        QStringLiteral("serial|serial-3"),
    };
    QCOMPARE(registry.keys(), expected);
}

void TestPlotParserRegistry::defaultSpecIsTheFallbackForUnknownKeys()
{
    ParserRegistry registry;
    QString error;
    QVERIFY(registry.setDefaultSpec(delimitedSpec(QStringLiteral("\\t")), &error));
    QCOMPARE(registry.defaultSpec().delimiter, QStringLiteral("\\t"));

    // Unknown keys and the empty key use the default, but are not configured.
    QCOMPARE(registry.spec(QStringLiteral("serial|serial-9")).delimiter, QStringLiteral("\\t"));
    QCOMPARE(registry.spec(QString()).delimiter, QStringLiteral("\\t"));
    QVERIFY(!registry.contains(QStringLiteral("serial|serial-9")));
    QCOMPARE(registry.size(), 0);

    // A configured key wins over the default.
    QVERIFY(registry.setSpec(QStringLiteral("serial|serial-3"), regexSpec()));
    QCOMPARE(kindOf(registry.spec(QStringLiteral("serial|serial-3"))), kindOf(ParseKind::Regex));
    QCOMPARE(kindOf(registry.spec(QStringLiteral("serial|serial-9"))), kindOf(ParseKind::Delimited));
}

void TestPlotParserRegistry::invalidRegexIsRejectedWithoutOverwriting()
{
    ParserRegistry registry;
    const ParserSpec original = delimitedSpec(QStringLiteral(";"));
    QVERIFY(registry.setSpec(QStringLiteral("serial|serial-3"), original));

    QString error;
    QVERIFY(!registry.setSpec(QStringLiteral("serial|serial-3"), regexSpec(QStringLiteral("(")), &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(kindOf(registry.spec(QStringLiteral("serial|serial-3"))), kindOf(ParseKind::Delimited));
    QCOMPARE(registry.spec(QStringLiteral("serial|serial-3")).delimiter, QStringLiteral(";"));
    QCOMPARE(registry.size(), 1);

    // A syntactically valid regex without named groups is equally unusable.
    error.clear();
    QVERIFY(!registry.setSpec(QStringLiteral("serial|serial-3"),
                              regexSpec(QStringLiteral("no groups")), &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(kindOf(registry.spec(QStringLiteral("serial|serial-3"))), kindOf(ParseKind::Delimited));

    // An empty pattern fails too.
    QVERIFY(!registry.setSpec(QStringLiteral("serial|serial-3"),
                              regexSpec(QString()), &error));
    QCOMPARE(kindOf(registry.spec(QStringLiteral("serial|serial-3"))), kindOf(ParseKind::Delimited));

    // An invalid spec for an absent key must not create it.
    QVERIFY(!registry.setSpec(QStringLiteral("net|net-1"), regexSpec(QStringLiteral("("))));
    QVERIFY(!registry.contains(QStringLiteral("net|net-1")));
    QCOMPARE(registry.size(), 1);
}

void TestPlotParserRegistry::invalidPrintfIsRejectedWithoutOverwriting()
{
    ParserRegistry registry;
    QVERIFY(registry.setSpec(QStringLiteral("serial|serial-3"), printfSpec()));

    QString error;
    QVERIFY(!registry.setSpec(QStringLiteral("serial|serial-3"),
                              printfSpec(QStringLiteral("temp=abc")), &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(kindOf(registry.spec(QStringLiteral("serial|serial-3"))), kindOf(ParseKind::Printf));
    QCOMPARE(registry.spec(QStringLiteral("serial|serial-3")).pattern,
             QStringLiteral("temp=%f hum=%f | temp hum"));

    // No rules at all is also invalid.
    QVERIFY(!registry.setSpec(QStringLiteral("serial|serial-3"),
                              printfSpec(QString()), &error));
    QCOMPARE(registry.spec(QStringLiteral("serial|serial-3")).pattern,
             QStringLiteral("temp=%f hum=%f | temp hum"));
}

void TestPlotParserRegistry::oversizedDelimiterIsRejected()
{
    ParserRegistry registry;
    QVERIFY(registry.setSpec(QStringLiteral("serial|serial-3"), delimitedSpec(QStringLiteral(","))));
    QString error;
    QVERIFY(!registry.setSpec(QStringLiteral("serial|serial-3"),
                              delimitedSpec(QString(9, QLatin1Char('x'))), &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(registry.spec(QStringLiteral("serial|serial-3")).delimiter, QStringLiteral(","));
}

void TestPlotParserRegistry::invalidDefaultSpecIsRejected()
{
    ParserRegistry registry;
    QVERIFY(registry.setDefaultSpec(delimitedSpec(QStringLiteral(";"))));

    QString error;
    QVERIFY(!registry.setDefaultSpec(regexSpec(QStringLiteral("(")), &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(kindOf(registry.defaultSpec()), kindOf(ParseKind::Delimited));
    QCOMPARE(registry.spec(QStringLiteral("serial|serial-9")).delimiter, QStringLiteral(";"));
}

void TestPlotParserRegistry::removeAndClear()
{
    ParserRegistry registry;
    QVERIFY(registry.setDefaultSpec(delimitedSpec(QStringLiteral(";"))));
    QVERIFY(registry.setSpec(QStringLiteral("serial|serial-3"), regexSpec()));
    QVERIFY(registry.setSpec(QStringLiteral("net|net-1"), printfSpec()));

    QVERIFY(registry.remove(QStringLiteral("serial|serial-3")));
    QVERIFY(!registry.remove(QStringLiteral("serial|serial-3")));
    QVERIFY(!registry.contains(QStringLiteral("serial|serial-3")));
    QCOMPARE(registry.size(), 1);
    // A removed key falls back to the default, not to Auto.
    QCOMPARE(kindOf(registry.spec(QStringLiteral("serial|serial-3"))), kindOf(ParseKind::Delimited));
    QCOMPARE(registry.spec(QStringLiteral("serial|serial-3")).delimiter, QStringLiteral(";"));

    registry.clear();
    QCOMPARE(registry.size(), 0);
    QVERIFY(registry.keys().isEmpty());
    QVERIFY(!registry.contains(QStringLiteral("net|net-1")));
    QCOMPARE(registry.spec(QStringLiteral("net|net-1")).delimiter, QStringLiteral(";"));
}

void TestPlotParserRegistry::emptyKeysAreRejected()
{
    ParserRegistry registry;
    QString error;
    QVERIFY(!registry.setSpec(QString(), regexSpec(), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!registry.setSpec(QStringLiteral("   "), regexSpec()));
    QCOMPARE(registry.size(), 0);
    QVERIFY(registry.keys().isEmpty());

    QVERIFY(!registry.contains(QString()));
    QVERIFY(!registry.contains(QStringLiteral("   ")));
    QVERIFY(!registry.remove(QString()));
    QVERIFY(!registry.remove(QStringLiteral("   ")));
    QCOMPARE(kindOf(registry.spec(QString())), kindOf(ParserSpec{}));

    // Empty keys never show up even after a valid key exists.
    QVERIFY(registry.setSpec(QStringLiteral("serial|serial-3"), regexSpec()));
    QCOMPARE(registry.size(), 1);
    QVERIFY(!registry.contains(QString()));
}

void TestPlotParserRegistry::copiesAreIndependentValues()
{
    ParserRegistry original;
    QVERIFY(original.setSpec(QStringLiteral("serial|serial-3"), delimitedSpec(QStringLiteral(";"))));

    ParserRegistry copy = original;
    QVERIFY(copy.setSpec(QStringLiteral("serial|serial-3"), regexSpec()));
    copy.clear();

    QCOMPARE(original.size(), 1);
    QCOMPARE(kindOf(original.spec(QStringLiteral("serial|serial-3"))), kindOf(ParseKind::Delimited));
    QCOMPARE(original.spec(QStringLiteral("serial|serial-3")).delimiter, QStringLiteral(";"));
    QCOMPARE(copy.size(), 0);

    // ParserSpec is returned by value: mutating the copy must not mutate the
    // registry's stored spec.
    ParserSpec fetched = original.spec(QStringLiteral("serial|serial-3"));
    fetched.kind = ParseKind::Printf;
    fetched.pattern = QStringLiteral("mutated");
    QCOMPARE(kindOf(original.spec(QStringLiteral("serial|serial-3"))), kindOf(ParseKind::Delimited));
    QVERIFY(original.spec(QStringLiteral("serial|serial-3")).pattern.isEmpty());
}

QTEST_MAIN(TestPlotParserRegistry)
#include "tst_plot_parser_registry.moc"
