#include "tools/autotest/domain/Matching.h"

#include "tools/autotest/domain/TextCodec.h"

namespace egt::autotest {

ResponseBuffer::ResponseBuffer(const Step &step, QString encoding)
    : m_step(step), m_encoding(std::move(encoding))
{
}

void ResponseBuffer::reset()
{
    m_data.clear();
    m_overflowed = false;
}

bool ResponseBuffer::feed(const QByteArray &chunk)
{
    if (chunk.isEmpty()) {
        return matches();
    }
    m_data.append(chunk);
    if (m_data.size() > MAX_RESPONSE_BYTES) {
        m_data.remove(0, m_data.size() - MAX_RESPONSE_BYTES);
        m_overflowed = true;
    }
    return matches();
}

bool ResponseBuffer::matches() const
{
    if (m_step.expectHex.has_value()) {
        return m_data.contains(*m_step.expectHex);
    }
    if (m_step.expectText.has_value()) {
        const QString text = decodeText(m_data, m_encoding);
        return m_step.expectText->match(text).hasMatch();
    }
    return false;
}

} // namespace egt::autotest
