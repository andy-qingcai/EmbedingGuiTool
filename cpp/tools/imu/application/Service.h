#pragma once

#include "tools/imu/application/Facade.h"
#include "tools/imu/application/Ports.h"
#include "tools/imu/application/Worker.h"

#include <QObject>
#include <QString>

#include <memory>
#include <mutex>
#include <vector>

namespace egt::imu::application {

/// Owns the worker, the source ports and the listener list.
///
/// Every public method runs on the GUI thread; the worker publishes snapshots
/// and outcomes on its own thread and the listener calls simply forward to the
/// presentation bridge (which only enqueues). Validation failures throw
/// `std::runtime_error` with a Chinese message.
class ImuService final : public QObject, public ImuApi, public ImuSourcePort::Listener {
    Q_OBJECT
public:
    ImuService(std::unique_ptr<ImuSourcePort> serial,
               std::unique_ptr<SimulatorPort> simulator, QObject *parent = nullptr);
    ~ImuService() override;

    QList<SourceChoice> listSources() override;
    bool isEndpointBusy(const QString &endpoint) override;
    void attachSource(const QString &choiceId) override;
    QString openSerial(const QString &endpoint, int baudRate, bool capture) override;
    void detachSource() override;
    void startSimulator(int rateHz) override;
    void stopSimulator() override;
    bool simulatorActive() const override;
    void sendCommand(CommandAction action, int arg = 0) override;
    ImuSnapshot snapshot() override;
    Unsubscribe subscribe(ImuListener *listener) override;
    void shutdown(double timeoutS = 2.0) override;

    // ImuSourcePort::Listener (source/worker thread): enqueue only.
    void onSourceBytes(const QByteArray &bytes) override;

private:
    void requireAlive() const;
    void detachSerialOnly();
    void stopSimulatorOnly();
    void handleSnapshot(const ImuSnapshot &snapshot);
    void handleOutcome(const CommandOutcome &outcome);
    void handleLog(const QString &line);
    void routeResend(const QByteArray &frame);
    void markAttached(const QString &label, bool simulator);

    std::unique_ptr<ImuSourcePort> m_serial;
    std::unique_ptr<SimulatorPort> m_simulator;
    std::unique_ptr<ImuWorker> m_worker;

    bool m_simulatorActive = false;
    bool m_attached = false;
    QString m_activeLabel;
    quint8 m_nextSeq = 0;
    bool m_shutDown = false;

    mutable std::mutex m_listenersMutex;
    std::vector<ImuListener *> m_listeners;
};

} // namespace egt::imu::application
