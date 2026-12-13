#pragma once

#include <QString>
#include <QStringList>

namespace egt::probe {

/// Bounded in-memory capture of a process's output.
///
/// Older lines are dropped once either limit is exceeded (`maxLines` or
/// `maxBytes`, measured as UTF-16 code units). `droppedLines()` makes the loss
/// explicit instead of silently pretending the capture is complete.
class BoundedOutput {
public:
    static constexpr int DefaultMaxLines = 512;
    static constexpr qint64 DefaultMaxBytes = 1LL << 20; // 1 MiB of UTF-16

    explicit BoundedOutput(int maxLines = DefaultMaxLines,
                           qint64 maxBytes = DefaultMaxBytes);

    void appendLine(const QString &line);
    void clear();

    QStringList lines() const;
    int droppedLines() const;
    qint64 byteCount() const;
    int lineCount() const;

private:
    void trim();

    int m_maxLines;
    qint64 m_maxBytes;
    QStringList m_lines;
    qint64 m_bytes = 0;
    int m_dropped = 0;
};

} // namespace egt::probe
