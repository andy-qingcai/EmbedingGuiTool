#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>
#include <optional>

namespace egt::svd {

struct EnumeratedValue {
    QString name;
    std::optional<quint64> value;
    QString description;
    bool isDefault = false;
};

/// The two forms of <writeConstraint> SVD defines.
struct WriteConstraint {
    bool useEnumeratedValues = false;
    std::optional<quint64> rangeMin;
    std::optional<quint64> rangeMax;
};

struct Field {
    QString name;
    /// Least and most significant bit, both inclusive. A single-bit field has
    /// lsb == msb.
    int lsb = 0;
    int msb = 0;
    QString description;
    /// Resolved against the register, peripheral and device defaults.
    QString access;
    QVector<EnumeratedValue> readValues;
    QVector<EnumeratedValue> writeValues;
    std::optional<WriteConstraint> writeConstraint;

    /// True when this element came from a dim array that hit the expansion cap.
    bool arrayTruncated = false;
    /// Declared dim of the array this element came from (0 for scalars).
    quint64 arrayTotalCount = 0;

    int bitWidth() const { return msb - lsb + 1; }

    /// Bits covered by this field. Clamped to the 64-bit value representation.
    quint64 mask() const
    {
        if (lsb < 0 || lsb >= 64) {
            return 0;
        }
        const int width = qMin(bitWidth(), 64 - lsb);
        if (width <= 0) {
            return 0;
        }
        if (width >= 64) {
            return ~quint64(0);
        }
        return ((quint64(1) << width) - 1) << lsb;
    }

    QString bitRangeText() const
    {
        if (lsb == msb) {
            return QString::number(lsb);
        }
        return QStringLiteral("[%1:%2]").arg(msb).arg(lsb);
    }

    /// Look in the usage-specific set first, then fall back to the other one:
    /// vendor files frequently declare only one of the two sets.
    const EnumeratedValue *enumFor(quint64 value, bool writeUsage) const
    {
        const QVector<EnumeratedValue> &primary = writeUsage ? writeValues : readValues;
        const QVector<EnumeratedValue> &secondary = writeUsage ? readValues : writeValues;
        for (const EnumeratedValue &item : primary) {
            if (item.value.has_value() && *item.value == value) {
                return &item;
            }
        }
        for (const EnumeratedValue &item : secondary) {
            if (item.value.has_value() && *item.value == value) {
                return &item;
            }
        }
        return nullptr;
    }
};

struct Register {
    /// Lookup key. Registers inside a cluster carry the flattened path here
    /// ("BANK[0].VALUE"), matching `path`.
    QString name;
    quint64 addressOffset = 0;
    QString description;
    /// Bits, not bytes.
    std::optional<int> size;
    QString access;
    std::optional<quint64> resetValue;
    std::optional<quint64> resetMask;
    QVector<Field> fields;

    bool isArrayElement = false;
    /// The <name> template the element came from, e.g. "CH[%s]".
    QString arrayName;
    /// Expanded dimIndex of this element, e.g. "0" or "A".
    QString arrayIndex;
    bool arrayTruncated = false;
    quint64 arrayTotalCount = 0;
    /// Set when the per-register field budget stopped the expansion.
    bool fieldsTruncated = false;
    /// Cluster path prefix, e.g. "BANK[0]."; empty for top-level registers.
    QString path;
    /// Provenance from the SVD attribute; kept for the detail view.
    QString derivedFrom;

    const Field *fieldByName(const QString &fieldName) const
    {
        for (const Field &field : fields) {
            if (field.name == fieldName) {
                return &field;
            }
        }
        return nullptr;
    }
};

struct Interrupt {
    QString name;
    quint64 value = 0;
    QString description;
};

struct AddressBlock {
    quint64 offset = 0;
    quint64 size = 0;
    QString usage = QStringLiteral("registers");
};

struct Peripheral {
    QString name;
    quint64 baseAddress = 0;
    QString description;
    QString groupName;
    QString version;
    QString alternatePeripheral;
    QString derivedFrom;
    QVector<Interrupt> interrupts;
    QVector<AddressBlock> addressBlocks;
    QVector<Register> registers;

    std::optional<int> defaultSize;
    QString defaultAccess;
    std::optional<quint64> defaultResetValue;
    std::optional<quint64> defaultResetMask;

    /// Array templates whose expansion was cut by a limit.
    QStringList truncatedArrays;
    quint64 truncatedArrayCount = 0;

    const Register *registerByName(const QString &registerName) const
    {
        for (const Register &reg : registers) {
            if (reg.name == registerName || (!reg.path.isEmpty() && reg.path == registerName)) {
                return &reg;
            }
        }
        return nullptr;
    }
};

struct Cpu {
    QString name;
    QString revision;
    QString endian;
    bool mpuPresent = false;
    bool fpuPresent = false;
    int nvicPrioBits = 0;
    std::optional<quint64> deviceNumInterrupts;
};

struct Device {
    QString name;
    QString description;
    QString vendor;
    QString vendorId;
    QString series;
    QString version;
    QString schemaVersion;
    int addressUnitBits = 8;
    int width = 32;

    std::optional<int> defaultSize;
    QString defaultAccess;
    std::optional<quint64> defaultResetValue;
    std::optional<quint64> defaultResetMask;

    Cpu cpu;
    QVector<Peripheral> peripherals;
    QString sourcePath;
    QStringList truncatedArrays;
    quint64 truncatedArrayCount = 0;

    const Peripheral *peripheralByName(const QString &peripheralName) const
    {
        for (const Peripheral &peripheral : peripherals) {
            if (peripheral.name == peripheralName) {
                return &peripheral;
            }
        }
        return nullptr;
    }

    int registerCount() const
    {
        int count = 0;
        for (const Peripheral &peripheral : peripherals) {
            count += peripheral.registers.size();
        }
        return count;
    }

    int fieldCount() const
    {
        int count = 0;
        for (const Peripheral &peripheral : peripherals) {
            for (const Register &reg : peripheral.registers) {
                count += reg.fields.size();
            }
        }
        return count;
    }
};

using DevicePtr = std::shared_ptr<const Device>;

} // namespace egt::svd
