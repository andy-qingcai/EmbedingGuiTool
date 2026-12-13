#pragma once

#include "tools/bus/domain/Capture.h"
#include "tools/bus/domain/DecodeConfig.h"
#include "tools/bus/domain/Event.h"

#include <QString>
#include <QVector>

namespace egt::bus {

/// Events a decode keeps for the display. Statistics count everything beyond
/// this cap as well; only the stored rows stop.
inline constexpr int kMaxEvents = 50000;

struct DecodeLimits {
    int maxEvents = kMaxEvents;
};

struct DecodeResult {
    bool ok = false;
    QString error;
    QVector<BusEvent> events;
    DecodeStats stats;
    bool truncated = false;
};

/// Run the decoder selected by `config` over `capture`. Invalid configuration
/// or a channel that is not in the capture returns ok=false with a sentence;
/// an empty capture is a valid decode with zero events.
DecodeResult runDecode(const Capture &capture, const BusDecodeConfig &config,
                       DecodeLimits limits = {});

} // namespace egt::bus
