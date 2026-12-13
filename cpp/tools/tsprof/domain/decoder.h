#pragma once

#include "tools/tsprof/domain/models.h"

#include <QByteArray>
#include <QString>

#include <functional>

namespace egt::tsprof {

/// Bounds applied before and while decoding. The file reader enforces the byte
/// cap; the decoder stops at the record and anomaly caps and says so.
struct DecodeLimits {
    qint64 maxBytes = 64LL << 20;
    quint64 maxRecords = 2'000'000;
    int maxAnomalies = 10'000;
    /// Optional cooperative cancellation, polled every 4096 frames.
    std::function<bool()> cancelled;
};

/// Decode outcome. `ok` means the session header was valid; a malformed header
/// leaves `ok == false` and `trace` empty. A valid header with a truncated or
/// damaged record stream keeps every successfully decoded record, sets
/// `trace.truncated`, and puts the reason in `trace.decodeError`.
struct DecodeResult {
    bool ok = false;
    QString error;
    Trace trace;
};

/// Decode a whole TSTRP v2 byte stream.
///
/// The stream must start with the session header (no leading noise). Corrupt
/// frames trigger a rollback to the most recent SEQ anchor and a sliding
/// resynchronization; records discarded by the rollback are counted as
/// transport loss, because they cannot be trusted any more.
DecodeResult decodeTrace(const QByteArray &data, const DecodeLimits &limits = {});

} // namespace egt::tsprof
