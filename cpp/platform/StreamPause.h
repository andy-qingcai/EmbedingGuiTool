#pragma once

#include <QString>

namespace egt {

/// notified on the GUI thread when a session's analysis pause changes.
class IStreamPauseListener {
public:
    virtual ~IStreamPauseListener() = default;
    virtual void onStreamPaused(const QString &sessionId, bool paused) = 0;
};

/// Cross-tool freeze for analysis.
///
/// A serial view's pause button freezes its text display, but the plot must
/// freeze too: otherwise the x axis keeps following new samples while the
/// pointer is trying to inspect one record. The producing tool owns the
/// per-session state; consumers register a listener and stop appending data
/// while a session they display is paused. The port itself keeps receiving
/// and capturing; pausing is a view/consumer concern.
class IStreamPauseController {
public:
    virtual ~IStreamPauseController() = default;

    virtual void setPaused(const QString &sessionId, bool paused) = 0;
    virtual bool isPaused(const QString &sessionId) const = 0;

    /// GUI thread only. The listener must outlive its registration.
    virtual void addListener(IStreamPauseListener *listener) = 0;
    virtual void removeListener(IStreamPauseListener *listener) = 0;
};

} // namespace egt
