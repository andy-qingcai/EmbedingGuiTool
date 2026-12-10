#pragma once

#include "tools/socket/domain/message.h"

#include <deque>

namespace egt::socket {

/// Bounded log kept for re-rendering; dropping the oldest is counted, not hidden.
class MessageBuffer {
public:
    /// Most log lines the pane keeps for re-rendering (format/timestamp switches).
    static constexpr int kDefaultCapacity = 5000;

    explicit MessageBuffer(int maxMessages = kDefaultCapacity);

    void append(const NetMessage &message);
    void clear();

    const std::deque<NetMessage> &messages() const { return m_messages; }
    int size() const { return static_cast<int>(m_messages.size()); }
    int capacity() const { return m_capacity; }

    /// Lines evicted since the last clear (shown in the status line).
    int dropped() const { return m_dropped; }

private:
    std::deque<NetMessage> m_messages;
    int m_capacity = kDefaultCapacity;
    int m_dropped = 0;
};

} // namespace egt::socket
