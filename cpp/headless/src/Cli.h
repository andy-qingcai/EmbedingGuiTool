#pragma once

#include <QString>
#include <QStringList>

#ifndef EGT_HEADLESS_VERSION
#define EGT_HEADLESS_VERSION "0.1.0"
#endif

namespace egt::headless {

inline constexpr int kDefaultTimeoutMs = 300000;
inline constexpr int kMinTimeoutMs = 100;
inline constexpr int kMaxTimeoutMs = 3600000;
inline constexpr int kMaxBaudRate = 20000000;

/// What `main()` should do after parsing the command line.
struct Options {
    enum class Mode { Help, Version, Run, McpStdio, Invalid };

    Mode mode = Mode::Run;
    /// Set when mode == Invalid; a complete sentence for stderr.
    QString error;

    QString planPath;
    /// `--source` is deliberately restricted to `sim://` endpoints; a real
    /// device must be named with `--port`.
    QString sourceEndpoint;
    QString portEndpoint;
    int baudRate = 115200;
    /// Workspace root. Reports land in `<outputDir>/sessions/`; defaults to the
    /// current working directory.
    QString outputDir;
    QString jsonPath;
    QString junitPath;
    int timeoutMs = kDefaultTimeoutMs;

    bool hasPlan = false;
    bool hasSource = false;
    bool hasPort = false;
    bool hasBaud = false;
    bool hasJson = false;
    bool hasJunit = false;
    bool hasTimeout = false;
};

/// Parse argv without touching the filesystem. `arguments` includes the
/// program name at index 0. Never opens a port by itself: `Run` mode always
/// names its source explicitly.
Options parseArguments(const QStringList &arguments);

/// The endpoint a Run-mode invocation should open.
QString endpointFor(const Options &options);

QString usageText();
QString versionText();

} // namespace egt::headless
