#include "tools/socket/domain/message_buffer.h"

#include <stdexcept>

namespace egt::socket {

MessageBuffer::MessageBuffer(int maxMessages) : m_capacity(maxMessages)
{
    if (m_capacity < 1) {
        throw std::invalid_argument("max_messages must be >= 1");
    }
}

void MessageBuffer::append(const NetMessage &message)
{
    if (static_cast<int>(m_messages.size()) >= m_capacity) {
        m_messages.pop_front();
        ++m_dropped;
    }
    m_messages.push_back(message);
}

void MessageBuffer::clear()
{
    m_messages.clear();
    m_dropped = 0;
}

} // namespace egt::socket
