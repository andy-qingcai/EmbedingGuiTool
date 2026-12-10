#pragma once

#include <QByteArray>
#include <QString>

namespace egt::autotest {

enum class Verdict { Pass, Fail, Skip };

QString verdictText(Verdict verdict);

/// One executed step, with the exact bytes sent and received for its verdict.
struct StepResult {
    int iteration = 0; // 1-based
    int index = 0;     // 0-based action index
    QString name;
    Verdict verdict = Verdict::Pass;
    int attempts = 0;
    qint64 elapsedMs = 0;
    QByteArray sent;
    QByteArray received;
    QString error;
    QString path;

    bool passed() const { return verdict == Verdict::Pass; }
};

/// Final counters of a run; `reportDir` is empty when nothing was written.
struct RunSummary {
    QString planName;
    qint64 startedNs = 0;
    qint64 finishedNs = 0;
    int passed = 0;
    int failed = 0;
    int skipped = 0;
    QString reportDir;

    int total() const { return passed + failed + skipped; }
};

} // namespace egt::autotest
