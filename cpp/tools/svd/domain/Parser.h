#pragma once

#include "tools/svd/domain/Model.h"

#include <QByteArray>

#include <exception>

namespace egt::svd {

/// Per-array-node cap on expanded dim elements. Real vendor files contain
/// pathological arrays (a USB FIFO window with dim=32768 and many inner
/// registers); a query tool has no use for millions of identical leaves.
inline constexpr int kMaxDimElements = 4096;
/// Per-peripheral leaf-register budget, shared by clusters and arrays.
inline constexpr int kMaxRegistersPerPeripheral = 32768;
/// Per-register field budget (a dim field array can otherwise explode).
inline constexpr int kMaxFieldsPerRegister = 4096;
/// Generic XML guards so a malformed/hostile file cannot exhaust memory.
inline constexpr int kMaxXmlNodes = 1000000;
inline constexpr int kMaxXmlDepth = 64;
inline constexpr int kMaxClusterDepth = 16;

struct ParseOptions {
    int maxDimElements = kMaxDimElements;
    int maxRegistersPerPeripheral = kMaxRegistersPerPeripheral;
    int maxFieldsPerRegister = kMaxFieldsPerRegister;
    int maxXmlNodes = kMaxXmlNodes;
    int maxXmlDepth = kMaxXmlDepth;
    int maxClusterDepth = kMaxClusterDepth;
};

/// Structurally broken or non-SVD input. The message is user-facing.
class SvdParseError final : public std::exception {
public:
    explicit SvdParseError(QString message);
    ~SvdParseError() override = default;

    const QString &message() const noexcept { return m_message; }
    const char *what() const noexcept override;

private:
    QString m_message;
    mutable QByteArray m_utf8;
};

/// Parse CMSIS-SVD XML held in memory. This function performs no I/O; the
/// infrastructure layer reads the file.
///
/// Supported subset: device/peripheral/register property inheritance
/// (device -> peripheral -> register -> field), peripheral and register
/// derivedFrom, register/field dim arrays with dimIndex, flattened clusters,
/// all three bit-range notations, enumeratedValues and writeConstraint.
/// Default XML namespaces are stripped by using local element names.
///
/// Expansion is bounded by `options`; truncated arrays are marked on the
/// model (`arrayTruncated`, `arrayTotalCount`, `truncatedArrays`) instead of
/// silently growing.
Device parseSvd(const QByteArray &xml, ParseOptions options = {});

} // namespace egt::svd
