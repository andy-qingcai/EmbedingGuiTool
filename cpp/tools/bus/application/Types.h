#pragma once

#include "tools/bus/domain/Csv.h"
#include "tools/bus/domain/DecodeConfig.h"
#include "tools/bus/domain/Decoder.h"
#include "tools/bus/domain/Event.h"
#include "tools/bus/domain/Import.h"

#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>

namespace egt::bus {

enum class BusState { Idle, Loading, Decoding, Ready, Error };

inline bool isBusy(BusState state)
{
    return state == BusState::Loading || state == BusState::Decoding;
}

/// What a decode request carries across the facade. Kept as a named DTO so the
/// display never needs to know how the worker stores its job.
struct BusDecodeRequest {
    BusDecodeConfig config;
};

/// Immutable view of the bus analysis session at one moment.
///
/// `format`, `channelNames`, `rows`, `transitions` and the time range describe
/// the loaded capture; `events` and `stats` describe the last successful
/// decode. A failed load or decode keeps the previous data on screen and
/// explains the failure in `error`; `notice` carries a non-fatal remark
/// (header-only input, VCD fallbacks, truncated event list). The event vector
/// is bounded by the service; `totalEvents` is the full count when events had
/// to be cut.
struct BusSnapshot {
    quint64 revision = 0;
    BusState state = BusState::Idle;
    QString path;
    QString pendingPath;
    qint64 fileSize = 0;
    CaptureFormat format = CaptureFormat::Csv;
    QStringList channelNames;
    int rows = 0;
    int transitions = 0;
    double startTime = 0.0;
    double endTime = 0.0;
    BusProtocol protocol = BusProtocol::Uart;
    QVector<BusEvent> events;
    int totalEvents = 0;
    DecodeStats stats;
    bool eventsTruncated = false;
    QString error;
    QString notice;
};

using BusSnapshotPtr = std::shared_ptr<const BusSnapshot>;

struct BusLimits {
    qint64 maxFileBytes = kMaxFileBytes;
    int maxChannels = kMaxChannels;
    int maxRows = kMaxRows;
    int maxTransitions = kMaxTransitions;
    int maxEvents = kMaxEvents;
};

} // namespace egt::bus

Q_DECLARE_METATYPE(egt::bus::BusSnapshotPtr)
