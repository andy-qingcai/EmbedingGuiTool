#pragma once

#include "application/DebugPorts.h"

#include <QString>

namespace egt::debug {

/// Runs ``addr2line -f -C -e <elf> <address>`` directly (no shell), with a
/// bounded runtime and output. A missing tool, a timeout or a non-zero exit
/// is reported through ``SourceLocation::error``; it is never treated as an
/// empty answer.
class SourceLocator final : public SourceLocatorPort {
public:
    static constexpr int DefaultTimeoutMs = 2000;
    static constexpr int MaxOutputBytes = 64 * 1024;

    explicit SourceLocator(QString elfPath, QString toolPath = QString(),
                           int timeoutMs = DefaultTimeoutMs);

    SourceLocation locate(quint64 address) override;

    QString elfPath() const { return m_elfPath; }
    /// The configured tool, or ``addr2line`` when empty.
    QString toolPath() const;

private:
    QString m_elfPath;
    QString m_toolPath;
    int m_timeoutMs = DefaultTimeoutMs;
};

/// Production factory: every loaded ELF gets its own locator.
class Addr2LineLocatorFactory final : public SourceLocatorFactoryPort {
public:
    std::unique_ptr<SourceLocatorPort> create(const QString &elfPath,
                                              const QString &toolPath) override;
};

} // namespace egt::debug
