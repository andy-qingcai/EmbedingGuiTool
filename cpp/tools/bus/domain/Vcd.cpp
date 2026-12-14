#include "tools/bus/domain/Vcd.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <utility>

namespace egt::bus {
namespace {

/// Internal parse abort: keeps the line-aware message and unwinds to the single
/// exit that fills VcdParseResult. Not part of the public contract.
struct VcdAbort {
    QString message;
};

QString lineError(qint64 line, const QString &detail)
{
    return QStringLiteral("第 %1 行：%2").arg(line).arg(detail);
}

[[noreturn]] void abortAt(qint64 line, const QString &detail)
{
    throw VcdAbort{lineError(line, detail)};
}

QStringList tokensOf(const QString &trimmed)
{
    static const QRegularExpression whitespace(QStringLiteral("\\s+"));
    return trimmed.split(whitespace, Qt::SkipEmptyParts);
}

bool parseTimescale(const QStringList &values, double *seconds, QString *error)
{
    QString spec = values.join(QLatin1Char(' ')).trimmed();
    if (spec.isEmpty()) {
        *error = QStringLiteral("$timescale 没有数值");
        return false;
    }
    int digits = 0;
    while (digits < int(spec.size()) && spec.at(digits).isDigit()) {
        ++digits;
    }
    if (digits == 0) {
        *error = QStringLiteral("时间刻度“%1”缺少数值").arg(spec);
        return false;
    }
    bool numberOk = false;
    const qint64 number = spec.left(digits).toLongLong(&numberOk);
    if (!numberOk || number <= 0) {
        *error = QStringLiteral("时间刻度“%1”的数值必须是正整数").arg(spec);
        return false;
    }
    QString unit = spec.mid(digits).trimmed().toLower();
    unit.remove(QLatin1Char(' '));
    if (unit == QStringLiteral("µs") || unit == QStringLiteral("μs")) {
        unit = QStringLiteral("us");
    }
    double unitSeconds = 0.0;
    if (unit == QStringLiteral("s")) {
        unitSeconds = 1.0;
    } else if (unit == QStringLiteral("ms")) {
        unitSeconds = 1e-3;
    } else if (unit == QStringLiteral("us")) {
        unitSeconds = 1e-6;
    } else if (unit == QStringLiteral("ns")) {
        unitSeconds = 1e-9;
    } else if (unit == QStringLiteral("ps")) {
        unitSeconds = 1e-12;
    } else if (unit == QStringLiteral("fs")) {
        unitSeconds = 1e-15;
    } else {
        *error = QStringLiteral("时间刻度“%1”的单位“%2”不受支持（支持 s/ms/us/ns/ps/fs）")
                     .arg(spec, unit);
        return false;
    }
    *seconds = double(number) * unitSeconds;
    return true;
}

} // namespace

VcdParseResult parseCaptureVcd(const QByteArray &data, const VcdLimits &limits)
{
    VcdParseResult result;
    if (limits.maxBytes >= 0 && data.size() > limits.maxBytes) {
        result.error = QStringLiteral("VCD 有 %1 字节，超过 %2 字节上限；请先裁剪")
                           .arg(data.size())
                           .arg(limits.maxBytes);
        return result;
    }

    QByteArray body = data;
    if (body.startsWith("\xEF\xBB\xBF")) { // UTF-8 BOM
        body.remove(0, 3);
    }
    if (body.trimmed().isEmpty()) {
        result.error = QStringLiteral("VCD 为空");
        return result;
    }

    QStringList scopeStack;
    QStringList channelNames;
    QHash<QString, int> idToChannel;
    QSet<QString> usedNameKeys;

    double tickSeconds = 1e-9;
    bool timescaleSeen = false;

    QVector<quint8> levels;
    Capture capture;
    CaptureLimits captureLimits;
    captureLimits.maxChannels = limits.maxChannels;
    captureLimits.maxRows = limits.maxRows;
    captureLimits.maxTransitions = limits.maxTransitions;

    bool seeded = false;
    bool dirty = false;
    bool dumpvarsSeen = false;
    bool inDumpBlock = false;
    bool skippingComment = false;
    double currentTime = 0.0;
    qint64 lastTicks = 0;
    bool hasLastTicks = false;

    // A header command may span lines ($var / $timescale); collect its tokens
    // until $end instead of guessing from the first line alone.
    enum class Pending { None, Var, Timescale };
    Pending pending = Pending::None;
    QStringList pendingTokens;
    qint64 pendingLine = 0;

    bool inBody = false;
    qint64 lineNumber = 0;
    qsizetype offset = 0;

    auto processTimescale = [&](const QStringList &tokens, qint64 line) {
        int end = int(tokens.indexOf(QStringLiteral("$end")));
        if (end < 0) {
            abortAt(line, QStringLiteral("$timescale 缺少 $end"));
        }
        if (timescaleSeen) {
            abortAt(line, QStringLiteral("$timescale 重复声明"));
        }
        double seconds = 0.0;
        QString error;
        if (!parseTimescale(tokens.mid(1, end - 1), &seconds, &error)) {
            abortAt(line, error);
        }
        tickSeconds = seconds;
        timescaleSeen = true;
    };

    auto processVar = [&](const QStringList &tokens, qint64 line) {
        const int end = int(tokens.indexOf(QStringLiteral("$end")));
        if (end < 0) {
            abortAt(line, QStringLiteral("$var 缺少 $end"));
        }
        if (end < 5) {
            abortAt(line, QStringLiteral("$var 声明不完整，应为 $var wire 1 <标识符> <名称> $end"));
        }
        const QString type = tokens.at(1);
        bool widthOk = false;
        const int width = tokens.at(2).toInt(&widthOk);
        if (!widthOk) {
            abortAt(line, QStringLiteral("变量宽度“%1”不是整数").arg(tokens.at(2)));
        }
        const QString id = tokens.at(3);
        const QString name = tokens.mid(4, end - 4).join(QLatin1Char(' ')).trimmed();
        if (id.isEmpty()) {
            abortAt(line, QStringLiteral("$var 缺少标识符"));
        }
        if (name.isEmpty()) {
            abortAt(line, QStringLiteral("$var 缺少通道名"));
        }
        if (width != 1) {
            abortAt(line,
                    QStringLiteral("变量“%1”声明为 %2 位（%3），只支持 1 位标量；"
                                   "请导出数字通道，或在导出设置中拆分向量")
                        .arg(name)
                        .arg(width)
                        .arg(type));
        }
        if (idToChannel.contains(id)) {
            abortAt(line, QStringLiteral("标识符“%1”重复声明").arg(id));
        }
        if (int(channelNames.size()) >= limits.maxChannels) {
            abortAt(line,
                    QStringLiteral("通道数超过上限 %1 个，无法加入“%2”")
                        .arg(limits.maxChannels)
                        .arg(name));
        }
        QString unique = name;
        if (usedNameKeys.contains(unique.toLower())) {
            // Two scopes may legitimately use the same signal name; qualify the
            // later one instead of silently merging two channels.
            const QString qualified =
                scopeStack.isEmpty() ? name : scopeStack.join(QLatin1Char('.')) + QLatin1Char('.') + name;
            if (usedNameKeys.contains(qualified.toLower())) {
                abortAt(line, QStringLiteral("通道名重复：%1").arg(qualified));
            }
            unique = qualified;
        }
        usedNameKeys.insert(unique.toLower());
        idToChannel.insert(id, int(channelNames.size()));
        channelNames.append(unique);
    };

    auto parseChange = [&](const QString &trimmed, qint64 line) {
        if (trimmed.isEmpty()) {
            return;
        }
        const QChar kind = trimmed.at(0);
        if (kind == QLatin1Char('0') || kind == QLatin1Char('1')) {
            const QString id = trimmed.mid(1).trimmed();
            if (id.isEmpty()) {
                abortAt(line, QStringLiteral("标量变化“%1”缺少标识符").arg(trimmed));
            }
            if (id.contains(QLatin1Char(' ')) || id.contains(QLatin1Char('\t'))) {
                abortAt(line, QStringLiteral("标识符“%1”含空白，无法解析").arg(id));
            }
            const auto found = idToChannel.constFind(id);
            if (found == idToChannel.constEnd()) {
                abortAt(line, QStringLiteral("未声明的标识符“%1”").arg(id));
            }
            const quint8 level = kind == QLatin1Char('1') ? quint8(1) : quint8(0);
            const int channel = found.value();
            if (levels.at(channel) != level) {
                levels[channel] = level;
                dirty = true;
            }
            return;
        }
        const QChar lower = kind.toLower();
        if (lower == QLatin1Char('b') || lower == QLatin1Char('r')
            || lower == QLatin1Char('s')) {
            abortAt(line,
                    QStringLiteral("只支持 1 位标量变化，遇到向量/实数变化“%1”；"
                                   "请导出为数字通道")
                        .arg(trimmed));
        }
        if (lower == QLatin1Char('x') || lower == QLatin1Char('z')
            || lower == QLatin1Char('u') || lower == QLatin1Char('w')
            || lower == QLatin1Char('l') || lower == QLatin1Char('h')
            || kind == QLatin1Char('-')) {
            abortAt(line,
                    QStringLiteral("电平“%1”无法表示（数字通道只有 0/1，"
                                   "未知/高阻电平请先在导出端处理）")
                        .arg(kind));
        }
        abortAt(line, QStringLiteral("无法识别的变化行“%1”").arg(trimmed));
    };

    auto flush = [&](qint64 line) {
        if (!dirty) {
            return;
        }
        QString error;
        if (!seeded) {
            seeded = true;
            if (currentTime > 0.0) {
                // No initial snapshot at time 0: record the implied low levels
                // first so decoders do not mistake the first change for the
                // capture's starting level.
                const QVector<quint8> zeros(int(channelNames.size()), quint8(0));
                if (!capture.appendRow(0.0, zeros, &error)) {
                    abortAt(line, error);
                }
            }
        }
        if (!capture.appendRow(currentTime, levels, &error)) {
            abortAt(line, error);
        }
        dirty = false;
    };

    try {
        while (offset <= body.size()) {
            if (limits.cancelled && (lineNumber % 1024) == 0 && limits.cancelled()) {
                result.cancelled = true;
                result.error = QStringLiteral("已取消读取");
                return result;
            }
            qsizetype end = body.indexOf('\n', offset);
            if (end < 0) {
                end = body.size();
            }
            QByteArray rawLine = body.mid(offset, end - offset);
            offset = end + 1;
            ++lineNumber;
            if (rawLine.endsWith('\r')) {
                rawLine.chop(1);
            }
            if (rawLine.size() > limits.maxLineLength) {
                abortAt(lineNumber,
                        QStringLiteral("行长度 %1 超过上限 %2 字节")
                            .arg(rawLine.size())
                            .arg(limits.maxLineLength));
            }
            const QString trimmed = QString::fromUtf8(rawLine).trimmed();
            const QStringList tokens = tokensOf(trimmed);

            if (skippingComment) {
                if (tokens.contains(QStringLiteral("$end"))) {
                    skippingComment = false;
                }
                continue;
            }

            if (pending != Pending::None) {
                pendingTokens.append(tokens);
                if (tokens.contains(QStringLiteral("$end"))) {
                    if (pending == Pending::Var) {
                        processVar(pendingTokens, pendingLine);
                    } else {
                        processTimescale(pendingTokens, pendingLine);
                    }
                    pending = Pending::None;
                    pendingTokens.clear();
                }
                continue;
            }

            if (trimmed.isEmpty()) {
                continue;
            }

            if (!inBody) {
                if (!trimmed.startsWith(QLatin1Char('$'))) {
                    abortAt(lineNumber,
                            QStringLiteral("VCD 头部出现无法识别的行“%1”；应以 $ 开头")
                                .arg(trimmed.left(40)));
                }
                const QString head = tokens.first();
                if (head == QLatin1String("$date") || head == QLatin1String("$version")
                    || head == QLatin1String("$comment")) {
                    if (!tokens.contains(QStringLiteral("$end"))) {
                        skippingComment = true;
                    }
                    continue;
                }
                if (head == QLatin1String("$timescale")) {
                    if (tokens.contains(QStringLiteral("$end"))) {
                        processTimescale(tokens, lineNumber);
                    } else {
                        pending = Pending::Timescale;
                        pendingTokens = tokens;
                        pendingLine = lineNumber;
                    }
                    continue;
                }
                if (head == QLatin1String("$var")) {
                    if (tokens.contains(QStringLiteral("$end"))) {
                        processVar(tokens, lineNumber);
                    } else {
                        pending = Pending::Var;
                        pendingTokens = tokens;
                        pendingLine = lineNumber;
                    }
                    continue;
                }
                if (head == QLatin1String("$scope")) {
                    if (!tokens.contains(QStringLiteral("$end"))) {
                        abortAt(lineNumber, QStringLiteral("$scope 缺少 $end"));
                    }
                    const QString scopeName = tokens.mid(2, int(tokens.size()) - 3)
                                                  .join(QLatin1Char(' '))
                                                  .trimmed();
                    if (scopeName.isEmpty()) {
                        abortAt(lineNumber, QStringLiteral("$scope 缺少范围名"));
                    }
                    scopeStack.append(scopeName);
                    continue;
                }
                if (head == QLatin1String("$upscope")) {
                    if (scopeStack.isEmpty()) {
                        abortAt(lineNumber, QStringLiteral("多余的 $upscope"));
                    }
                    scopeStack.removeLast();
                    continue;
                }
                if (head == QLatin1String("$enddefinitions")) {
                    if (channelNames.isEmpty()) {
                        abortAt(lineNumber,
                                QStringLiteral("VCD 没有声明任何 1 位标量通道"
                                               "（$var wire 1 <标识符> <名称> $end）"));
                    }
                    QString error;
                    if (!capture.setChannels(channelNames, &error, captureLimits)) {
                        abortAt(lineNumber, error);
                    }
                    levels.fill(quint8(0), int(channelNames.size()));
                    inBody = true;
                    continue;
                }
                abortAt(lineNumber, QStringLiteral("不支持的 VCD 命令“%1”").arg(head));
            }

            // ---- body -------------------------------------------------------
            if (inDumpBlock) {
                if (trimmed == QLatin1String("$end")) {
                    flush(lineNumber);
                    inDumpBlock = false;
                    continue;
                }
                if (trimmed.startsWith(QLatin1Char('$'))) {
                    abortAt(lineNumber,
                            QStringLiteral("$dumpvars 块内不支持命令“%1”").arg(trimmed.left(40)));
                }
                parseChange(trimmed, lineNumber);
                continue;
            }

            if (trimmed.startsWith(QLatin1Char('$'))) {
                const QString head = tokens.first();
                if (head == QLatin1String("$dumpvars") || head == QLatin1String("$dumpall")) {
                    dumpvarsSeen = true;
                    if (tokens.contains(QStringLiteral("$end"))) {
                        flush(lineNumber); // an empty snapshot is still a row
                    } else {
                        inDumpBlock = true;
                    }
                    continue;
                }
                if (head == QLatin1String("$dumpoff") || head == QLatin1String("$dumpon")) {
                    abortAt(lineNumber,
                            QStringLiteral("%1 会把信号置为未知电平，无法用 0/1 表示").arg(head));
                }
                if (head == QLatin1String("$comment") || head == QLatin1String("$date")
                    || head == QLatin1String("$version")) {
                    if (!tokens.contains(QStringLiteral("$end"))) {
                        skippingComment = true;
                    }
                    continue;
                }
                abortAt(lineNumber, QStringLiteral("不支持的 VCD 命令“%1”").arg(head));
            }

            if (trimmed.startsWith(QLatin1Char('#'))) {
                flush(lineNumber);
                const QString number = trimmed.mid(1).trimmed();
                bool ticksOk = false;
                const qint64 ticks = number.toLongLong(&ticksOk);
                if (!ticksOk || ticks < 0 || number.isEmpty()) {
                    abortAt(lineNumber,
                            QStringLiteral("时间戳“%1”不是非负整数").arg(number));
                }
                if (hasLastTicks && ticks < lastTicks) {
                    abortAt(lineNumber,
                            QStringLiteral("时间戳 %1 小于上一个 %2（时间必须单调不减）")
                                .arg(ticks)
                                .arg(lastTicks));
                }
                hasLastTicks = true;
                lastTicks = ticks;
                currentTime = double(ticks) * tickSeconds;
                if (!std::isfinite(currentTime)) {
                    abortAt(lineNumber, QStringLiteral("时间戳 %1 换算后不是有效数字").arg(ticks));
                }
                continue;
            }

            parseChange(trimmed, lineNumber);
        }

        if (!inBody) {
            result.error = QStringLiteral("VCD 缺少 $enddefinitions $end");
            return result;
        }
        if (pending != Pending::None) {
            result.error = lineError(pendingLine, QStringLiteral("命令缺少 $end"));
            return result;
        }
        if (inDumpBlock) {
            result.error = lineError(lineNumber, QStringLiteral("$dumpvars 块缺少 $end"));
            return result;
        }
        if (skippingComment) {
            result.error = lineError(lineNumber, QStringLiteral("$comment/$date 缺少 $end"));
            return result;
        }
        flush(lineNumber);
        if (seeded) {
            // VCD stores changes, not samples: the last change may sit at the
            // start of a stop bit. Recording the final timestamp extends the
            // capture's end time so decoders do not call the last frame
            // truncated.
            QString error;
            if (!capture.appendRow(currentTime, levels, &error)) {
                abortAt(lineNumber, error);
            }
        }
    } catch (const VcdAbort &abort) {
        result.error = abort.message;
        return result;
    }

    if (!timescaleSeen) {
        result.warnings.append(QStringLiteral("VCD 没有 $timescale，按 1 ns 解释时间戳"));
    }
    if (!dumpvarsSeen) {
        result.warnings.append(
            QStringLiteral("VCD 没有 $dumpvars/$dumpall 初值，未赋值的通道按 0 处理"));
    }
    if (!capture.hasRows()) {
        result.warnings.append(QStringLiteral("VCD 没有信号变化，未产生数据行"));
    }
    result.ok = true;
    result.capture = std::move(capture);
    return result;
}

} // namespace egt::bus
