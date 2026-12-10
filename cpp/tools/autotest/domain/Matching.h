#pragma once

#include "tools/autotest/domain/Plan.h"

#include <QByteArray>
#include <QString>

namespace egt::autotest {

constexpr int MAX_RESPONSE_BYTES = 1 << 20;

/// RX bytes accumulated for the current step attempt. Bounded: a device that
/// keeps talking after the answer must not grow memory without limit.
class ResponseBuffer {
public:
    ResponseBuffer(const Step &step, QString encoding);

    const QByteArray &data() const { return m_data; }
    bool overflowed() const { return m_overflowed; }
    void reset();

    /// Append `chunk` and report whether the expectation is now satisfied.
    bool feed(const QByteArray &chunk);
    bool matches() const;

private:
    const Step &m_step;
    QString m_encoding;
    QByteArray m_data;
    bool m_overflowed = false;
};

} // namespace egt::autotest
