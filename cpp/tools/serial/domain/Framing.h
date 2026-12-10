#pragma once

#include "tools/serial/domain/Stream.h"

#include <QByteArray>
#include <QList>

#include <deque>
#include <memory>
#include <utility>

namespace egt::serial {

/// Cuts the RX byte stream into records. Pure object: no I/O, no threads.
class Framer {
public:
    virtual ~Framer() = default;
    virtual int pendingBytes() const = 0;
    virtual QList<FramedRecord> feed(const QByteArray &chunk, qint64 timestampNs) = 0;
    virtual QList<FramedRecord> flush() = 0;
    virtual void reset() = 0;
};

class ChunkFramer final : public Framer {
public:
    int pendingBytes() const override { return 0; }
    QList<FramedRecord> feed(const QByteArray &chunk, qint64 timestampNs) override;
    QList<FramedRecord> flush() override { return {}; }
    void reset() override {}
};

/// Newline-delimited framing. Record data includes the separator; a partial
/// line is retained across chunks; a line longer than `maxLineBytes` is split
/// into truncated DATA records so no byte is lost and the buffer is bounded.
class LineFramer final : public Framer {
public:
    explicit LineFramer(QList<QByteArray> separators = defaultSeparators(),
                        int maxLineBytes = 4096);
    int pendingBytes() const override { return m_buffer.size(); }
    QList<FramedRecord> feed(const QByteArray &chunk, qint64 timestampNs) override;
    QList<FramedRecord> flush() override;
    void reset() override;

    static QList<QByteArray> defaultSeparators();

private:
    QList<FramedRecord> drainLines(bool final);
    QList<FramedRecord> forceSplit();
    FramedRecord take(int count, RecordKind kind, bool truncated);
    bool findSeparator(int *position, QByteArray *separator) const;
    bool holdsCarriageReturn(int position, const QByteArray &separator, bool final) const;

    QList<QByteArray> m_separators;
    int m_maxLineBytes = 4096;
    QByteArray m_buffer;
    std::deque<std::pair<qint64, int>> m_arrivals;
};

std::unique_ptr<Framer> createFramer(FramingMode mode);

} // namespace egt::serial
