#include "tools/crc/domain/Crc.h"

#include <QtTest>

using namespace egt::crc;

class TestCrc : public QObject {
    Q_OBJECT
private slots:
    void catalogueCheckValues();
    void formatWidths();
    void unknownModel();
};

void TestCrc::catalogueCheckValues()
{
    const QByteArray data = QByteArrayLiteral("123456789");
    struct Expected {
        const char *name;
        quint64 value;
    };
    const Expected expected[] = {
        {"CRC-8", 0xF4},        {"CRC-8/MAXIM", 0xA1},
        {"CRC-16/MODBUS", 0x4B37}, {"CRC-16/CCITT-FALSE", 0x29B1},
        {"CRC-16/XMODEM", 0x31C3}, {"CRC-16/X25", 0x906E},
        {"CRC-32", 0xCBF43926},
    };
    for (const Expected &entry : expected) {
        CrcModel model;
        QVERIFY(findModel(QString::fromLatin1(entry.name), &model));
        QCOMPARE(compute(model, data), entry.value);
    }
}

void TestCrc::formatWidths()
{
    QCOMPARE(formatResult(0x4B37, 16), QStringLiteral("4B37"));
    QCOMPARE(formatResult(0xF4, 8), QStringLiteral("F4"));
    QCOMPARE(formatResult(0xCBF43926, 32), QStringLiteral("CBF43926"));
}

void TestCrc::unknownModel()
{
    CrcModel model;
    QVERIFY(!findModel(QStringLiteral("CRC-X"), &model));
}

QTEST_APPLESS_MAIN(TestCrc)
#include "tst_crc.moc"
