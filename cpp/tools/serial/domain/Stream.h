#pragma once

#include <QByteArray>
#include <QList>
#include <QMetaType>
#include <QString>

#include <chrono>

namespace egt::serial {

enum class Direction { Rx, Tx, Sys };

enum class RecordKind { Data, Line, Frame, Notice };

enum class FramingMode { Chunk, Line };

/// A display-agnostic unit produced by the processing stage. `data` covers the
/// exact wire bytes; `text` is decoded with the session encoding.
struct StreamRecord {
    quint64 seq = 0;
    QString sessionId;
    Direction direction = Direction::Rx;
    qint64 timestampNs = 0;
    RecordKind kind = RecordKind::Data;
    QByteArray data;
    QString text;
    bool truncated = false;

    int length() const { return data.size(); }
};

struct FramedRecord {
    RecordKind kind = RecordKind::Data;
    QByteArray data;
    qint64 timestampNs = 0;
    bool truncated = false;
    QString text; // notice text; empty for framed data
};

inline qint64 monotonicNowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace egt::serial

Q_DECLARE_METATYPE(egt::serial::StreamRecord)
Q_DECLARE_METATYPE(QList<egt::serial::StreamRecord>)
