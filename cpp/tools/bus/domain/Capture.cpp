#include "tools/bus/domain/Capture.h"

#include <QSet>

#include <algorithm>
#include <cmath>
#include <utility>

namespace egt::bus {

Capture::Capture(QStringList channelNames, CaptureLimits limits)
{
    setChannels(std::move(channelNames), nullptr, limits);
}

bool Capture::setChannels(QStringList channelNames, QString *error, CaptureLimits limits)
{
    if (channelNames.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("没有通道：表头至少需要一个通道列（CH0 / D0 …）");
        }
        return false;
    }
    if (int(channelNames.size()) > limits.maxChannels) {
        if (error != nullptr) {
            *error = QStringLiteral("表头有 %1 个通道，超过上限 %2 个（最多 CH0..CH15 / D0..D15）")
                         .arg(channelNames.size())
                         .arg(limits.maxChannels);
        }
        return false;
    }
    QSet<QString> seen;
    for (const QString &name : channelNames) {
        const QString trimmed = name.trimmed();
        if (trimmed.isEmpty()) {
            if (error != nullptr) {
                *error = QStringLiteral("表头存在空通道名");
            }
            return false;
        }
        const QString key = trimmed.toLower();
        if (seen.contains(key)) {
            if (error != nullptr) {
                *error = QStringLiteral("表头通道名重复：%1").arg(trimmed);
            }
            return false;
        }
        seen.insert(key);
        // Keep the user's spelling; only whitespace is normalised.
    }
    for (QString &name : channelNames) {
        name = name.trimmed();
    }

    m_names = std::move(channelNames);
    m_transitions.clear();
    m_transitions.resize(m_names.size());
    m_limits = limits;
    m_limits.maxChannels = std::max(limits.maxChannels, 0);
    m_limits.maxRows = std::max(limits.maxRows, 0);
    m_limits.maxTransitions = std::max(limits.maxTransitions, 0);
    m_rows = 0;
    m_transitionTotal = 0;
    m_hasRows = false;
    m_startTime = 0.0;
    m_endTime = 0.0;
    m_lastTime = 0.0;
    return true;
}

bool Capture::appendRow(double time, const QVector<quint8> &levels, QString *error)
{
    if (m_names.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("无法追加数据行：尚未设置通道");
        }
        return false;
    }
    if (levels.size() != m_names.size()) {
        if (error != nullptr) {
            *error = QStringLiteral("数据行有 %1 列，表头有 %2 个通道")
                         .arg(levels.size())
                         .arg(m_names.size());
        }
        return false;
    }
    if (!std::isfinite(time)) {
        if (error != nullptr) {
            *error = QStringLiteral("时间不是有效数字");
        }
        return false;
    }
    for (quint8 level : levels) {
        if (level != 0 && level != 1) {
            if (error != nullptr) {
                *error = QStringLiteral("电平只能是 0 或 1，实际为 %1").arg(int(level));
            }
            return false;
        }
    }
    if (m_hasRows && time < m_lastTime) {
        if (error != nullptr) {
            *error = QStringLiteral("时间 %1 小于上一行 %2（时间必须单调不减）")
                         .arg(time, 0, 'g', 12)
                         .arg(m_lastTime, 0, 'g', 12);
        }
        return false;
    }
    if (m_rows >= m_limits.maxRows) {
        if (error != nullptr) {
            *error = QStringLiteral("数据行超过上限 %1 行；请裁剪 CSV 后重试")
                         .arg(m_limits.maxRows);
        }
        return false;
    }

    // Work out how many transitions this row adds before mutating anything, so
    // a bound failure leaves the capture exactly as it was.
    int appends = 0;
    for (int channel = 0; channel < int(m_names.size()); ++channel) {
        const QVector<Transition> &transitions = m_transitions.at(channel);
        if (!m_hasRows) {
            ++appends; // the first row seeds every channel's initial level
            continue;
        }
        const quint8 current = levelAt(channel, time);
        if (current == levels.at(channel)) {
            continue;
        }
        if (!transitions.isEmpty() && transitions.last().time == time) {
            continue; // same timestamp: replace, no new transition
        }
        ++appends;
    }
    if (m_transitionTotal + appends > m_limits.maxTransitions) {
        if (error != nullptr) {
            *error = QStringLiteral("跳变数超过上限 %1（当前 %2，本行需新增 %3）；请裁剪 CSV 或减少通道")
                         .arg(m_limits.maxTransitions)
                         .arg(m_transitionTotal)
                         .arg(appends);
        }
        return false;
    }

    for (int channel = 0; channel < int(m_names.size()); ++channel) {
        QVector<Transition> &transitions = m_transitions[channel];
        const quint8 level = levels.at(channel);
        if (!m_hasRows) {
            transitions.append(Transition{time, level});
            continue;
        }
        const quint8 current = levelAt(channel, time);
        if (current == level) {
            continue;
        }
        if (!transitions.isEmpty() && transitions.last().time == time) {
            transitions.last().level = level;
        } else {
            transitions.append(Transition{time, level});
        }
    }

    m_transitionTotal = 0;
    for (const QVector<Transition> &transitions : m_transitions) {
        m_transitionTotal += int(transitions.size());
    }
    ++m_rows;
    if (!m_hasRows) {
        m_hasRows = true;
        m_startTime = time;
    }
    m_lastTime = time;
    m_endTime = time;
    return true;
}

int Capture::channelIndex(const QString &name) const
{
    for (int index = 0; index < int(m_names.size()); ++index) {
        if (m_names.at(index) == name) {
            return index;
        }
    }
    for (int index = 0; index < int(m_names.size()); ++index) {
        if (m_names.at(index).compare(name, Qt::CaseInsensitive) == 0) {
            return index;
        }
    }
    return -1;
}

bool Capture::validChannel(int channel) const
{
    return channel >= 0 && channel < int(m_transitions.size());
}

const QVector<Transition> *Capture::channelTransitions(int channel) const
{
    return validChannel(channel) ? &m_transitions.at(channel) : nullptr;
}

int Capture::transitionCount(int channel) const
{
    const QVector<Transition> *transitions = channelTransitions(channel);
    return transitions == nullptr ? 0 : int(transitions->size());
}

Transition Capture::transitionAt(int channel, int index) const
{
    const QVector<Transition> *transitions = channelTransitions(channel);
    if (transitions == nullptr || index < 0 || index >= int(transitions->size())) {
        return Transition{};
    }
    return transitions->at(index);
}

QVector<Transition> Capture::transitions(int channel) const
{
    const QVector<Transition> *transitions = channelTransitions(channel);
    return transitions == nullptr ? QVector<Transition>{} : *transitions;
}

int Capture::lowerBound(int channel, double time) const
{
    const QVector<Transition> *transitions = channelTransitions(channel);
    if (transitions == nullptr) {
        return 0;
    }
    const auto found = std::lower_bound(
        transitions->begin(), transitions->end(), time,
        [](const Transition &transition, double value) { return transition.time < value; });
    return int(found - transitions->begin());
}

quint8 Capture::levelAt(int channel, double time) const
{
    const QVector<Transition> *transitions = channelTransitions(channel);
    if (transitions == nullptr || transitions->isEmpty()) {
        return 0;
    }
    const auto found = std::upper_bound(
        transitions->begin(), transitions->end(), time,
        [](double value, const Transition &transition) { return value < transition.time; });
    if (found == transitions->begin()) {
        return transitions->first().level;
    }
    return (found - 1)->level;
}

quint8 Capture::levelBefore(int channel, double time) const
{
    const QVector<Transition> *transitions = channelTransitions(channel);
    if (transitions == nullptr || transitions->isEmpty()) {
        return 0;
    }
    const auto found = std::lower_bound(
        transitions->begin(), transitions->end(), time,
        [](const Transition &transition, double value) { return transition.time < value; });
    if (found == transitions->begin()) {
        return transitions->first().level;
    }
    return (found - 1)->level;
}

} // namespace egt::bus
