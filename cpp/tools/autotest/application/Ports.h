#pragma once

#include "tools/autotest/application/Dtos.h"
#include "tools/autotest/domain/Plan.h"
#include "tools/autotest/domain/Report.h"

#include <QList>

#include <functional>
#include <memory>

namespace egt::autotest {

/// Observer of a run. Every callback runs on the automation worker thread.
class AutotestListener {
public:
    virtual ~AutotestListener() = default;

    virtual void onSnapshot(const RunSnapshot &snapshot) = 0;
    virtual void onResult(const StepResult &result) = 0;
    virtual void onTranscript(const TranscriptEntry &entry) = 0;
};

/// One record from the serial tool, already reduced to what a plan needs.
struct SerialEvent {
    QString sessionId;
    SerialDirection direction = SerialDirection::Rx;
    QByteArray data;
    qint64 wallNs = 0;
};

/// Called on a serial session worker thread; must only enqueue.
class SerialEventListener {
public:
    virtual ~SerialEventListener() = default;
    virtual void onSerialEvent(const SerialEvent &event) = 0;
};

/// The serial tool's published source, narrowed to the automation use cases.
class SerialAutomationPort {
public:
    virtual ~SerialAutomationPort() = default;

    virtual QList<SourceChoice> sessions() = 0;
    virtual bool isEndpointBusy(const QString &endpoint) = 0;
    virtual QString open(const QString &endpoint, int baudRate, const QString &label) = 0;
    virtual void close(const QString &sessionId) = 0;
    virtual int send(const QString &sessionId, const QByteArray &payload) = 0;
    virtual void subscribe(SerialEventListener *listener) = 0;
    virtual void unsubscribe(SerialEventListener *listener) = 0;
};

/// Where one run's plan, verdicts and transcript land.
class ReportPort {
public:
    virtual ~ReportPort() = default;

    virtual QString directory() const = 0;
    virtual void begin(const TestPlan &plan, const QString &planText) = 0;
    virtual void append(const StepResult &result) = 0;
    virtual void transcript(const TranscriptEntry &entry) = 0;
    virtual void finish(const RunSummary &summary) = 0;
    virtual void abort(const QString &reason) = 0;
};

using ReportFactory = std::function<std::unique_ptr<ReportPort>()>;

} // namespace egt::autotest
