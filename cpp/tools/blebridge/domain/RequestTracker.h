#pragma once

#include <QHash>
#include <QList>
#include <QVector>

#include <optional>

namespace egt::blebridge::proto {

/// One request waiting for its response frame.
struct PendingRequest {
    quint8 seq = 0;
    quint8 cmd = 0;
    qint64 sentMonotonicNs = 0;
};

/// SEQ allocation plus request/response correlation with a bounded map.
///
/// The host side numbers requests 1..255 in a ring (SEQ 0 is not used), and a
/// response echoes the request SEQ with CMD | 0x80. Requests are matched by
/// (SEQ, response command); anything else is an orphan. Not thread-safe: the
/// bridge worker owns one instance.
class RequestTracker {
public:
    static constexpr int kDefaultMaxPending = 32;

    explicit RequestTracker(int maxPending = kDefaultMaxPending);

    /// Next free SEQ (1..255, wrapping, skipping in-flight ones), or nullopt
    /// when the map is full. Advances the allocation cursor.
    std::optional<quint8> allocate();

    /// Remember `seq` as in flight. False when the SEQ is already pending or
    /// the map is full; nothing changes then.
    bool add(quint8 seq, quint8 cmd, qint64 nowMonotonicNs);

    /// Match a response frame: the pending request must use `seq` and its
    /// command must be `responseCmd & 0x7F`. On success the entry is removed.
    std::optional<PendingRequest> match(quint8 responseCmd, quint8 seq);

    /// Remove and return every request older than `timeoutNs` (sorted by SEQ).
    QVector<PendingRequest> expire(qint64 nowMonotonicNs, qint64 timeoutNs);

    void remove(quint8 seq);
    void clear();

    int pending() const { return m_pending.size(); }
    int capacity() const { return m_maxPending; }
    QList<quint8> sequences() const;

private:
    QHash<quint8, PendingRequest> m_pending;
    int m_maxPending = kDefaultMaxPending;
    quint8 m_lastSeq = 0;
};

} // namespace egt::blebridge::proto
