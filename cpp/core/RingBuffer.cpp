#include "core/RingBuffer.h"

#include <algorithm>
#include <limits>

RingBuffer::RingBuffer(qsizetype capacity)
    : m_data(static_cast<size_t>(std::max<qsizetype>(1, capacity))), m_size(0)
{
}

void RingBuffer::append(const char *data, qsizetype size)
{
    if (size <= 0) {
        return;
    }
    QMutexLocker locker(&m_mutex);
    const qsizetype cap = static_cast<qsizetype>(m_data.size());
    if (size >= cap) {
        // Only the tail can survive: keep the newest capacity bytes.
        std::copy(data + size - cap, data + size, m_data.begin());
        m_head = 0;
        m_size = cap;
        m_dropped += static_cast<quint64>(size - cap);
        return;
    }
    const qsizetype free = cap - m_size;
    if (size > free) {
        const qsizetype drop = size - free;
        m_head = (m_head + drop) % cap;
        m_size -= drop;
        m_dropped += static_cast<quint64>(drop);
    }
    const qsizetype tail = (m_head + m_size) % cap;
    const qsizetype first = std::min(size, cap - tail);
    std::copy(data, data + first, m_data.begin() + tail);
    if (first < size) {
        std::copy(data + first, data + size, m_data.begin());
    }
    m_size += size;
}

QByteArray RingBuffer::read(qsizetype maxBytes)
{
    QMutexLocker locker(&m_mutex);
    const qsizetype n = std::min(maxBytes, m_size);
    if (n <= 0) {
        return {};
    }
    const qsizetype cap = static_cast<qsizetype>(m_data.size());
    const qsizetype first = std::min(n, cap - m_head);
    QByteArray out;
    out.reserve(static_cast<int>(n));
    out.append(m_data.data() + m_head, static_cast<int>(first));
    if (first < n) {
        out.append(m_data.data(), static_cast<int>(n - first));
    }
    m_head = (m_head + n) % cap;
    m_size -= n;
    return out;
}

QByteArray RingBuffer::readAll()
{
    return read(std::numeric_limits<qsizetype>::max());
}

qsizetype RingBuffer::size() const
{
    QMutexLocker locker(&m_mutex);
    return m_size;
}

qsizetype RingBuffer::capacity() const
{
    QMutexLocker locker(&m_mutex);
    return static_cast<qsizetype>(m_data.size());
}

quint64 RingBuffer::droppedBytes() const
{
    QMutexLocker locker(&m_mutex);
    return m_dropped;
}

void RingBuffer::clear()
{
    QMutexLocker locker(&m_mutex);
    m_head = 0;
    m_size = 0;
}
