#pragma once

#include "tools/imu/domain/Messages.h"

#include <QList>
#include <QMetaType>
#include <QString>
#include <QtGlobal>

namespace egt::imu::application {

/// User-visible command buttons. Mapped to protocol codes in the service so the
/// presentation never hard-codes wire values.
enum class CommandAction {
    StartStream,
    StopStream,
    SaveParams,
    GyroCal,
    AccelCal,
    SoftReset,
    ClearErrors,
    Recenter,
};

enum class OutcomeKind {
    AckOk,
    AckRejected,
    Timeout,
    SendFailed,
    CalResult,
};

/// One command lifecycle result (ACK, calibration result, timeout, send error).
struct CommandOutcome {
    CommandAction action = CommandAction::StartStream;
    OutcomeKind kind = OutcomeKind::AckOk;
    quint8 cmdType = 0;
    quint8 seq = 0;
    int ackResult = 0; // 0 OK, 1 ERROR, 2 BUSY, 3 BAD_PARAM, 4 TIMEOUT
    float values[3] = {0.0F, 0.0F, 0.0F};
    float quality = 0.0F;
    QString text;
};

/// An already-open (or opening) serial session a consumer may attach to.
struct SourceChoice {
    QString id;
    QString label;
    int baudRate = 460800;
    bool open = false;
};

/// Everything the pane needs, published at 30 Hz. `window` is bounded by the
/// worker (last kChartWindow samples) so a slow GUI cannot make it grow.
struct ImuSnapshot {
    bool hasSource = false;
    bool simulator = false;
    QString sourceLabel;

    bool hasSample = false;
    domain::ImuSample lastSample;

    double gyroDps[3] = {0.0, 0.0, 0.0};
    double accelG[3] = {0.0, 0.0, 0.0};
    double accelNormG = 0.0;
    double tempC = 0.0;
    double attitudeDeg[3] = {0.0, 0.0, 0.0};

    double rateHz = 0.0;
    quint64 samples = 0;
    quint64 lostSamples = 0;
    quint64 gapEvents = 0;
    quint64 seqResets = 0;
    quint64 crcErrors = 0;
    quint64 badFrames = 0;
    quint64 droppedBytes = 0;
    int queuedBytes = 0;

    bool hasStatus = false;
    quint8 deviceState = 0;
    quint8 errorFlags = 0;
    quint16 fwVersion = 0;
    quint16 hwId = 0;
    quint16 deviceRateHz = 0;
    quint32 uptimeMs = 0;

    bool streamActive = false;
    QString lastOutcome;
    QList<domain::ImuSample> window;
};

} // namespace egt::imu::application

Q_DECLARE_METATYPE(egt::imu::application::ImuSnapshot)
Q_DECLARE_METATYPE(egt::imu::application::CommandOutcome)
