#include "tools/blebridge/domain/RequestTracker.h"

#include <algorithm>

namespace egt::blebridge::proto {

RequestTracker::RequestTracker(int maxPending)
    : m_maxPending(std::max(maxPending, 1))
{
}

std::optional<quint8> RequestTracker::allocate()
{
    if (m_pending.size() >= m_maxPending) {
        return std::nullopt;
    }
    quint8 candidate = m_lastSeq;
    for (int step = 0; step < 255; ++step) {
        candidate = static_cast<quint8>(candidate + 1);
        if (candidate == 0) {
            candidate = 1; // SEQ 0 is not used by host requests
        }
        if (!m_pending.contains(candidate)) {
            m_lastSeq = candidate;
            return candidate;
        }
    }
    return std::nullopt;
}

bool RequestTracker::add(quint8 seq, quint8 cmd, qint64 nowMonotonicNs)
{
    if (seq == 0 || m_pending.contains(seq) || m_pending.size() >= m_maxPending) {
        return false;
    }
    PendingRequest request;
    request.seq = seq;
    request.cmd = cmd;
    request.sentMonotonicNs = nowMonotonicNs;
    m_pending.insert(seq, request);
    return true;
}

std::optional<PendingRequest> RequestTracker::match(quint8 responseCmd, quint8 seq)
{
    const auto found = m_pending.find(seq);
    if (found == m_pending.end()) {
        return std::nullopt;
    }
    const quint8 expected = static_cast<quint8>(found->cmd | 0x80);
    if (responseCmd != expected) {
        return std::nullopt;
    }
    const PendingRequest request = *found;
    m_pending.erase(found);
    return request;
}

QVector<PendingRequest> RequestTracker::expire(qint64 nowMonotonicNs, qint64 timeoutNs)
{
    QVector<PendingRequest> expired;
    for (auto it = m_pending.begin(); it != m_pending.end();) {
        if (nowMonotonicNs - it->sentMonotonicNs >= timeoutNs) {
            expired.append(*it);
            it = m_pending.erase(it);
        } else {
            ++it;
        }
    }
    std::sort(expired.begin(), expired.end(), [](const PendingRequest &left, const PendingRequest &right) {
        return left.seq < right.seq;
    });
    return expired;
}

void RequestTracker::remove(quint8 seq)
{
    m_pending.remove(seq);
}

void RequestTracker::clear()
{
    m_pending.clear();
    m_lastSeq = 0;
}

QList<quint8> RequestTracker::sequences() const
{
    QList<quint8> result = m_pending.keys();
    std::sort(result.begin(), result.end());
    return result;
}

} // namespace egt::blebridge::proto
