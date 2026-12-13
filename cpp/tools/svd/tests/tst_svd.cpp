#include "tools/svd/application/Ports.h"
#include "tools/svd/application/SvdService.h"
#include "tools/svd/domain/Numbers.h"
#include "tools/svd/domain/Parser.h"
#include "tools/svd/domain/Query.h"
#include "tools/svd/module.h"
#include "tools/svd/presentation/SvdPane.h"

#include "core/Settings.h"

#include <QFile>
#include <QLineEdit>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QtTest>

#include <memory>

using namespace egt::svd;

namespace {

QByteArray fixtureBytes()
{
    QFile file(QStringLiteral(EGT_SVD_TEST_DATA_DIR "/synthetic.svd"));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return file.readAll();
}

Device loadFixture(ParseOptions options = {})
{
    return parseSvd(fixtureBytes(), options);
}

const Register *registerOf(const Device &device, const QString &peripheral,
                           const QString &reg)
{
    const Peripheral *found = device.peripheralByName(peripheral);
    return found == nullptr ? nullptr : found->registerByName(reg);
}

const Field *fieldOf(const Register *reg, const QString &name)
{
    return reg == nullptr ? nullptr : reg->fieldByName(name);
}

const FieldDecode *decodedField(const RegisterDecode &decoded, const QString &name)
{
    for (const FieldDecode &field : decoded.fields) {
        if (field.name == name) {
            return &field;
        }
    }
    return nullptr;
}

const FieldChange *changedField(const ValueDiff &diff, const QString &name)
{
    for (const FieldChange &field : diff.changed) {
        if (field.name == name) {
            return &field;
        }
    }
    return nullptr;
}

const FieldSame *sameField(const ValueDiff &diff, const QString &name)
{
    for (const FieldSame &field : diff.unchanged) {
        if (field.name == name) {
            return &field;
        }
    }
    return nullptr;
}

class FakeLoader final : public ISvdFileLoader {
public:
    QByteArray data;
    QString error;

    QByteArray read(const QString &) override
    {
        if (!error.isEmpty()) {
            throw SvdFileError(error);
        }
        return data;
    }
};

class FakeSvdApi final : public ISvdApi {
public:
    SvdSnapshotPtr current;

    bool load(const QString &, QString *) override { return false; }
    SvdSnapshotPtr snapshot() const override { return current; }
    DecodeOutcome decode(const QString &, const QString &, const QString &) const override
    {
        return {};
    }
    AddressOutcome lookupAddress(const QString &) const override { return {}; }
    DiffOutcome diff(const QString &, const QString &, const QString &,
                     const QString &) const override
    {
        return {};
    }
    void subscribe(ISvdListener *) override {}
    void unsubscribe(ISvdListener *) override {}
    void shutdown(double) override {}
};

} // namespace

class TestSvd : public QObject {
    Q_OBJECT

private slots:
    void parserInheritanceAndDerivedData();
    void fieldsSupportAllBitNotationsAndEnums();
    void dimArraysAreExpandedAndBounded();
    void addressLookupCoversRegistersAndBlocks();
    void decodeUsesEnumsAndReportsUnmappedBits();
    void diffListsChangedAndUnchangedFields();
    void parseIntegersAndFormatHex();
    void malformedInputIsReported();
    void serviceLoadsAndKeepsPreviousDeviceOnFailure();
    void paneShowsAReadySnapshot();
    void moduleIdentity();
};

void TestSvd::parserInheritanceAndDerivedData()
{
    const Device device = loadFixture();
    QCOMPARE(device.name, QStringLiteral("SYNTH"));
    QCOMPARE(device.schemaVersion, QStringLiteral("1.3"));
    QCOMPARE(device.addressUnitBits, 8);
    QCOMPARE(device.width, 32);
    QVERIFY(device.defaultSize.has_value());
    QCOMPARE(*device.defaultSize, 32);
    QCOMPARE(device.defaultAccess, QStringLiteral("read-write"));
    QCOMPARE(device.cpu.name, QStringLiteral("CM4"));
    QVERIFY(device.cpu.fpuPresent);
    QVERIFY(!device.cpu.mpuPresent);
    QCOMPARE(device.peripherals.size(), qsizetype(3));

    const Peripheral *gpioa = device.peripheralByName(QStringLiteral("GPIOA"));
    QVERIFY(gpioa != nullptr);
    QCOMPARE(gpioa->baseAddress, quint64(0x40020000));
    QCOMPARE(gpioa->registers.size(), qsizetype(18));
    QCOMPARE(gpioa->interrupts.size(), qsizetype(1));
    QCOMPARE(gpioa->interrupts.at(0).name, QStringLiteral("EXTI0"));

    const Register *moder = gpioa->registerByName(QStringLiteral("MODER"));
    QVERIFY(moder != nullptr);
    QCOMPARE(registerSizeBits(*moder), 32);
    QCOMPARE(moder->access, QStringLiteral("read-write"));
    QVERIFY(moder->resetValue.has_value());
    QCOMPARE(*moder->resetValue, quint64(0xA8000000));
    QCOMPARE(moder->fields.size(), qsizetype(3));
    QCOMPARE(fieldOf(moder, QStringLiteral("MODE1"))->access, QStringLiteral("read-write"));
    QCOMPARE(fieldOf(moder, QStringLiteral("LOCK"))->access, QStringLiteral("read-only"));

    const Register *idr = gpioa->registerByName(QStringLiteral("IDR"));
    QVERIFY(idr != nullptr);
    QCOMPARE(idr->access, QStringLiteral("read-only"));
    QCOMPARE(fieldOf(idr, QStringLiteral("IDR0"))->access, QStringLiteral("read-only"));

    const Register *alias = gpioa->registerByName(QStringLiteral("MODER_ALIAS"));
    QVERIFY(alias != nullptr);
    QCOMPARE(alias->derivedFrom, QStringLiteral("MODER"));
    QCOMPARE(alias->fields.size(), qsizetype(3));
    QVERIFY(alias->resetValue.has_value());
    QCOMPARE(*alias->resetValue, quint64(0xA8000000));
    QCOMPARE(alias->addressOffset, quint64(0x20));

    const Peripheral *gpiob = device.peripheralByName(QStringLiteral("GPIOB"));
    QVERIFY(gpiob != nullptr);
    QCOMPARE(gpiob->baseAddress, quint64(0x40020400));
    QCOMPARE(gpiob->registers.size(), qsizetype(18));
    QCOMPARE(gpiob->description, gpioa->description);
    QCOMPARE(gpiob->groupName, QStringLiteral("GPIO"));
    QCOMPARE(gpiob->interrupts.size(), qsizetype(1));
    QCOMPARE(gpiob->interrupts.at(0).name, QStringLiteral("EXTI1"));

    const Peripheral *empty = device.peripheralByName(QStringLiteral("EMPTY"));
    QVERIFY(empty != nullptr);
    QCOMPARE(empty->registers.size(), qsizetype(0));
    QCOMPARE(empty->addressBlocks.size(), qsizetype(1));
    QCOMPARE(empty->addressBlocks.at(0).size, quint64(0x20));
}

void TestSvd::fieldsSupportAllBitNotationsAndEnums()
{
    const Device device = loadFixture();
    const Register *moder = registerOf(device, QStringLiteral("GPIOA"), QStringLiteral("MODER"));
    QVERIFY(moder != nullptr);

    const Field *mode0 = fieldOf(moder, QStringLiteral("MODE0"));
    QVERIFY(mode0 != nullptr);
    QCOMPARE(mode0->lsb, 0);
    QCOMPARE(mode0->msb, 1);
    QCOMPARE(mode0->bitRangeText(), QStringLiteral("[1:0]"));
    QVERIFY(mode0->enumFor(1, false) != nullptr);
    QCOMPARE(mode0->enumFor(1, false)->name, QStringLiteral("Output"));
    QCOMPARE(mode0->enumFor(3, true)->name, QStringLiteral("Analog"));

    const Field *mode1 = fieldOf(moder, QStringLiteral("MODE1"));
    QVERIFY(mode1 != nullptr);
    QCOMPARE(mode1->lsb, 2);
    QCOMPARE(mode1->msb, 3);
    QCOMPARE(mode1->bitRangeText(), QStringLiteral("[3:2]"));

    const Field *lock = fieldOf(moder, QStringLiteral("LOCK"));
    QVERIFY(lock != nullptr);
    QCOMPARE(lock->lsb, 31);
    QCOMPARE(lock->msb, 31);
    QCOMPARE(lock->bitWidth(), 1);
    QCOMPARE(lock->bitRangeText(), QStringLiteral("31"));

    const Register *enumOnly =
        registerOf(device, QStringLiteral("GPIOA"), QStringLiteral("ENUM_ONLY"));
    QVERIFY(enumOnly != nullptr);
    const Field *mode = fieldOf(enumOnly, QStringLiteral("MODE"));
    QVERIFY(mode != nullptr);
    QCOMPARE(mode->enumFor(1, false)->name, QStringLiteral("R1"));
    QCOMPARE(mode->enumFor(1, true)->name, QStringLiteral("W1"));
    QVERIFY(mode->writeConstraint.has_value());
    QVERIFY(!mode->writeConstraint->useEnumeratedValues);
    QVERIFY(mode->writeConstraint->rangeMin.has_value());
    QVERIFY(mode->writeConstraint->rangeMax.has_value());
    QCOMPARE(*mode->writeConstraint->rangeMin, quint64(0));
    QCOMPARE(*mode->writeConstraint->rangeMax, quint64(3));

    const Register *won = registerOf(device, QStringLiteral("GPIOA"), QStringLiteral("WONLY"));
    QVERIFY(won != nullptr);
    const Field *cmd = fieldOf(won, QStringLiteral("CMD"));
    QVERIFY(cmd != nullptr);
    QCOMPARE(cmd->enumFor(1, false)->name, QStringLiteral("READ_ONE"));
    QCOMPARE(cmd->enumFor(1, true)->name, QStringLiteral("WRITE_ONE"));

    const Register *farr = registerOf(device, QStringLiteral("GPIOA"), QStringLiteral("FARR"));
    QVERIFY(farr != nullptr);
    QCOMPARE(farr->fields.size(), qsizetype(2));
    const Field *bit0 = fieldOf(farr, QStringLiteral("BIT0"));
    const Field *bit1 = fieldOf(farr, QStringLiteral("BIT1"));
    QVERIFY(bit0 != nullptr);
    QVERIFY(bit1 != nullptr);
    QCOMPARE(bit0->lsb, 0);
    QCOMPARE(bit0->msb, 3);
    QCOMPARE(bit1->lsb, 8);
    QCOMPARE(bit1->msb, 11);
}

void TestSvd::dimArraysAreExpandedAndBounded()
{
    const Device device = loadFixture();
    const Peripheral *gpioa = device.peripheralByName(QStringLiteral("GPIOA"));
    QVERIFY(gpioa != nullptr);

    const Register *odr0 = gpioa->registerByName(QStringLiteral("ODR[0]"));
    const Register *odr1 = gpioa->registerByName(QStringLiteral("ODR[1]"));
    QVERIFY(odr0 != nullptr);
    QVERIFY(odr1 != nullptr);
    QCOMPARE(odr0->addressOffset, quint64(0x30));
    QCOMPARE(odr1->addressOffset, quint64(0x34));
    QCOMPARE(odr0->fields.at(0).name, QStringLiteral("ODR0"));
    QCOMPARE(odr1->fields.at(0).name, QStringLiteral("ODR1"));
    QVERIFY(odr0->isArrayElement);
    QCOMPARE(odr0->arrayTotalCount, quint64(2));

    const Register *big0 = gpioa->registerByName(QStringLiteral("BIG[0]"));
    const Register *big5 = gpioa->registerByName(QStringLiteral("BIG[5]"));
    QVERIFY(big0 != nullptr);
    QVERIFY(big5 != nullptr);
    QVERIFY(gpioa->registerByName(QStringLiteral("BIG[6]")) == nullptr);
    QCOMPARE(big0->addressOffset, quint64(0x100));
    QCOMPARE(big5->addressOffset, quint64(0x114));
    QCOMPARE(big0->arrayTotalCount, quint64(6));
    QVERIFY(!big0->arrayTruncated);

    const Register *ch0 = gpioa->registerByName(QStringLiteral("CH0.CFG"));
    const Register *ch0val = gpioa->registerByName(QStringLiteral("CH0.SUB.VAL"));
    const Register *ch1 = gpioa->registerByName(QStringLiteral("CH1.CFG"));
    QVERIFY(ch0 != nullptr);
    QVERIFY(ch0val != nullptr);
    QVERIFY(ch1 != nullptr);
    QCOMPARE(ch0->addressOffset, quint64(0x200));
    QCOMPARE(ch0val->addressOffset, quint64(0x204));
    QCOMPARE(ch1->addressOffset, quint64(0x220));
    QCOMPARE(ch0->path, QStringLiteral("CH0.CFG"));
    QCOMPARE(registerSizeBits(*ch0val), 16);

    ParseOptions smallOptions;
    smallOptions.maxDimElements = 2;
    const Device small = loadFixture(smallOptions);
    const Peripheral *smallGpio = small.peripheralByName(QStringLiteral("GPIOA"));
    QVERIFY(smallGpio != nullptr);
    const Register *smallBig0 = smallGpio->registerByName(QStringLiteral("BIG[0]"));
    QVERIFY(smallBig0 != nullptr);
    QVERIFY(smallGpio->registerByName(QStringLiteral("BIG[1]")) != nullptr);
    QVERIFY(smallGpio->registerByName(QStringLiteral("BIG[2]")) == nullptr);
    QVERIFY(smallBig0->arrayTruncated);
    QCOMPARE(smallBig0->arrayTotalCount, quint64(6));
    QVERIFY(smallGpio->truncatedArrays.contains(QStringLiteral("BIG")));
    QVERIFY(smallGpio->truncatedArrayCount > 0);

    ParseOptions budgetOptions;
    budgetOptions.maxRegistersPerPeripheral = 3;
    const Device budget = loadFixture(budgetOptions);
    const Peripheral *budgetGpio = budget.peripheralByName(QStringLiteral("GPIOA"));
    QVERIFY(budgetGpio != nullptr);
    QCOMPARE(budgetGpio->registers.size(), qsizetype(3));
    QVERIFY(budgetGpio->truncatedArrayCount > 0);
    QVERIFY(!budgetGpio->truncatedArrays.isEmpty());

    ParseOptions fieldOptions;
    fieldOptions.maxFieldsPerRegister = 2;
    const Device fieldLimited = loadFixture(fieldOptions);
    const Register *fieldModer =
        registerOf(fieldLimited, QStringLiteral("GPIOA"), QStringLiteral("MODER"));
    QVERIFY(fieldModer != nullptr);
    QCOMPARE(fieldModer->fields.size(), qsizetype(2));
    QVERIFY(fieldModer->fieldsTruncated);
}

void TestSvd::addressLookupCoversRegistersAndBlocks()
{
    const Device device = loadFixture();

    const AddressOutcome moder = lookupAddress(device, QStringLiteral("0x40020000"));
    QVERIFY(moder.ok);
    QCOMPARE(moder.hits.size(), qsizetype(1));
    QCOMPARE(int(moder.hits.at(0).kind), int(AddressHitKind::Register));
    QCOMPARE(moder.hits.at(0).peripheral, QStringLiteral("GPIOA"));
    QCOMPARE(moder.hits.at(0).registerName, QStringLiteral("MODER"));
    QCOMPARE(moder.hits.at(0).offsetInRegister, 0);

    const AddressOutcome inRegister = lookupAddress(device, QStringLiteral("0x40020002"));
    QVERIFY(inRegister.ok);
    QCOMPARE(inRegister.hits.size(), qsizetype(1));
    QCOMPARE(inRegister.hits.at(0).offsetInRegister, 2);

    const AddressOutcome idr = lookupAddress(device, QStringLiteral("0x40020010"));
    QVERIFY(idr.ok);
    QCOMPARE(idr.hits.size(), qsizetype(1));
    QCOMPARE(idr.hits.at(0).registerName, QStringLiteral("IDR"));

    const AddressOutcome gpiob = lookupAddress(device, QStringLiteral("0x40020410"));
    QVERIFY(gpiob.ok);
    QCOMPARE(gpiob.hits.size(), qsizetype(1));
    QCOMPARE(gpiob.hits.at(0).peripheral, QStringLiteral("GPIOB"));
    QCOMPARE(gpiob.hits.at(0).registerName, QStringLiteral("IDR"));

    const AddressOutcome block = lookupAddress(device, QStringLiteral("0x40020004"));
    QVERIFY(block.ok);
    QVERIFY(block.withinAddressBlockOnly);
    QCOMPARE(block.hits.size(), qsizetype(1));
    QCOMPARE(int(block.hits.at(0).kind), int(AddressHitKind::AddressBlock));
    QCOMPARE(block.hits.at(0).peripheral, QStringLiteral("GPIOA"));
    QCOMPARE(block.hits.at(0).absoluteAddress, quint64(0x40020000));
    QCOMPARE(block.hits.at(0).blockSize, quint64(0x400));

    const AddressOutcome emptyBlock = lookupAddress(device, QStringLiteral("0x50000110"));
    QVERIFY(emptyBlock.ok);
    QVERIFY(emptyBlock.withinAddressBlockOnly);
    QCOMPARE(emptyBlock.hits.size(), qsizetype(1));
    QCOMPARE(emptyBlock.hits.at(0).peripheral, QStringLiteral("EMPTY"));
    QCOMPARE(emptyBlock.hits.at(0).absoluteAddress, quint64(0x50000100));

    const AddressOutcome missed = lookupAddress(device, QStringLiteral("0x60000000"));
    QVERIFY(missed.ok);
    QVERIFY(missed.hits.isEmpty());

    const AddressOutcome emptyText = lookupAddress(device, QStringLiteral("  "));
    QVERIFY(!emptyText.ok);
    QVERIFY(!emptyText.error.isEmpty());

    const AddressOutcome badText = lookupAddress(device, QStringLiteral("not-an-address"));
    QVERIFY(!badText.ok);
    QVERIFY(!badText.error.isEmpty());
}

void TestSvd::decodeUsesEnumsAndReportsUnmappedBits()
{
    const Device device = loadFixture();

    const DecodeOutcome decoded = decodeRegister(device, QStringLiteral("GPIOA"),
                                                 QStringLiteral("MODER"),
                                                 QStringLiteral("0x00000002"));
    QVERIFY(decoded.ok);
    const RegisterDecode &value = decoded.value;
    QCOMPARE(value.fields.size(), qsizetype(3));
    QCOMPARE(value.sizeBits, 32);
    QCOMPARE(value.absoluteAddress, quint64(0x40020000));
    QCOMPARE(value.valueHex, QStringLiteral("0x00000002"));
    const FieldDecode *mode0 = decodedField(value, QStringLiteral("MODE0"));
    QVERIFY(mode0 != nullptr);
    QCOMPARE(mode0->raw, quint64(2));
    QCOMPARE(mode0->meaning, QStringLiteral("Alternate"));
    QVERIFY(mode0->isSet);
    const FieldDecode *mode1 = decodedField(value, QStringLiteral("MODE1"));
    QVERIFY(mode1 != nullptr);
    QCOMPARE(mode1->raw, quint64(0));
    const FieldDecode *lock = decodedField(value, QStringLiteral("LOCK"));
    QVERIFY(lock != nullptr);
    QCOMPARE(lock->raw, quint64(0));
    QCOMPARE(value.unmappedMask, quint64(0x7FFFFFF0));
    QCOMPARE(value.unmappedValue, quint64(0));

    const DecodeOutcome binaries = decodeRegister(device, QStringLiteral("GPIOA"),
                                                  QStringLiteral("MODER"),
                                                  QStringLiteral("0b11"));
    QVERIFY(binaries.ok);
    QCOMPARE(binaries.value.fields.at(0).raw, quint64(3));
    QCOMPARE(binaries.value.fields.at(0).meaning, QStringLiteral("Analog"));

    const DecodeOutcome lockSet = decodeRegister(device, QStringLiteral("GPIOA"),
                                                 QStringLiteral("MODER"),
                                                 QStringLiteral("0x80000003"));
    QVERIFY(lockSet.ok);
    QCOMPARE(decodedField(lockSet.value, QStringLiteral("LOCK"))->raw, quint64(1));
    QCOMPARE(decodedField(lockSet.value, QStringLiteral("MODE0"))->meaning,
             QStringLiteral("Analog"));

    const DecodeOutcome idr = decodeRegister(device, QStringLiteral("GPIOA"),
                                             QStringLiteral("IDR"), QStringLiteral("0xFFFF"));
    QVERIFY(idr.ok);
    QCOMPARE(decodedField(idr.value, QStringLiteral("IDR0"))->raw, quint64(0xFFFF));

    const DecodeOutcome writeOnly = decodeRegister(device, QStringLiteral("GPIOA"),
                                                   QStringLiteral("WONLY"),
                                                   QStringLiteral("1"));
    QVERIFY(writeOnly.ok);
    QCOMPARE(decodedField(writeOnly.value, QStringLiteral("CMD"))->meaning,
             QStringLiteral("WRITE_ONE"));

    const DecodeOutcome readUsage = decodeRegister(device, QStringLiteral("GPIOA"),
                                                   QStringLiteral("ENUM_ONLY"),
                                                   QStringLiteral("1"));
    QVERIFY(readUsage.ok);
    QCOMPARE(decodedField(readUsage.value, QStringLiteral("MODE"))->meaning,
             QStringLiteral("R1"));

    const DecodeOutcome tooWide = decodeRegister(device, QStringLiteral("GPIOA"),
                                                 QStringLiteral("MODER"),
                                                 QStringLiteral("0x1FFFFFFFF"));
    QVERIFY(!tooWide.ok);
    QVERIFY(tooWide.error.contains(QStringLiteral("超出")));

    const DecodeOutcome badText = decodeRegister(device, QStringLiteral("GPIOA"),
                                                 QStringLiteral("MODER"),
                                                 QStringLiteral("zzz"));
    QVERIFY(!badText.ok);

    const DecodeOutcome emptyText = decodeRegister(device, QStringLiteral("GPIOA"),
                                                   QStringLiteral("MODER"), QString());
    QVERIFY(!emptyText.ok);

    const DecodeOutcome unknownRegister = decodeRegister(
        device, QStringLiteral("GPIOA"), QStringLiteral("NOPE"), QStringLiteral("0"));
    QVERIFY(!unknownRegister.ok);
    QVERIFY(unknownRegister.error.contains(QStringLiteral("NOPE")));
}

void TestSvd::diffListsChangedAndUnchangedFields()
{
    const Device device = loadFixture();

    const DiffOutcome outcome = compareRegisterValues(
        device, QStringLiteral("GPIOA"), QStringLiteral("MODER"), QStringLiteral("0x1"),
        QStringLiteral("0x80000003"));
    QVERIFY(outcome.ok);
    const ValueDiff &diff = outcome.value;
    QCOMPARE(diff.changed.size(), qsizetype(2));
    QCOMPARE(diff.unchanged.size(), qsizetype(1));
    QCOMPARE(diff.rawDiff, quint64(0x80000002));
    QCOMPARE(diff.unmappedDiff, quint64(0));
    QCOMPARE(diff.oldHex, QStringLiteral("0x00000001"));
    QCOMPARE(diff.newHex, QStringLiteral("0x80000003"));

    const FieldChange *mode0 = changedField(diff, QStringLiteral("MODE0"));
    QVERIFY(mode0 != nullptr);
    QCOMPARE(mode0->oldRaw, quint64(1));
    QCOMPARE(mode0->newRaw, quint64(3));
    QCOMPARE(mode0->oldMeaning, QStringLiteral("Output"));
    QCOMPARE(mode0->newMeaning, QStringLiteral("Analog"));
    const FieldChange *lock = changedField(diff, QStringLiteral("LOCK"));
    QVERIFY(lock != nullptr);
    QCOMPARE(lock->oldRaw, quint64(0));
    QCOMPARE(lock->newRaw, quint64(1));
    QVERIFY(sameField(diff, QStringLiteral("MODE1")) != nullptr);

    const DiffOutcome badOld = compareRegisterValues(
        device, QStringLiteral("GPIOA"), QStringLiteral("MODER"), QStringLiteral("zzz"),
        QStringLiteral("0x1"));
    QVERIFY(!badOld.ok);
    QVERIFY(badOld.error.contains(QStringLiteral("旧值")));

    const DiffOutcome badNew = compareRegisterValues(
        device, QStringLiteral("GPIOA"), QStringLiteral("MODER"), QStringLiteral("0x1"),
        QStringLiteral("0x1FFFFFFFF"));
    QVERIFY(!badNew.ok);
    QVERIFY(badNew.error.contains(QStringLiteral("新值")));
}

void TestSvd::parseIntegersAndFormatHex()
{
    QCOMPARE(parseSvdInteger(QStringLiteral("0x1F")).value(), quint64(31));
    QCOMPARE(parseSvdInteger(QStringLiteral("0b101")).value(), quint64(5));
    QCOMPARE(parseSvdInteger(QStringLiteral("010")).value(), quint64(10));
    QCOMPARE(parseSvdInteger(QStringLiteral("16#FF#")).value(), quint64(255));
    QCOMPARE(parseSvdInteger(QStringLiteral("2#0101#")).value(), quint64(5));
    QVERIFY(!parseSvdInteger(QStringLiteral("")).has_value());
    QVERIFY(!parseSvdInteger(QStringLiteral("-1")).has_value());
    QVERIFY(!parseSvdInteger(QStringLiteral("nope")).has_value());
    QCOMPARE(formatHexValue(0x1F, 32), QStringLiteral("0x0000001F"));
    QCOMPARE(formatHexValue(1, 0), QStringLiteral("0x1"));
}

void TestSvd::malformedInputIsReported()
{
    const auto expectFailure = [](const QByteArray &xml, const QString &needle) {
        try {
            parseSvd(xml);
            QFAIL("parseSvd accepted malformed input");
        } catch (const SvdParseError &error) {
            QVERIFY2(error.message().contains(needle),
                     qPrintable(QStringLiteral("message “%1” does not contain “%2”")
                                    .arg(error.message(), needle)));
        }
    };

    expectFailure(QByteArray(), QStringLiteral("为空"));
    expectFailure(QByteArrayLiteral("<device><name>X</name>"), QStringLiteral("XML"));
    expectFailure(QByteArrayLiteral("<notDevice/>"), QStringLiteral("根元素"));
    expectFailure(QByteArrayLiteral("<!DOCTYPE device><device><name>X</name></device>"),
                  QStringLiteral("DTD"));
    expectFailure(
        QByteArrayLiteral("<device><name>T</name><peripherals><peripheral><name>P</name>"
                          "<baseAddress>0</baseAddress><registers><register><name>R</name>"
                          "<addressOffset>0</addressOffset><fields><field><name>F</name>"
                          "<bitRange>[1]</bitRange></field></fields></register></registers>"
                          "</peripheral></peripherals></device>"),
        QStringLiteral("bitRange"));
    expectFailure(
        QByteArrayLiteral("<device><name>T</name><peripherals><peripheral><name>P</name>"
                          "<baseAddress>0</baseAddress><registers><register><name>R</name>"
                          "<addressOffset>0</addressOffset><fields><field><name>F</name>"
                          "<msb>0</msb><lsb>1</lsb></field></fields></register></registers>"
                          "</peripheral></peripherals></device>"),
        QStringLiteral("位范围"));
    expectFailure(
        QByteArrayLiteral("<device><name>T</name><peripherals><peripheral><name>P</name>"
                          "<baseAddress>0</baseAddress><registers><register><name>R</name>"
                          "<addressOffset>0</addressOffset><dim>2</dim></register>"
                          "</registers></peripheral></peripherals></device>"),
        QStringLiteral("dimIncrement"));
    expectFailure(
        QByteArrayLiteral("<device><name>T</name><peripherals><peripheral><name>P</name>"
                          "<baseAddress>0</baseAddress><registers><register><name>R</name>"
                          "<addressOffset>0</addressOffset><dim>2</dim><dimIncrement>4"
                          "</dimIncrement><dimIndex>0-2</dimIndex></register></registers>"
                          "</peripheral></peripherals></device>"),
        QStringLiteral("dimIndex"));
    expectFailure(
        QByteArrayLiteral("<device><name>T</name><peripherals><peripheral derivedFrom=\"NOPE\">"
                          "<name>P</name><baseAddress>0</baseAddress></peripheral>"
                          "</peripherals></device>"),
        QStringLiteral("derivedFrom"));
    expectFailure(
        QByteArrayLiteral("<device><name>T</name><peripherals>"
                          "<peripheral derivedFrom=\"B\"><name>A</name><baseAddress>0"
                          "</baseAddress></peripheral>"
                          "<peripheral derivedFrom=\"A\"><name>B</name><baseAddress>0"
                          "</baseAddress></peripheral>"
                          "</peripherals></device>"),
        QStringLiteral("循环"));
}

void TestSvd::serviceLoadsAndKeepsPreviousDeviceOnFailure()
{
    auto loader = std::make_unique<FakeLoader>();
    FakeLoader *raw = loader.get();
    raw->data = fixtureBytes();
    SvdService service(std::move(loader));

    QVERIFY(service.snapshot() != nullptr);
    QVERIFY(service.snapshot()->state == SvdSnapshot::State::Empty);

    QString error;
    QVERIFY(service.load(QStringLiteral("memory.svd"), &error));
    QTRY_VERIFY_WITH_TIMEOUT(service.snapshot()->state == SvdSnapshot::State::Ready, 5000);
    const SvdSnapshotPtr ready = service.snapshot();
    QVERIFY(ready->device != nullptr);
    QCOMPARE(ready->device->name, QStringLiteral("SYNTH"));
    QCOMPARE(ready->peripheralCount, 3);
    QCOMPARE(ready->registerCount, 36);

    const DecodeOutcome decoded =
        service.decode(QStringLiteral("GPIOA"), QStringLiteral("MODER"), QStringLiteral("0x2"));
    QVERIFY(decoded.ok);

    raw->error = QStringLiteral("模拟读取失败");
    QVERIFY(service.load(QStringLiteral("broken.svd"), &error));
    QTRY_VERIFY_WITH_TIMEOUT(service.snapshot()->state == SvdSnapshot::State::Error, 5000);
    const SvdSnapshotPtr failed = service.snapshot();
    QVERIFY(failed->error.contains(QStringLiteral("模拟读取失败")));
    QVERIFY(failed->device != nullptr); // the previous device stays usable

    service.shutdown();
    QVERIFY(!service.load(QStringLiteral("after-shutdown.svd"), &error));
    QVERIFY(error.contains(QStringLiteral("已关闭")));
}

void TestSvd::paneShowsAReadySnapshot()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ::Settings settings(directory.filePath(QStringLiteral("egt-svd.ini")));

    FakeSvdApi api;
    SvdPane pane(api, &settings);

    auto device = std::make_shared<Device>(loadFixture());
    auto snapshot = std::make_shared<SvdSnapshot>();
    snapshot->state = SvdSnapshot::State::Ready;
    snapshot->sourcePath = QStringLiteral("/tmp/synthetic.svd");
    snapshot->device = device;
    snapshot->peripheralCount = device->peripherals.size();
    snapshot->registerCount = device->registerCount();
    snapshot->fieldCount = device->fieldCount();
    pane.applySnapshot(snapshot);

    QCOMPARE(pane.peripheralTree()->topLevelItemCount(), 3);
    QVERIFY(pane.registerTable()->rowCount() > 0);
    QVERIFY(pane.fieldTable()->rowCount() > 0);
    QVERIFY(pane.decodeInput()->text().startsWith(QStringLiteral("0x")));
    QVERIFY(pane.statusText().contains(QStringLiteral("SYNTH")));
    QCOMPARE(settings.stringValue(QStringLiteral("svd/lastPath")),
             QStringLiteral("/tmp/synthetic.svd"));
}

void TestSvd::moduleIdentity()
{
    const std::unique_ptr<egt::IToolModule> module = egt::createSvdModule();
    QVERIFY(module != nullptr);
    QCOMPARE(module->id(), QStringLiteral("svd"));
    QCOMPARE(module->title(), QStringLiteral("SVD 寄存器"));
    QCOMPARE(module->glyph(), QStringLiteral("寄"));
}

QTEST_MAIN(TestSvd)
#include "tst_svd.moc"
