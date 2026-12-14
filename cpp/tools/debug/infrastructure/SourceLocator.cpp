#include "infrastructure/SourceLocator.h"

#include "domain/ElfSymbols.h"
#include "platform/ProcessUtils.h"

#include <QElapsedTimer>
#include <QProcess>
#include <QStringList>

#include <algorithm>

namespace egt::debug {

namespace {

QString trimmedLine(QString line)
{
    if (line.endsWith(QLatin1Char('\r'))) {
        line.chop(1);
    }
    return line.trimmed();
}

/// Parse the two lines ``addr2line -f`` prints for one address. Anything that
/// does not contain both lines is an unreadable answer, not a symbol.
void applyOutput(const QByteArray &output, SourceLocation *location)
{
    QStringList lines = QString::fromUtf8(output).split(QLatin1Char('\n'));
    for (QString &line : lines) {
        line = trimmedLine(line);
    }
    while (!lines.isEmpty() && lines.first().isEmpty()) {
        lines.removeFirst();
    }
    while (!lines.isEmpty() && lines.last().isEmpty()) {
        lines.removeLast();
    }
    if (lines.size() < 2) {
        location->error = QStringLiteral("addr2line 的输出无法解析（需要函数名与 文件:行 两行）");
        return;
    }

    location->lookupOk = true;
    const QString function = lines.at(0);
    if (!function.isEmpty() && function != QLatin1String("??")) {
        location->hasFunction = true;
        location->function = function;
    }

    const QString fileLine = lines.at(1);
    const int colon = fileLine.lastIndexOf(QLatin1Char(':'));
    if (colon > 0) {
        const QString file = fileLine.left(colon).trimmed();
        QString lineText = fileLine.mid(colon + 1).trimmed();
        // Some addr2line builds append " (discriminator N)".
        const int space = lineText.indexOf(QLatin1Char(' '));
        if (space > 0) {
            lineText = lineText.left(space);
        }
        bool numeric = false;
        const int line = lineText.toInt(&numeric);
        if (!file.isEmpty() && file != QLatin1String("??")) {
            location->file = file;
        }
        if (numeric && line > 0) {
            location->line = line;
        }
    }
    location->hasSource = !location->file.isEmpty() && location->line > 0;
}

/// A very long stderr must not be copied into the UI; keep the first line.
QString firstLine(const QByteArray &text, int limit = 400)
{
    QString line = QString::fromUtf8(text).trimmed();
    const int newline = line.indexOf(QLatin1Char('\n'));
    if (newline >= 0) {
        line = line.left(newline).trimmed();
    }
    if (line.size() > limit) {
        line = line.left(limit) + QStringLiteral("…");
    }
    return line;
}

} // namespace

SourceLocator::SourceLocator(QString elfPath, QString toolPath, int timeoutMs)
    : m_elfPath(std::move(elfPath)),
      m_toolPath(std::move(toolPath)),
      m_timeoutMs(timeoutMs > 0 ? timeoutMs : DefaultTimeoutMs)
{
}

QString SourceLocator::toolPath() const
{
    const QString trimmed = m_toolPath.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("addr2line") : trimmed;
}

SourceLocation SourceLocator::locate(quint64 address)
{
    SourceLocation location;
    location.address = normalizeCodeAddress(address);
    if (m_elfPath.trimmed().isEmpty()) {
        location.error = QStringLiteral("还没有加载 ELF，无法查询源码位置");
        return location;
    }

    const QString program = toolPath();
    QProcess process;
    process.setProgram(program);
    process.setArguments({QStringLiteral("-f"),
                          QStringLiteral("-C"),
                          QStringLiteral("-e"),
                          m_elfPath,
                          formatCodeAddress(location.address)});
    process.setProcessChannelMode(QProcess::SeparateChannels);
    egt::hideChildConsole(&process);
    process.start();
    if (!process.waitForStarted(m_timeoutMs)) {
        location.error = QStringLiteral("无法启动 addr2line（%1）：%2")
                             .arg(program, process.errorString());
        return location;
    }

    QByteArray output;
    QByteArray errors;
    QElapsedTimer timer;
    timer.start();
    bool timedOut = false;
    bool overflowed = false;
    while (process.state() != QProcess::NotRunning) {
        const int remaining = m_timeoutMs - static_cast<int>(timer.elapsed());
        if (remaining <= 0) {
            timedOut = true;
            process.kill();
            process.waitForFinished(500);
            break;
        }
        process.waitForReadyRead(std::min(remaining, 50));
        output += process.readAllStandardOutput();
        errors += process.readAllStandardError();
        if (output.size() > MaxOutputBytes || errors.size() > MaxOutputBytes) {
            overflowed = true;
            process.kill();
            process.waitForFinished(500);
            break;
        }
    }
    output += process.readAllStandardOutput();
    errors += process.readAllStandardError();

    if (timedOut) {
        location.error = QStringLiteral("addr2line 在 %1 毫秒内没有结束").arg(m_timeoutMs);
        return location;
    }
    if (overflowed || output.size() > MaxOutputBytes || errors.size() > MaxOutputBytes) {
        location.error = QStringLiteral("addr2line 的输出超过 %1 字节上限").arg(MaxOutputBytes);
        return location;
    }
    if (process.exitStatus() != QProcess::NormalExit) {
        const QString detail = firstLine(errors);
        location.error = QStringLiteral("addr2line 异常退出%1")
                             .arg(detail.isEmpty() ? QString()
                                                   : QStringLiteral("：") + detail);
        return location;
    }
    if (process.exitCode() != 0) {
        const QString detail = firstLine(errors);
        location.error = QStringLiteral("addr2line 退出码 %1%2")
                             .arg(process.exitCode())
                             .arg(detail.isEmpty() ? QString() : QStringLiteral("：") + detail);
        return location;
    }
    applyOutput(output, &location);
    return location;
}

std::unique_ptr<SourceLocatorPort> Addr2LineLocatorFactory::create(const QString &elfPath,
                                                                   const QString &toolPath)
{
    return std::make_unique<SourceLocator>(elfPath, toolPath);
}

} // namespace egt::debug
