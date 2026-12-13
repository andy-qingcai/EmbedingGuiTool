#include "tools/svd/domain/Query.h"

#include "tools/svd/domain/Numbers.h"

#include <algorithm>
#include <limits>

namespace egt::svd {
namespace {

quint64 widthMask(int bits)
{
    if (bits >= 64) {
        return ~quint64(0);
    }
    if (bits <= 0) {
        return 0;
    }
    return (quint64(1) << bits) - 1;
}

const Peripheral *findPeripheral(const Device &device, const QString &name)
{
    return device.peripheralByName(name);
}

const Register *findRegisterIn(const Device &device, const QString &peripheralName,
                               const QString &registerName)
{
    const Peripheral *peripheral = device.peripheralByName(peripheralName);
    return peripheral == nullptr ? nullptr : peripheral->registerByName(registerName);
}

QVector<const Field *> sortedFields(const Register &reg)
{
    QVector<const Field *> fields;
    fields.reserve(reg.fields.size());
    for (const Field &field : reg.fields) {
        fields.append(&field);
    }
    std::sort(fields.begin(), fields.end(), [](const Field *left, const Field *right) {
        return left->lsb < right->lsb;
    });
    return fields;
}

bool isWriteOnly(const Register &reg)
{
    return reg.access.compare(QStringLiteral("write-only"), Qt::CaseInsensitive) == 0;
}

QString binaryOf(quint64 value, int bits)
{
    return QString::number(value, 2).rightJustified(bits, QLatin1Char('0'));
}

RegisterDecode decodeValue(const Peripheral &peripheral, const Register &reg, quint64 value,
                           bool writeUsage)
{
    RegisterDecode result;
    result.peripheral = peripheral.name;
    result.registerName = reg.name;
    result.absoluteAddress = peripheral.baseAddress + reg.addressOffset;
    result.sizeBits = registerSizeBits(reg);
    result.value = value;
    result.valueHex = formatHexValue(value, result.sizeBits);
    result.access = reg.access;
    result.usage = writeUsage ? QStringLiteral("write") : QStringLiteral("read");

    const QVector<const Field *> fields = sortedFields(reg);
    quint64 covered = 0;
    for (const Field *field : fields) {
        covered |= field->mask();
        if (field->lsb >= 64 || field->bitWidth() > 64) {
            // A field wider than the 64-bit value representation is malformed
            // for this tool; count it as fully unmapped instead of guessing.
            continue;
        }
        const quint64 raw = (value >> field->lsb) & widthMask(field->bitWidth());
        FieldDecode decoded;
        decoded.name = field->name;
        decoded.bits = field->bitRangeText();
        decoded.raw = raw;
        decoded.hex = formatHexValue(raw, field->bitWidth());
        decoded.binary = binaryOf(raw, field->bitWidth());
        decoded.isSet = raw != 0;
        if (const EnumeratedValue *meaning = field->enumFor(raw, writeUsage)) {
            decoded.meaning = meaning->name;
            decoded.meaningDescription = meaning->description;
        }
        result.fields.append(decoded);
    }

    const quint64 registerMask = widthMask(result.sizeBits);
    result.unmappedMask = registerMask & ~covered;
    result.unmappedValue = value & result.unmappedMask;
    return result;
}

QString valueLabel(const QString &prefix, const QString &error)
{
    return QStringLiteral("%1：%2").arg(prefix, error);
}

} // namespace

int registerSizeBits(const Register &reg)
{
    return reg.size.value_or(32);
}

int registerSizeBytes(const Register &reg)
{
    const int bits = registerSizeBits(reg);
    if (bits >= 8) {
        return bits / 8;
    }
    return 4; // ARM peripheral default for malformed/omitted sizes
}

std::optional<quint64> parseRegisterValue(const QString &text, const Register &reg,
                                          QString *error)
{
    if (error != nullptr) {
        error->clear();
    }
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("请输入寄存器值");
        }
        return std::nullopt;
    }
    QString parseError;
    const std::optional<quint64> value = parseSvdInteger(trimmed, &parseError);
    if (!value.has_value()) {
        if (error != nullptr) {
            *error = parseError;
        }
        return std::nullopt;
    }
    const int bits = registerSizeBits(reg);
    if (bits > 64) {
        if (error != nullptr) {
            *error = QStringLiteral("寄存器宽度为 %1 位，超过 64 位，暂不支持值解码").arg(bits);
        }
        return std::nullopt;
    }
    if (*value > widthMask(bits)) {
        if (error != nullptr) {
            *error = QStringLiteral("值 %1 超出 %2 位寄存器的范围（掩码 %3）")
                         .arg(formatHexValue(*value, bits))
                         .arg(bits)
                         .arg(formatHexValue(widthMask(bits), bits));
        }
        return std::nullopt;
    }
    return value;
}

DecodeOutcome decodeRegister(const Device &device, const QString &peripheralName,
                             const QString &registerName, const QString &valueText)
{
    DecodeOutcome outcome;
    const Peripheral *peripheral = findPeripheral(device, peripheralName);
    if (peripheral == nullptr) {
        outcome.error = QStringLiteral("找不到外设“%1”").arg(peripheralName);
        return outcome;
    }
    const Register *reg = peripheral->registerByName(registerName);
    if (reg == nullptr) {
        outcome.error =
            QStringLiteral("外设“%1”中找不到寄存器“%2”").arg(peripheralName, registerName);
        return outcome;
    }
    QString valueError;
    const std::optional<quint64> value = parseRegisterValue(valueText, *reg, &valueError);
    if (!value.has_value()) {
        outcome.error = valueError;
        return outcome;
    }
    outcome.value = decodeValue(*peripheral, *reg, *value, isWriteOnly(*reg));
    outcome.ok = true;
    return outcome;
}

AddressOutcome lookupAddress(const Device &device, const QString &addressText)
{
    AddressOutcome outcome;
    const QString trimmed = addressText.trimmed();
    if (trimmed.isEmpty()) {
        outcome.error = QStringLiteral("请输入要查找的地址");
        return outcome;
    }
    QString parseError;
    const std::optional<quint64> address = parseSvdInteger(trimmed, &parseError);
    if (!address.has_value()) {
        outcome.error = parseError;
        return outcome;
    }

    for (const Peripheral &peripheral : device.peripherals) {
        for (const Register &reg : peripheral.registers) {
            const quint64 start = peripheral.baseAddress + reg.addressOffset;
            const quint64 size = quint64(registerSizeBytes(reg));
            if (*address >= start && *address < start + size) {
                AddressHit hit;
                hit.kind = AddressHitKind::Register;
                hit.peripheral = peripheral.name;
                hit.registerName = reg.name;
                hit.absoluteAddress = start;
                hit.offsetInRegister = int(*address - start);
                hit.registerSizeBits = registerSizeBits(reg);
                outcome.hits.append(hit);
            }
        }
    }
    if (!outcome.hits.isEmpty()) {
        outcome.ok = true;
        return outcome;
    }

    for (const Peripheral &peripheral : device.peripherals) {
        for (const AddressBlock &block : peripheral.addressBlocks) {
            const quint64 start = peripheral.baseAddress + block.offset;
            if (block.size == 0) {
                continue;
            }
            if (*address >= start && *address < start + block.size) {
                AddressHit hit;
                hit.kind = AddressHitKind::AddressBlock;
                hit.peripheral = peripheral.name;
                hit.absoluteAddress = start;
                hit.blockSize = block.size;
                hit.blockUsage = block.usage;
                hit.note = QStringLiteral("地址位于该外设的地址块内，但没有命中已知寄存器");
                outcome.hits.append(hit);
            }
        }
    }
    outcome.withinAddressBlockOnly = !outcome.hits.isEmpty();
    outcome.ok = true;
    return outcome;
}

DiffOutcome compareRegisterValues(const Device &device, const QString &peripheralName,
                                  const QString &registerName, const QString &oldText,
                                  const QString &newText)
{
    DiffOutcome outcome;
    const Peripheral *peripheral = findPeripheral(device, peripheralName);
    if (peripheral == nullptr) {
        outcome.error = QStringLiteral("找不到外设“%1”").arg(peripheralName);
        return outcome;
    }
    const Register *reg = peripheral->registerByName(registerName);
    if (reg == nullptr) {
        outcome.error =
            QStringLiteral("外设“%1”中找不到寄存器“%2”").arg(peripheralName, registerName);
        return outcome;
    }

    QString oldError;
    const std::optional<quint64> oldValue = parseRegisterValue(oldText, *reg, &oldError);
    if (!oldValue.has_value()) {
        outcome.error = valueLabel(QStringLiteral("旧值"), oldError);
        return outcome;
    }
    QString newError;
    const std::optional<quint64> newValue = parseRegisterValue(newText, *reg, &newError);
    if (!newValue.has_value()) {
        outcome.error = valueLabel(QStringLiteral("新值"), newError);
        return outcome;
    }

    const bool writeUsage = isWriteOnly(*reg);
    ValueDiff diff;
    diff.peripheral = peripheral->name;
    diff.registerName = reg->name;
    diff.oldValue = *oldValue;
    diff.newValue = *newValue;
    diff.oldHex = formatHexValue(*oldValue, registerSizeBits(*reg));
    diff.newHex = formatHexValue(*newValue, registerSizeBits(*reg));
    diff.rawDiff = *oldValue ^ *newValue;

    quint64 covered = 0;
    for (const Field *field : sortedFields(*reg)) {
        covered |= field->mask();
        if (field->lsb >= 64 || field->bitWidth() > 64) {
            continue;
        }
        const quint64 oldRaw = (*oldValue >> field->lsb) & widthMask(field->bitWidth());
        const quint64 newRaw = (*newValue >> field->lsb) & widthMask(field->bitWidth());
        if (oldRaw == newRaw) {
            FieldSame same;
            same.name = field->name;
            same.bits = field->bitRangeText();
            same.value = oldRaw;
            diff.unchanged.append(same);
        } else {
            FieldChange change;
            change.name = field->name;
            change.bits = field->bitRangeText();
            change.oldRaw = oldRaw;
            change.newRaw = newRaw;
            if (const EnumeratedValue *meaning = field->enumFor(oldRaw, writeUsage)) {
                change.oldMeaning = meaning->name;
            }
            if (const EnumeratedValue *meaning = field->enumFor(newRaw, writeUsage)) {
                change.newMeaning = meaning->name;
            }
            diff.changed.append(change);
        }
    }
    const quint64 registerMask = widthMask(registerSizeBits(*reg));
    diff.unmappedDiff = diff.rawDiff & (registerMask & ~covered);

    outcome.value = diff;
    outcome.ok = true;
    return outcome;
}

} // namespace egt::svd
