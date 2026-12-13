#pragma once

#include "tools/svd/domain/Model.h"

#include <QString>
#include <QStringList>

#include <memory>

namespace egt::svd {

/// Immutable view of the SVD session at one moment.
///
/// On a failed load the last successfully parsed device stays in `device` (so
/// tables remain usable); `error` says what failed and `state` is Error.
struct SvdSnapshot {
    enum class State {
        Empty,
        Loading,
        Ready,
        Error,
    };

    quint64 revision = 0;
    State state = State::Empty;
    QString sourcePath;
    QString pendingPath;
    QString error;
    DevicePtr device;

    int peripheralCount = 0;
    int registerCount = 0;
    int fieldCount = 0;

    /// First few array templates cut by an expansion limit; the full count is
    /// in `truncatedArrayCount`.
    QStringList truncatedArrays;
    quint64 truncatedArrayCount = 0;
};

using SvdSnapshotPtr = std::shared_ptr<const SvdSnapshot>;

/// Result of one asynchronous load, handed from the worker to the service.
struct SvdLoadOutcome {
    quint64 generation = 0;
    bool ok = false;
    DevicePtr device;
    QString path;
    QString error;
};

} // namespace egt::svd
