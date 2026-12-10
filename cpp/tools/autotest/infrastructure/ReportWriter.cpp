#include "tools/autotest/infrastructure/ReportWriter.h"

#include "tools/autotest/domain/Hex.h"
#include "tools/autotest/domain/TextCodec.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <stdexcept>

namespace egt::autotest {
namespace {

constexpr int TRANSCRIPT_DATA_LIMIT = 2048;

QString pythonRepr(const QString &text)
{
    QString escaped;
    escaped.reserve(text.size() + 2);
    for (const QChar ch : text) {
        const ushort code = ch.unicode();
        if (ch == QLatin1Char('\\')) {
            escaped += QStringLiteral("\\\\");
        } else if (ch == QLatin1Char('\'')) {
            escaped += QStringLiteral("\\'");
        } else if (code == '\n') {
            escaped += QStringLiteral("\\n");
        } else if (code == '\r') {
            escaped += QStringLiteral("\\r");
        } else if (code == '\t') {
            escaped += QStringLiteral("\\t");
        } else {
            escaped.append(ch);
        }
    }
    return QStringLiteral("'%1'").arg(escaped);
}

QString csvField(const QString &value)
{
    if (!value.contains(QLatin1Char(',')) && !value.contains(QLatin1Char('"'))
        && !value.contains(QLatin1Char('\n')) && !value.contains(QLatin1Char('\r'))) {
        return value;
    }
    QString quoted = value;
    quoted.replace(QStringLiteral("\""), QStringLiteral("\"\""));
    return QStringLiteral("\"%1\"").arg(quoted);
}

QString timestampText(qint64 wallNs)
{
    const QDateTime time = QDateTime::fromMSecsSinceEpoch(wallNs / 1000000LL);
    return time.toString(QStringLiteral("HH:mm:ss.zzz"));
}

void writeAll(QFile &file, const QByteArray &data, const QString &path)
{
    const qint64 written = file.write(data);
    if (written != data.size()) {
        throw std::runtime_error(
            QStringLiteral("写产测报告失败：%1").arg(path).toStdString());
    }
}

} // namespace

ReportWriter::ReportWriter(QString sessionsRoot) : m_root(std::move(sessionsRoot))
{
}

ReportWriter::~ReportWriter()
{
    closeFiles();
}

QString ReportWriter::directory() const
{
    return m_dir;
}

void ReportWriter::begin(const TestPlan &plan, const QString &planText)
{
    closeFiles();
    m_encoding = plan.encoding;
    m_dir = makeDirectory();

    QFile planFile(QDir(m_dir).filePath(QStringLiteral("plan.json")));
    if (!planFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        throw std::runtime_error(
            QStringLiteral("无法写入 plan.json：%1").arg(planFile.errorString()).toStdString());
    }
    writeAll(planFile, planText.toUtf8(), planFile.fileName());
    planFile.close();

    m_csv.setFileName(QDir(m_dir).filePath(QStringLiteral("report.csv")));
    if (!m_csv.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        throw std::runtime_error(
            QStringLiteral("无法写入 report.csv：%1").arg(m_csv.errorString()).toStdString());
    }
    writeAll(m_csv, QByteArray("\xEF\xBB\xBF", 3), m_csv.fileName());
    const QStringList header = {
        QStringLiteral("轮次"),   QStringLiteral("步骤序号"), QStringLiteral("步骤"),
        QStringLiteral("结果"),   QStringLiteral("尝试"),     QStringLiteral("耗时ms"),
        QStringLiteral("发送"),   QStringLiteral("回复"),     QStringLiteral("错误"),
        QStringLiteral("路径"),
    };
    writeCsvRow(header);
    m_csv.flush();

    m_transcript.setFileName(QDir(m_dir).filePath(QStringLiteral("transcript.log")));
    if (!m_transcript.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        throw std::runtime_error(QStringLiteral("无法写入 transcript.log：%1")
                                     .arg(m_transcript.errorString())
                                     .toStdString());
    }
}

QString ReportWriter::makeDirectory()
{
    QDir root(m_root);
    if (!root.mkpath(QStringLiteral("."))) {
        throw std::runtime_error(
            QStringLiteral("无法创建产测报告目录：%1").arg(m_root).toStdString());
    }
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    QString name = QStringLiteral("autotest_%1").arg(stamp);
    int suffix = 2;
    while (QFileInfo::exists(root.filePath(name))) {
        name = QStringLiteral("autotest_%1_%2").arg(stamp).arg(suffix);
        ++suffix;
    }
    const QString path = root.filePath(name);
    if (!QDir().mkpath(path)) {
        throw std::runtime_error(
            QStringLiteral("无法创建产测报告目录：%1").arg(path).toStdString());
    }
    return path;
}

void ReportWriter::append(const StepResult &result)
{
    if (!m_csv.isOpen()) {
        return;
    }
    const QStringList fields = {
        QString::number(result.iteration),
        QString::number(result.index + 1),
        result.name,
        verdictText(result.verdict),
        QString::number(result.attempts),
        QString::number(result.elapsedMs),
        payload(result.sent),
        payload(result.received),
        result.error,
        result.path,
    };
    writeCsvRow(fields);
    m_csv.flush();
}

void ReportWriter::writeCsvRow(const QStringList &fields)
{
    QStringList escaped;
    escaped.reserve(fields.size());
    for (const QString &field : fields) {
        escaped.append(csvField(field));
    }
    const QByteArray line = (escaped.join(QLatin1Char(',')) + QStringLiteral("\r\n")).toUtf8();
    writeAll(m_csv, line, m_csv.fileName());
}

void ReportWriter::transcript(const TranscriptEntry &entry)
{
    if (!m_transcript.isOpen()) {
        return;
    }
    const QString stamp = timestampText(entry.wallNs);
    QString detail;
    if (entry.direction == SerialDirection::Sys) {
        detail = decodeText(entry.data, QStringLiteral("utf-8"));
    } else {
        const bool truncated = entry.data.size() > TRANSCRIPT_DATA_LIMIT;
        const QByteArray shown = entry.data.left(TRANSCRIPT_DATA_LIMIT);
        const QString text = decodeText(shown, m_encoding);
        detail = QStringLiteral("%1 | %2").arg(formatHex(shown), pythonRepr(text));
        if (truncated) {
            detail += QStringLiteral(" …（共 %1 字节）").arg(entry.data.size());
        }
    }
    const QString line = QStringLiteral("[%1] %2 %3\n")
                             .arg(stamp, serialDirectionText(entry.direction), detail);
    writeAll(m_transcript, line.toUtf8(), m_transcript.fileName());
    m_transcript.flush();
}

QString ReportWriter::payload(const QByteArray &data) const
{
    if (data.isEmpty()) {
        return {};
    }
    const bool truncated = data.size() > TRANSCRIPT_DATA_LIMIT;
    QString text = formatHex(data.left(TRANSCRIPT_DATA_LIMIT));
    if (truncated) {
        text += QStringLiteral(" …（共 %1 字节）").arg(data.size());
    }
    return text;
}

void ReportWriter::finish(const RunSummary &summary)
{
    closeFiles();
    if (m_dir.isEmpty()) {
        return;
    }
    const double seconds =
        std::max<qint64>(0, summary.finishedNs - summary.startedNs) / 1000000000.0;
    const QString overall = summary.failed == 0 && summary.skipped == 0
        ? QStringLiteral("PASS")
        : QStringLiteral("FAIL");
    const QString text = QStringLiteral("计划：%1\n"
                                        "结论：%2\n"
                                        "通过：%3\n"
                                        "失败：%4\n"
                                        "跳过：%5\n"
                                        "耗时：%6 s\n")
                             .arg(summary.planName, overall)
                             .arg(summary.passed)
                             .arg(summary.failed)
                             .arg(summary.skipped)
                             .arg(seconds, 0, 'f', 3);
    QFile summaryFile(QDir(m_dir).filePath(QStringLiteral("summary.txt")));
    if (!summaryFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        throw std::runtime_error(QStringLiteral("无法写入 summary.txt：%1")
                                     .arg(summaryFile.errorString())
                                     .toStdString());
    }
    writeAll(summaryFile, text.toUtf8(), summaryFile.fileName());
    summaryFile.close();
}

void ReportWriter::abort(const QString &reason)
{
    if (m_dir.isEmpty()) {
        return;
    }
    QFile errorFile(QDir(m_dir).filePath(QStringLiteral("error.txt")));
    if (!errorFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        throw std::runtime_error(
            QStringLiteral("无法写入 error.txt：%1").arg(errorFile.errorString()).toStdString());
    }
    writeAll(errorFile, (reason + QStringLiteral("\n")).toUtf8(), errorFile.fileName());
    errorFile.close();
}

void ReportWriter::closeFiles()
{
    if (m_csv.isOpen()) {
        m_csv.close();
    }
    if (m_transcript.isOpen()) {
        m_transcript.close();
    }
}

} // namespace egt::autotest
