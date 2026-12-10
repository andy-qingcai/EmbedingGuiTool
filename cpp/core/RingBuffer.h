#pragma once

#include <QByteArray>
#include <QMutex>
#include <vector>

/// A bounded byte ring: the serial worker appends without waiting for the GUI;
/// when the GUI falls behind the oldest bytes are dropped and counted.
class RingBuffer {
public:
    explicit RingBuffer(qsizetype capacity = 4 * 1024 * 1024);

    void append(const char *data, qsizetype size);
    QByteArray read(qsizetype maxBytes);
    QByteArray readAll();
    qsizetype size() const;
    qsizetype capacity() const;
    quint64 droppedBytes() const;
    void clear();

private:
    mutable QMutex m_mutex;
    std::vector<char> m_data;
    qsizetype m_head = 0;
    qsizetype m_size = 0;
    quint64 m_dropped = 0;
};
