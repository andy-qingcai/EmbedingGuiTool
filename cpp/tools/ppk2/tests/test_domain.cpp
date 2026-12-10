#include "tools/ppk2/domain/converter.h"
#include "tools/ppk2/domain/model.h"
#include "tools/ppk2/domain/protocol.h"

#include <QtTest>

#include <cmath>

using namespace egt::ppk2::domain;

class TestDomain : public QObject {
    Q_OBJECT
private slots:
    void sourceVoltageClampsAndEncodes();
    void sampleWordBitFields();
    void counterGapRules();
    void calibrationDefaultsAndOverride();
    void constantsMatchTheOfficialDevice();
    void powerStatsMissedRatio();
    void commandFramesMatchTheOfficialConstants();
    void resistorRangeIsBounded();
    void regulatorEncodingBoundaries();
    void parseRealDeviceMetadata();
    void parseMetadataToleratesGarbage();
    void streamParserKeepsPartialWord();
    void converterZeroAndGoldenValue();
    void converterConstantInputIsStable();
    void range4FirstSamplesCarryPreviousRolling();
    void vddEntersThroughCorrectionTerms();
    void spikeFilterParamsDefaultToOfficialValues();
};

namespace {

const char *kRealMetadata =
    "Calibrated: 0\n"
    "R0: 1003.40820312500000000000\n"
    "R1: 101.79050445556640000000\n"
    "R2: 10.28179359436035200000\n"
    "R3: 0.96499705314636230000\n"
    "R4: 0.05720885843038559000\n"
    "GS0: 1.0\nGI0: 1.0\nO0: 0.5\nS0: 0.1\nI0: 0.2\nUG0: 1.0\n"
    "VDD: 5000\nHW: 45299\nmode: 2\nIA: 60\nEND\n";

} // namespace

void TestDomain::sourceVoltageClampsAndEncodes()
{
    QCOMPARE(SourceVoltage(300).millivolts, 800);
    QCOMPARE(SourceVoltage(9999).millivolts, 5000);
    QCOMPARE(SourceVoltage(3000).millivolts, 3000);
    // encoding verified on real hardware (NOTES.md §5)
    QCOMPARE(SourceVoltage(3000).encoded().first, 11);
    QCOMPARE(SourceVoltage(3000).encoded().second, 184);
    QCOMPARE(SourceVoltage(2000).encoded().first, 7);
    QCOMPARE(SourceVoltage(2000).encoded().second, 208);
    QCOMPARE(SourceVoltage(800).encoded().first, 3);
    QCOMPARE(SourceVoltage(800).encoded().second, 32);
}

void TestDomain::sampleWordBitFields()
{
    const quint32 word = 25u | (2u << 14) | (5u << 18) | (0xABu << 24);
    const SampleWord sample = SampleWord::fromUint32(word);
    QCOMPARE(sample.adc14, 100); // (word & 0x3FFF) * 4
    QCOMPARE(sample.range, 2);
    QCOMPARE(sample.counter, 5);
    QCOMPARE(sample.logic, 0xAB);
}

void TestDomain::counterGapRules()
{
    QCOMPARE(counterGap(std::nullopt, 7), 0);
    QCOMPARE(counterGap(3, 4), 0);
    QCOMPARE(counterGap(3, 10), 6);
    QCOMPARE(counterGap(63, 0), 0);
    QCOMPARE(counterGap(60, 2), 5);
}

void TestDomain::calibrationDefaultsAndOverride()
{
    const CalibrationTable table;
    QCOMPARE(static_cast<int>(table.r.size()), kRangeCount);
    QCOMPARE(table.overridden(QStringLiteral("r"), 0, 0.0).r[0], table.r[0]);
    QCOMPARE(table.overridden(QStringLiteral("r"), 0, 999.0).r[0], 999.0);
    QCOMPARE(table.r[0], 1031.64);
    bool threw = false;
    try {
        table.overridden(QStringLiteral("nope"), 0, 1.0);
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestDomain::constantsMatchTheOfficialDevice()
{
    QCOMPARE(kSampleRateHz, 100000.0);
    QCOMPARE(kCounterMod, 64);
    QCOMPARE(static_cast<int>(MeasurementMode::Ampere), 1);
    QCOMPARE(static_cast<int>(MeasurementMode::Source), 2);
    QCOMPARE(modeName(MeasurementMode::Ampere), QStringLiteral("AMPERE"));
    QCOMPARE(modeName(MeasurementMode::Source), QStringLiteral("SOURCE"));
}

void TestDomain::powerStatsMissedRatio()
{
    QCOMPARE(PowerStats().missedRatio(), 0.0);
    PowerStats stats;
    stats.nSamples = 100;
    stats.missedSamples = 10;
    QVERIFY(std::abs(stats.missedRatio() - 0.1) < 1e-12);
    stats.nSamples = 10;
    stats.missedSamples = 10;
    QVERIFY(std::abs(stats.missedRatio() - 1.0) < 1e-12);
}

void TestDomain::commandFramesMatchTheOfficialConstants()
{
    QCOMPARE(cmdStart(), QByteArray("\x06", 1));
    QCOMPARE(cmdStop(), QByteArray("\x07", 1));
    QCOMPARE(cmdSetMode(MeasurementMode::Ampere), QByteArray("\x11\x01", 2));
    QCOMPARE(cmdSetMode(MeasurementMode::Source), QByteArray("\x11\x02", 2));
    QCOMPARE(cmdSetSourceVoltage(SourceVoltage(3000)), QByteArray("\x0d\x0b\xb8", 3));
    QCOMPARE(cmdSetDutPower(true), QByteArray("\x0c\x01", 2));
    QCOMPARE(cmdSetDutPower(false), QByteArray("\x0c\x00", 2));
    QCOMPARE(cmdSetResistorRange(4), QByteArray("\x12\x04", 2));
    QCOMPARE(cmdSpikeFiltering(true), QByteArray("\x15", 1));
    QCOMPARE(cmdSpikeFiltering(false), QByteArray("\x16", 1));
    QCOMPARE(cmdGetMetadata(), QByteArray("\x19", 1));
    QCOMPARE(static_cast<int>(Cmd::Reset), 0x20);
}

void TestDomain::resistorRangeIsBounded()
{
    bool threw = false;
    try {
        cmdSetResistorRange(5);
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestDomain::regulatorEncodingBoundaries()
{
    QCOMPARE(cmdSetSourceVoltage(SourceVoltage(800)).toHex(), QByteArray("0d0320"));
    QCOMPARE(cmdSetSourceVoltage(SourceVoltage(5000)).toHex(), QByteArray("0d1388"));
}

void TestDomain::parseRealDeviceMetadata()
{
    const MetadataParseResult parsed = parseMetadata(QString::fromLatin1(kRealMetadata));
    QCOMPARE(parsed.identity.hwCode.value_or(0), 45299);
    QVERIFY(!parsed.identity.calibrated);
    QCOMPARE(parsed.identity.vddMv, 5000);
    QCOMPARE(parsed.identity.firmwareMode.value_or(0), 2);
    QVERIFY(std::abs(parsed.identity.ia - 60.0) < 1e-9);
    QVERIFY(std::abs(parsed.calibration.r[0] - 1003.408203125) < 1e-9);
    QVERIFY(std::abs(parsed.calibration.r[4] - 0.05720885843038559) < 1e-12);
    QCOMPARE(parsed.calibration.o[0], 0.5);
    QCOMPARE(parsed.calibration.s[0], 0.1);
    QCOMPARE(parsed.calibration.i[0], 0.2);
    QCOMPARE(parsed.calibration.gs[1], 1.0);
    QCOMPARE(parsed.calibration.ug[0], 1.0);
}

void TestDomain::parseMetadataToleratesGarbage()
{
    const MetadataParseResult parsed =
        parseMetadata(QStringLiteral("no colons here\nHW: abc\nR0: x\nEND\n"));
    QVERIFY(!parsed.identity.hwCode.has_value());
    QVERIFY(parsed.calibration == CalibrationTable());
}

void TestDomain::streamParserKeepsPartialWord()
{
    SampleStreamParser parser;
    const quint32 raw = 25u | (2u << 14) | (5u << 18) | (0xABu << 24);
    QByteArray word(4, '\0');
    word[0] = static_cast<char>(raw & 0xFFu);
    word[1] = static_cast<char>((raw >> 8) & 0xFFu);
    word[2] = static_cast<char>((raw >> 16) & 0xFFu);
    word[3] = static_cast<char>((raw >> 24) & 0xFFu);

    QVERIFY(parser.feed(word.left(3)).isEmpty());
    QCOMPARE(parser.pendingBytes(), 3);
    const QVector<SampleWord> words = parser.feed(word.mid(3) + word);
    QCOMPARE(words.size(), 2);
    QCOMPARE(words[0].adc14, 100);
    QCOMPARE(words[0].range, 2);
    QCOMPARE(words[0].counter, 5);
    QCOMPARE(words[0].logic, 0xAB);
    QCOMPARE(parser.pendingBytes(), 0);
}

void TestDomain::converterZeroAndGoldenValue()
{
    const CalibrationTable defaults;
    SampleConverter converter(defaults, 5000);
    QVERIFY(std::abs(converter.convert(SampleWord{0, 0, 0, 0})) < 1e-9);
    QVERIFY(std::abs(kAdcMultiplier - 1.8 / 163840.0) < 1e-15);
    SampleConverter fresh(defaults, 5000);
    const SampleWord fullScale{16383 * 4, 0, 1, 0};
    QVERIFY(std::abs(fresh.convert(fullScale) - 698.434) < 0.7); // rel 1e-3
}

void TestDomain::converterConstantInputIsStable()
{
    SampleConverter converter(CalibrationTable(), 5000);
    double previous = 0.0;
    double last = 0.0;
    for (int counter = 0; counter < 10; ++counter) {
        last = converter.convert(SampleWord{4000, 1, counter, 0});
        QVERIFY(last > 0.0);
        if (counter > 0) {
            QVERIFY(std::abs(last - previous) <= std::abs(previous) * 1e-6 + 1e-12);
        }
        previous = last;
    }
}

void TestDomain::range4FirstSamplesCarryPreviousRolling()
{
    SampleConverter converter(CalibrationTable(), 5000);
    double last = 0.0;
    for (int counter = 0; counter < 10; ++counter) {
        last = converter.convert(SampleWord{4000, 1, counter, 0});
    }
    const double first = converter.convert(SampleWord{60000, 4, 10, 0});
    QVERIFY(std::abs(first - last) <= std::abs(last) * 1e-9 + 1e-12);
    const double second = converter.convert(SampleWord{60000, 4, 11, 0});
    QVERIFY(std::abs(second - last) <= std::abs(last) * 1e-9 + 1e-12);
    const double third = converter.convert(SampleWord{60000, 4, 12, 0});
    QVERIFY(third > last * 2.0);
}

void TestDomain::vddEntersThroughCorrectionTerms()
{
    CalibrationTable calibration;
    calibration = calibration.overridden(QStringLiteral("s"), 0, 1.0);
    const double low = SampleConverter(calibration, 1000).convert(SampleWord{0, 0, 0, 0});
    const double high = SampleConverter(calibration, 5000).convert(SampleWord{0, 0, 0, 0});
    QVERIFY(std::abs(low - 1.0e6) < 1e-3);
    QVERIFY(std::abs(high - 5.0e6) < 1e-3);
}

void TestDomain::spikeFilterParamsDefaultToOfficialValues()
{
    const SpikeFilterParams params;
    QCOMPARE(params.alpha, 0.18);
    QCOMPARE(params.alpha5, 0.06);
    QCOMPARE(params.samples, 3);
}

int runTestDomain(int argc, char **argv)
{
    TestDomain test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_domain.moc"
