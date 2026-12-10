#pragma once

#include "tools/autotest/domain/Plan.h"
#include "tools/autotest/domain/Report.h"

#include <QByteArray>
#include <QMetaType>
#include <QString>

#include <optional>

namespace egt::autotest {

enum class RunState { Idle, Running, Stopping, Finished, Stopped, Error };

inline bool isActive(RunState state)
{
    return state == RunState::Running || state == RunState::Stopping;
}

QString runStateText(RunState state);

enum class SerialDirection { Tx, Rx, Sys };

QString serialDirectionText(SerialDirection direction);

/// One serial session the tool may attach to.
struct SourceChoice {
    QString sessionId;
    QString label;
    bool isOpen = false;
};

/// Published state of the automation tool (replaced atomically on change).
struct RunSnapshot {
    quint64 revision = 0;
    RunState state = RunState::Idle;
    QString planName;
    std::optional<QString> sourceId;
    std::optional<QString> sourceLabel;
    int iteration = 0;
    int totalIterations = 0;
    int stepIndex = 0;
    int totalSteps = 0;
    QString currentStep;
    int passed = 0;
    int failed = 0;
    int skipped = 0;
    std::optional<QString> error;
    std::optional<QString> reportDir;
    qint64 startedNs = 0;
    qint64 finishedNs = 0;
    int droppedResults = 0;
    int droppedEvents = 0;
};

/// One TX/RX line or a tool notice, for the live transcript.
struct TranscriptEntry {
    qint64 wallNs = 0;
    SerialDirection direction = SerialDirection::Sys;
    QByteArray data;
};

} // namespace egt::autotest

Q_DECLARE_METATYPE(egt::autotest::RunSnapshot)
Q_DECLARE_METATYPE(egt::autotest::StepResult)
Q_DECLARE_METATYPE(egt::autotest::TranscriptEntry)
