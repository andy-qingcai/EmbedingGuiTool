#include "tools/probe/infrastructure/BoundedOutput.h"

#include <algorithm>

namespace egt::probe {

BoundedOutput::BoundedOutput(int maxLines, qint64 maxBytes)
    : m_maxLines(std::max(maxLines, 1)), m_maxBytes(std::max<qint64>(maxBytes, 1))
{
}

void BoundedOutput::appendLine(const QString &line)
{
    m_lines.append(line);
    m_bytes += line.size();
    trim();
}

void BoundedOutput::clear()
{
    m_lines.clear();
    m_bytes = 0;
    m_dropped = 0;
}

void BoundedOutput::trim()
{
    while (m_lines.size() > m_maxLines || m_bytes > m_maxBytes) {
        if (m_lines.isEmpty()) {
            break;
        }
        m_bytes -= m_lines.first().size();
        m_lines.removeFirst();
        ++m_dropped;
    }
}

QStringList BoundedOutput::lines() const
{
    return m_lines;
}

int BoundedOutput::droppedLines() const
{
    return m_dropped;
}

qint64 BoundedOutput::byteCount() const
{
    return m_bytes;
}

int BoundedOutput::lineCount() const
{
    return static_cast<int>(m_lines.size());
}

} // namespace egt::probe
