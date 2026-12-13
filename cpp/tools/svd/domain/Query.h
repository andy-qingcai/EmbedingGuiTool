#pragma once

#include "tools/svd/domain/Model.h"

#include <QString>
#include <QVector>

#include <optional>

namespace egt::svd {

int registerSizeBits(const Register &reg);
int registerSizeBytes(const Register &reg);

struct FieldDecode {
    QString name;
    QString bits;
    quint64 raw = 0;
    QString hex;
    QString binary;
    bool isSet = false;
    QString meaning;
    QString meaningDescription;
};

struct RegisterDecode {
    QString peripheral;
    QString registerName;
    quint64 absoluteAddress = 0;
    int sizeBits = 32;
    quint64 value = 0;
    QString valueHex;
    QString access;
    /// "read" or "write"; enumeratedValues are looked up with this precedence.
    QString usage;
    QVector<FieldDecode> fields;
    quint64 unmappedMask = 0;
    quint64 unmappedValue = 0;
};

struct FieldChange {
    QString name;
    QString bits;
    quint64 oldRaw = 0;
    quint64 newRaw = 0;
    QString oldMeaning;
    QString newMeaning;
};

struct FieldSame {
    QString name;
    QString bits;
    quint64 value = 0;
};

struct ValueDiff {
    QString peripheral;
    QString registerName;
    quint64 oldValue = 0;
    quint64 newValue = 0;
    QString oldHex;
    QString newHex;
    QVector<FieldChange> changed;
    QVector<FieldSame> unchanged;
    quint64 rawDiff = 0;
    quint64 unmappedDiff = 0;
};

enum class AddressHitKind {
    Register,
    AddressBlock,
};

struct AddressHit {
    AddressHitKind kind = AddressHitKind::Register;
    QString peripheral;
    QString registerName;
    quint64 absoluteAddress = 0;
    int offsetInRegister = 0;
    int registerSizeBits = 0;
    quint64 blockSize = 0;
    QString blockUsage;
    QString note;
};

struct DecodeOutcome {
    bool ok = false;
    QString error;
    RegisterDecode value;
};

struct AddressOutcome {
    bool ok = false;
    QString error;
    QVector<AddressHit> hits;
    bool withinAddressBlockOnly = false;
};

struct DiffOutcome {
    bool ok = false;
    QString error;
    ValueDiff value;
};

/// Decode `valueText` against one register of `device`. Accepts the same
/// integer spellings as parseSvdInteger (hex, binary, decimal, VHDL).
DecodeOutcome decodeRegister(const Device &device, const QString &peripheralName,
                             const QString &registerName, const QString &valueText);

/// Reverse lookup: exact register intervals first; when none matches, the
/// peripheral address blocks that contain the address.
AddressOutcome lookupAddress(const Device &device, const QString &addressText);

/// Field-level diff of two values of the same register.
DiffOutcome compareRegisterValues(const Device &device, const QString &peripheralName,
                                  const QString &registerName, const QString &oldText,
                                  const QString &newText);

/// Parse a user-entered register value and validate it against the width.
std::optional<quint64> parseRegisterValue(const QString &text, const Register &reg,
                                          QString *error);

} // namespace egt::svd
