#pragma once

#include <QString>
#include <QVector>

#include <memory>
#include <utility>

namespace egt::bus {

/// Protocols this file-only analyzer understands in v1.
enum class BusProtocol { Uart, I2c, Spi };

QString protocolKey(BusProtocol protocol);
QString protocolTitle(BusProtocol protocol);

/// Stable event kind keys. They are part of the displayed model and of the CSV
/// export, so they do not change with UI wording.
namespace kinds {
inline constexpr const char *kUartByte = "uart.byte";
inline constexpr const char *kUartError = "uart.error";
inline constexpr const char *kI2cStart = "i2c.start";
inline constexpr const char *kI2cRepeatStart = "i2c.repeat-start";
inline constexpr const char *kI2cStop = "i2c.stop";
inline constexpr const char *kI2cAddress = "i2c.address";
inline constexpr const char *kI2cData = "i2c.data";
inline constexpr const char *kI2cTransfer = "i2c.transfer";
inline constexpr const char *kI2cError = "i2c.error";
inline constexpr const char *kSpiWord = "spi.word";
inline constexpr const char *kSpiTransfer = "spi.transfer";
inline constexpr const char *kSpiError = "spi.error";
} // namespace kinds

/// One decoded protocol event. `time` is the event start in capture seconds.
/// `kind` is one of the stable keys above; `summary` is a one-line value and
/// `detail` explains the sample points, direction or addresses. `error` marks
/// protocol violations (framing, parity, partial transaction, CS mid-word),
/// not a NACK (which is a normal bus response and appears in the summary).
struct BusEvent {
    double time = 0.0;
    BusProtocol protocol = BusProtocol::Uart;
    QString kind;
    QString summary;
    QString detail;
    bool error = false;
};

inline bool operator==(const BusEvent &left, const BusEvent &right)
{
    return left.time == right.time && left.protocol == right.protocol
        && left.kind == right.kind && left.summary == right.summary
        && left.detail == right.detail && left.error == right.error;
}

inline bool operator!=(const BusEvent &left, const BusEvent &right)
{
    return !(left == right);
}

/// Counters over everything a decode saw, including events beyond the stored
/// row cap: the numbers stay complete while the event vector is bounded.
struct DecodeStats {
    int events = 0;
    int errors = 0;

    int uartBytes = 0;
    int uartParityErrors = 0;
    int uartFramingErrors = 0;

    int i2cTransactions = 0;
    int i2cAddresses = 0;
    int i2cDataBytes = 0;
    int i2cNacks = 0;
    int i2cRepeatedStarts = 0;

    int spiTransfers = 0;
    int spiWords = 0;
    int spiErrors = 0;
};

/// Bounded event accumulator: counts every event, stores only the first
/// `maxEvents` and remembers that it truncated.
class EventSink {
public:
    EventSink(QVector<BusEvent> *events, int maxEvents, DecodeStats *stats)
        : m_events(events), m_maxEvents(maxEvents < 0 ? 0 : maxEvents), m_stats(stats)
    {
    }

    void push(BusEvent event)
    {
        ++m_stats->events;
        if (event.error) {
            ++m_stats->errors;
        }
        if (int(m_events->size()) >= m_maxEvents) {
            m_truncated = true;
            return;
        }
        m_events->append(std::move(event));
    }

    bool truncated() const { return m_truncated; }

private:
    QVector<BusEvent> *m_events = nullptr;
    int m_maxEvents = 0;
    DecodeStats *m_stats = nullptr;
    bool m_truncated = false;
};

} // namespace egt::bus
