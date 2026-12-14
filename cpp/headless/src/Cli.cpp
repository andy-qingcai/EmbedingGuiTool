#include "headless/src/Cli.h"

#include <QDir>

namespace egt::headless {
namespace {

Options invalid(const QString &message)
{
    Options options;
    options.mode = Options::Mode::Invalid;
    options.error = message;
    return options;
}

bool takeValue(const QStringList &arguments, int *index, const QString &flag,
               QString *value, QString *error)
{
    if (*index + 1 >= arguments.size()) {
        *error = QStringLiteral("参数 %1 缺少取值").arg(flag);
        return false;
    }
    ++(*index);
    *value = arguments.at(*index);
    if (value->isEmpty()) {
        *error = QStringLiteral("参数 %1 的取值不能为空").arg(flag);
        return false;
    }
    return true;
}

bool parseInt(const QString &text, int minimum, int maximum, int *value)
{
    bool ok = false;
    const int parsed = text.toInt(&ok);
    if (!ok || parsed < minimum || parsed > maximum) {
        return false;
    }
    *value = parsed;
    return true;
}

} // namespace

Options parseArguments(const QStringList &arguments)
{
    Options options;
    options.outputDir = QDir::currentPath();

    bool help = false;
    bool version = false;
    QString mcpProtocol;
    bool hasMcp = false;
    QStringList runOnlyUsed;

    QString error;
    for (int index = 1; index < arguments.size(); ++index) {
        const QString flag = arguments.at(index);
        if (flag == QLatin1String("--help") || flag == QLatin1String("-h")) {
            help = true;
        } else if (flag == QLatin1String("--version") || flag == QLatin1String("-v")) {
            version = true;
        } else if (flag == QLatin1String("--mcp")) {
            if (hasMcp) {
                return invalid(QStringLiteral("参数 --mcp 重复"));
            }
            if (!takeValue(arguments, &index, flag, &mcpProtocol, &error)) {
                return invalid(error);
            }
            hasMcp = true;
        } else if (flag == QLatin1String("--plan")) {
            if (options.hasPlan) {
                return invalid(QStringLiteral("参数 --plan 重复"));
            }
            if (!takeValue(arguments, &index, flag, &options.planPath, &error)) {
                return invalid(error);
            }
            options.hasPlan = true;
            runOnlyUsed.append(flag);
        } else if (flag == QLatin1String("--source")) {
            if (options.hasSource) {
                return invalid(QStringLiteral("参数 --source 重复"));
            }
            if (!takeValue(arguments, &index, flag, &options.sourceEndpoint, &error)) {
                return invalid(error);
            }
            options.hasSource = true;
            runOnlyUsed.append(flag);
        } else if (flag == QLatin1String("--port")) {
            if (options.hasPort) {
                return invalid(QStringLiteral("参数 --port 重复"));
            }
            if (!takeValue(arguments, &index, flag, &options.portEndpoint, &error)) {
                return invalid(error);
            }
            options.hasPort = true;
            runOnlyUsed.append(flag);
        } else if (flag == QLatin1String("--baud")) {
            if (options.hasBaud) {
                return invalid(QStringLiteral("参数 --baud 重复"));
            }
            QString text;
            if (!takeValue(arguments, &index, flag, &text, &error)) {
                return invalid(error);
            }
            if (!parseInt(text, 1, kMaxBaudRate, &options.baudRate)) {
                return invalid(QStringLiteral("--baud 必须是 1..%1 的整数").arg(kMaxBaudRate));
            }
            options.hasBaud = true;
            runOnlyUsed.append(flag);
        } else if (flag == QLatin1String("--out")) {
            if (!takeValue(arguments, &index, flag, &options.outputDir, &error)) {
                return invalid(error);
            }
            runOnlyUsed.append(flag);
        } else if (flag == QLatin1String("--json")) {
            if (options.hasJson) {
                return invalid(QStringLiteral("参数 --json 重复"));
            }
            if (!takeValue(arguments, &index, flag, &options.jsonPath, &error)) {
                return invalid(error);
            }
            options.hasJson = true;
            runOnlyUsed.append(flag);
        } else if (flag == QLatin1String("--junit")) {
            if (options.hasJunit) {
                return invalid(QStringLiteral("参数 --junit 重复"));
            }
            if (!takeValue(arguments, &index, flag, &options.junitPath, &error)) {
                return invalid(error);
            }
            options.hasJunit = true;
            runOnlyUsed.append(flag);
        } else if (flag == QLatin1String("--timeout-ms")) {
            if (options.hasTimeout) {
                return invalid(QStringLiteral("参数 --timeout-ms 重复"));
            }
            QString text;
            if (!takeValue(arguments, &index, flag, &text, &error)) {
                return invalid(error);
            }
            if (!parseInt(text, kMinTimeoutMs, kMaxTimeoutMs, &options.timeoutMs)) {
                return invalid(QStringLiteral("--timeout-ms 必须是 %1..%2 的整数")
                                   .arg(kMinTimeoutMs)
                                   .arg(kMaxTimeoutMs));
            }
            options.hasTimeout = true;
            runOnlyUsed.append(flag);
        } else if (flag.startsWith(QLatin1Char('-'))) {
            return invalid(QStringLiteral("未知参数：%1").arg(flag));
        } else {
            return invalid(QStringLiteral("不支持位置参数：%1").arg(flag));
        }
    }

    if (help) {
        options.mode = Options::Mode::Help;
        return options;
    }
    if (version) {
        options.mode = Options::Mode::Version;
        return options;
    }
    if (hasMcp) {
        if (mcpProtocol != QLatin1String("stdio")) {
            return invalid(QStringLiteral("--mcp 目前只支持 stdio（收到 %1）").arg(mcpProtocol));
        }
        if (!runOnlyUsed.isEmpty()) {
            return invalid(QStringLiteral("--mcp 不能与运行参数一起使用（%1）")
                               .arg(runOnlyUsed.join(QStringLiteral(", "))));
        }
        options.mode = Options::Mode::McpStdio;
        return options;
    }

    if (!options.hasPlan) {
        return invalid(QStringLiteral("缺少 --plan <plan.json>"));
    }
    if (options.hasSource && options.hasPort) {
        return invalid(QStringLiteral("--source 与 --port 只能二选一"));
    }
    if (!options.hasSource && !options.hasPort) {
        return invalid(
            QStringLiteral("必须指定 --source sim://echo 或 --port <endpoint>"
                           "（不会自动打开任何真实端口）"));
    }
    if (options.hasSource && !options.sourceEndpoint.startsWith(QLatin1String("sim://"))) {
        return invalid(QStringLiteral("--source 只接受 sim:// 端点；真实端口请用 --port 显式指定"));
    }
    options.mode = Options::Mode::Run;
    return options;
}

QString endpointFor(const Options &options)
{
    return options.hasSource ? options.sourceEndpoint : options.portEndpoint;
}

QString versionText()
{
    return QStringLiteral("egt_headless %1").arg(QStringLiteral(EGT_HEADLESS_VERSION));
}

QString usageText()
{
    return QStringLiteral(
        "用法：\n"
        "  egt_headless --plan <plan.json> (--source <sim://endpoint> | --port <endpoint>"
        " [--baud <n>])\n"
        "               [--out <dir>] [--json <file>] [--junit <file>] [--timeout-ms <n>]\n"
        "  egt_headless --mcp stdio\n"
        "  egt_headless --help | --version\n"
        "\n"
        "运行产测计划（QCoreApplication，无 GUI）：\n"
        "  --plan <file>       产测计划 JSON（用产测领域解析器校验）\n"
        "  --source <endpoint> 只接受 sim:// 端点（sim://echo 为安全回显）\n"
        "  --port <endpoint>   用户点名的真实端口；不指定就不会打开任何真实端口\n"
        "  --baud <n>          波特率，1..%1，默认 115200\n"
        "  --out <dir>         工作区根目录，报告写入 <dir>/sessions/autotest_*，默认当前目录\n"
        "  --json <file>       额外写运行摘要 JSON\n"
        "  --junit <file>      额外写 JUnit XML\n"
        "  --timeout-ms <n>    整体运行超时，%2..%3，默认 %4\n"
        "\n"
        "MCP（stdio，newline-delimited JSON-RPC 2.0）：\n"
        "  --mcp stdio         只提供只读工具；run_autotest 只允许 sim:// 端点\n"
        "\n"
        "退出码：0 全部通过；1 有失败/超时/运行错误；2 用法或启动错误。\n")
        .arg(kMaxBaudRate)
        .arg(kMinTimeoutMs)
        .arg(kMaxTimeoutMs)
        .arg(kDefaultTimeoutMs);
}

} // namespace egt::headless
