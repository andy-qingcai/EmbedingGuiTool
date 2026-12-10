#pragma once

#include "tools/autotest/application/Ports.h"

#include <QFile>
#include <QString>

namespace egt::autotest {

/// `ReportPort` implementation: one directory per run under
/// `<workspace>/sessions/autotest_<timestamp>/`, with report.csv (UTF-8 BOM),
/// transcript.log, plan.json, summary.txt and error.txt.
///
/// Only the automation worker thread calls this object, one run at a time.
/// Files are flushed per row so a crash still leaves the verdicts reached.
class ReportWriter final : public ReportPort {
public:
    explicit ReportWriter(QString sessionsRoot);
    ~ReportWriter() override;

    QString directory() const override;
    void begin(const TestPlan &plan, const QString &planText) override;
    void append(const StepResult &result) override;
    void transcript(const TranscriptEntry &entry) override;
    void finish(const RunSummary &summary) override;
    void abort(const QString &reason) override;

private:
    QString makeDirectory();
    void closeFiles();
    void writeCsvRow(const QStringList &fields);
    QString payload(const QByteArray &data) const;

    QString m_root;
    QString m_dir;
    QFile m_csv;
    QFile m_transcript;
    QString m_encoding = QStringLiteral("utf-8");
};

} // namespace egt::autotest
