#include "headless/src/McpServer.h"

#include "headless/src/Cli.h"
#include "headless/src/ReportFormats.h"
#include "headless/src/Runner.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

#include <iostream>
#include <stdexcept>
#include <string>

namespace egt::headless {
namespace {

constexpr int MAX_MESSAGE_BYTES = 1024 * 1024;
constexpr int MAX_INLINE_RESULTS = 50;
constexpr int MAX_LIST_PLANS = 200;

enum class ReadStatus { Line, Eof, TooLong };

ReadStatus readLine(std::istream &input, QByteArray *line)
{
    line->clear();
    bool any = false;
    bool tooLong = false;
    char ch = 0;
    while (input.get(ch)) {
        any = true;
        if (ch == '\n') {
            return tooLong ? ReadStatus::TooLong : ReadStatus::Line;
        }
        if (line->size() < MAX_MESSAGE_BYTES) {
            line->append(ch);
        } else {
            tooLong = true;
        }
    }
    if (!any) {
        return ReadStatus::Eof;
    }
    return tooLong ? ReadStatus::TooLong : ReadStatus::Line;
}

void logStderr(const QString &message)
{
    std::cerr << "[egt_headless:mcp] " << message.toStdString() << '\n';
    std::cerr.flush();
}

void writeMessage(const QJsonObject &message)
{
    const QByteArray line = QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
    std::cout.write(line.constData(), line.size());
    std::cout.flush();
}

void respondResult(const QJsonValue &id, const QJsonValue &result)
{
    QJsonObject message;
    message.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    message.insert(QStringLiteral("id"), id);
    message.insert(QStringLiteral("result"), result);
    writeMessage(message);
}

void respondError(const QJsonValue &id, int code, const QString &text)
{
    QJsonObject error;
    error.insert(QStringLiteral("code"), code);
    error.insert(QStringLiteral("message"), text);
    QJsonObject message;
    message.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    message.insert(QStringLiteral("id"), id);
    message.insert(QStringLiteral("error"), error);
    writeMessage(message);
}

QJsonObject textResult(const QString &text, bool isError)
{
    QJsonObject content;
    content.insert(QStringLiteral("type"), QStringLiteral("text"));
    content.insert(QStringLiteral("text"), text);
    QJsonArray items;
    items.append(content);
    QJsonObject result;
    result.insert(QStringLiteral("content"), items);
    result.insert(QStringLiteral("isError"), isError);
    return result;
}

QJsonObject initializeResult()
{
    QJsonObject tools;
    QJsonObject capabilities;
    capabilities.insert(QStringLiteral("tools"), tools);
    QJsonObject serverInfo;
    serverInfo.insert(QStringLiteral("name"), QStringLiteral("egt_headless"));
    serverInfo.insert(QStringLiteral("version"), QStringLiteral(EGT_HEADLESS_VERSION));
    QJsonObject result;
    result.insert(QStringLiteral("protocolVersion"), QStringLiteral("2024-11-05"));
    result.insert(QStringLiteral("capabilities"), capabilities);
    result.insert(QStringLiteral("serverInfo"), serverInfo);
    return result;
}

QJsonObject toolRunAutotest()
{
    QJsonObject properties;
    QJsonObject plan;
    plan.insert(QStringLiteral("type"), QStringLiteral("string"));
    plan.insert(QStringLiteral("description"),
                QStringLiteral("产测计划 JSON 文件路径（必填）"));
    properties.insert(QStringLiteral("plan"), plan);

    QJsonObject source;
    source.insert(QStringLiteral("type"), QStringLiteral("string"));
    source.insert(QStringLiteral("description"),
                  QStringLiteral("字节来源，只允许 sim:// 端点；默认 sim://echo"));
    source.insert(QStringLiteral("default"), QStringLiteral("sim://echo"));
    properties.insert(QStringLiteral("source"), source);

    QJsonObject baud;
    baud.insert(QStringLiteral("type"), QStringLiteral("integer"));
    baud.insert(QStringLiteral("minimum"), 1);
    baud.insert(QStringLiteral("maximum"), kMaxBaudRate);
    baud.insert(QStringLiteral("default"), 115200);
    baud.insert(QStringLiteral("description"), QStringLiteral("波特率（模拟端点忽略）"));
    properties.insert(QStringLiteral("baud"), baud);

    QJsonObject outputDir;
    outputDir.insert(QStringLiteral("type"), QStringLiteral("string"));
    outputDir.insert(QStringLiteral("description"),
                     QStringLiteral("输出根目录，报告写入 <dir>/sessions/；默认当前目录"));
    properties.insert(QStringLiteral("outputDir"), outputDir);

    QJsonObject timeoutMs;
    timeoutMs.insert(QStringLiteral("type"), QStringLiteral("integer"));
    timeoutMs.insert(QStringLiteral("minimum"), kMinTimeoutMs);
    timeoutMs.insert(QStringLiteral("maximum"), kMaxTimeoutMs);
    timeoutMs.insert(QStringLiteral("default"), kDefaultTimeoutMs);
    timeoutMs.insert(QStringLiteral("description"), QStringLiteral("整体运行超时（毫秒）"));
    properties.insert(QStringLiteral("timeoutMs"), timeoutMs);

    QJsonArray required;
    required.append(QStringLiteral("plan"));

    QJsonObject schema;
    schema.insert(QStringLiteral("type"), QStringLiteral("object"));
    schema.insert(QStringLiteral("properties"), properties);
    schema.insert(QStringLiteral("required"), required);
    schema.insert(QStringLiteral("additionalProperties"), false);

    QJsonObject tool;
    tool.insert(QStringLiteral("name"), QStringLiteral("run_autotest"));
    tool.insert(QStringLiteral("description"),
                QStringLiteral("在显式命名的 sim:// 端点上运行产测计划并返回摘要 JSON；"
                               "完整报告写入 <outputDir>/sessions/。不会打开真实端口。"));
    tool.insert(QStringLiteral("inputSchema"), schema);
    return tool;
}

QJsonObject toolVersion()
{
    QJsonObject schema;
    schema.insert(QStringLiteral("type"), QStringLiteral("object"));
    schema.insert(QStringLiteral("properties"), QJsonObject{});
    schema.insert(QStringLiteral("additionalProperties"), false);

    QJsonObject tool;
    tool.insert(QStringLiteral("name"), QStringLiteral("version"));
    tool.insert(QStringLiteral("description"),
                QStringLiteral("返回 egt_headless 的名称与版本（无副作用）"));
    tool.insert(QStringLiteral("inputSchema"), schema);
    return tool;
}

QJsonObject toolListPlans()
{
    QJsonObject properties;
    QJsonObject directory;
    directory.insert(QStringLiteral("type"), QStringLiteral("string"));
    directory.insert(QStringLiteral("description"), QStringLiteral("目录；默认当前目录"));
    properties.insert(QStringLiteral("directory"), directory);
    QJsonObject limit;
    limit.insert(QStringLiteral("type"), QStringLiteral("integer"));
    limit.insert(QStringLiteral("minimum"), 1);
    limit.insert(QStringLiteral("maximum"), MAX_LIST_PLANS);
    limit.insert(QStringLiteral("default"), 50);
    properties.insert(QStringLiteral("limit"), limit);

    QJsonObject schema;
    schema.insert(QStringLiteral("type"), QStringLiteral("object"));
    schema.insert(QStringLiteral("properties"), properties);
    schema.insert(QStringLiteral("additionalProperties"), false);

    QJsonObject tool;
    tool.insert(QStringLiteral("name"), QStringLiteral("list_plans"));
    tool.insert(QStringLiteral("description"),
                QStringLiteral("列出目录下的 *.json 计划文件（只读，不递归）"));
    tool.insert(QStringLiteral("inputSchema"), schema);
    return tool;
}

QJsonObject toolsListResult()
{
    QJsonArray tools;
    tools.append(toolRunAutotest());
    tools.append(toolVersion());
    tools.append(toolListPlans());
    QJsonObject result;
    result.insert(QStringLiteral("tools"), tools);
    return result;
}

bool readIntArgument(const QJsonObject &arguments, const QString &name, int fallback,
                     int minimum, int maximum, int *value, QString *error)
{
    const QJsonValue raw = arguments.value(name);
    if (raw.isUndefined() || raw.isNull()) {
        *value = fallback;
        return true;
    }
    if (!raw.isDouble()) {
        *error = QStringLiteral("参数 %1 必须是整数").arg(name);
        return false;
    }
    const double number = raw.toDouble();
    if (number < minimum || number > maximum || number != static_cast<int>(number)) {
        *error = QStringLiteral("参数 %1 必须在 %2..%3 之间").arg(name).arg(minimum).arg(maximum);
        return false;
    }
    *value = static_cast<int>(number);
    return true;
}

QString runAutotestTool(const QJsonObject &arguments)
{
    const QJsonValue planValue = arguments.value(QStringLiteral("plan"));
    if (!planValue.isString() || planValue.toString().trimmed().isEmpty()) {
        throw std::runtime_error("缺少参数 plan（计划 JSON 文件路径）");
    }
    const QString planPath = planValue.toString();
    QString source = QStringLiteral("sim://echo");
    if (arguments.contains(QStringLiteral("source"))) {
        const QJsonValue value = arguments.value(QStringLiteral("source"));
        if (!value.isString() || value.toString().trimmed().isEmpty()) {
            throw std::runtime_error("参数 source 必须是非空字符串");
        }
        source = value.toString();
    }
    if (!source.startsWith(QLatin1String("sim://"))) {
        throw std::runtime_error(
            "MCP 只允许 sim:// 端点；真实端口请用 CLI 的 --port 由用户显式指定");
    }

    int baud = 115200;
    int timeoutMs = kDefaultTimeoutMs;
    QString error;
    if (!readIntArgument(arguments, QStringLiteral("baud"), 115200, 1, kMaxBaudRate, &baud,
                         &error)) {
        throw std::runtime_error(error.toStdString());
    }
    if (!readIntArgument(arguments, QStringLiteral("timeoutMs"), kDefaultTimeoutMs,
                         kMinTimeoutMs, kMaxTimeoutMs, &timeoutMs, &error)) {
        throw std::runtime_error(error.toStdString());
    }
    QString outputDir = QDir::currentPath();
    if (arguments.contains(QStringLiteral("outputDir"))) {
        const QJsonValue value = arguments.value(QStringLiteral("outputDir"));
        if (!value.isString() || value.toString().trimmed().isEmpty()) {
            throw std::runtime_error("参数 outputDir 必须是非空字符串");
        }
        outputDir = value.toString();
    }

    QString planText;
    if (!readPlanFile(planPath, &planText, &error)) {
        throw std::runtime_error(error.toStdString());
    }
    RunRequest request;
    request.planPath = planPath;
    request.planText = planText;
    request.endpoint = source;
    request.baudRate = baud;
    request.workspace = outputDir;
    request.timeoutMs = timeoutMs;
    const RunResult result = executePlan(request);

    QJsonObject summary = runJsonObject(result);
    QJsonArray results = summary.value(QStringLiteral("results")).toArray();
    if (results.size() > MAX_INLINE_RESULTS) {
        QJsonArray limited;
        for (int index = 0; index < MAX_INLINE_RESULTS; ++index) {
            limited.append(results.at(index));
        }
        summary.insert(QStringLiteral("results"), limited);
        summary.insert(QStringLiteral("results_truncated"), true);
    }
    QJsonObject run = summary.value(QStringLiteral("run")).toObject();
    run.insert(QStringLiteral("report_hint"),
               QStringLiteral("完整结果见 report_dir/report.csv 与 transcript.log"));
    summary.insert(QStringLiteral("run"), run);
    return QString::fromUtf8(QJsonDocument(summary).toJson(QJsonDocument::Indented));
}

QString listPlansTool(const QJsonObject &arguments)
{
    QString directory = QDir::currentPath();
    if (arguments.contains(QStringLiteral("directory"))) {
        const QJsonValue value = arguments.value(QStringLiteral("directory"));
        if (!value.isString() || value.toString().trimmed().isEmpty()) {
            throw std::runtime_error("参数 directory 必须是非空字符串");
        }
        directory = value.toString();
    }
    int limit = 50;
    QString error;
    if (!readIntArgument(arguments, QStringLiteral("limit"), 50, 1, MAX_LIST_PLANS, &limit,
                         &error)) {
        throw std::runtime_error(error.toStdString());
    }
    QDir dir(directory);
    if (!dir.exists()) {
        throw std::runtime_error(QStringLiteral("目录不存在：%1").arg(directory).toStdString());
    }
    const QStringList names = dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    QJsonArray plans;
    for (const QString &name : names) {
        if (plans.size() >= limit) {
            break;
        }
        const QFileInfo info(dir.filePath(name));
        QJsonObject item;
        item.insert(QStringLiteral("name"), name);
        item.insert(QStringLiteral("path"), info.absoluteFilePath());
        item.insert(QStringLiteral("size"), static_cast<double>(info.size()));
        plans.append(item);
    }
    QJsonObject root;
    root.insert(QStringLiteral("directory"), dir.absolutePath());
    root.insert(QStringLiteral("count"), plans.size());
    root.insert(QStringLiteral("plans"), plans);
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

QJsonObject callTool(const QString &name, const QJsonObject &arguments)
{
    if (name == QLatin1String("version")) {
        return textResult(versionText(), false);
    }
    if (name == QLatin1String("list_plans")) {
        try {
            return textResult(listPlansTool(arguments), false);
        } catch (const std::exception &failure) {
            return textResult(QString::fromStdString(failure.what()), true);
        }
    }
    if (name == QLatin1String("run_autotest")) {
        try {
            return textResult(runAutotestTool(arguments), false);
        } catch (const std::exception &failure) {
            return textResult(QString::fromStdString(failure.what()), true);
        }
    }
    return {};
}

void handleMessage(const QJsonObject &request)
{
    const bool isNotification = !request.contains(QStringLiteral("id"));
    const QJsonValue id = request.value(QStringLiteral("id"));
    const QJsonValue methodValue = request.value(QStringLiteral("method"));
    if (!methodValue.isString()) {
        if (!isNotification) {
            respondError(id, -32600, QStringLiteral("无效请求：缺少 method"));
        }
        return;
    }
    const QString method = methodValue.toString();

    if (method == QLatin1String("initialize")) {
        if (!isNotification) {
            respondResult(id, initializeResult());
        }
        return;
    }
    if (method == QLatin1String("notifications/initialized")
        || method == QLatin1String("notifications/cancelled")) {
        return;
    }
    if (method == QLatin1String("ping") || method == QLatin1String("logging/setLevel")) {
        if (!isNotification) {
            respondResult(id, QJsonObject{});
        }
        return;
    }
    if (method == QLatin1String("tools/list")) {
        if (!isNotification) {
            respondResult(id, toolsListResult());
        }
        return;
    }
    if (method == QLatin1String("tools/call")) {
        if (isNotification) {
            return;
        }
        const QJsonValue paramsValue = request.value(QStringLiteral("params"));
        if (!paramsValue.isObject()) {
            respondError(id, -32602, QStringLiteral("无效参数：params 必须是对象"));
            return;
        }
        const QJsonObject params = paramsValue.toObject();
        const QJsonValue nameValue = params.value(QStringLiteral("name"));
        if (!nameValue.isString() || nameValue.toString().isEmpty()) {
            respondError(id, -32602, QStringLiteral("无效参数：缺少工具名"));
            return;
        }
        const QString name = nameValue.toString();
        if (name != QLatin1String("run_autotest") && name != QLatin1String("version")
            && name != QLatin1String("list_plans")) {
            respondError(id, -32602, QStringLiteral("未知工具：%1").arg(name));
            return;
        }
        const QJsonValue argsValue = params.value(QStringLiteral("arguments"));
        if (!argsValue.isUndefined() && !argsValue.isNull() && !argsValue.isObject()) {
            respondError(id, -32602, QStringLiteral("无效参数：arguments 必须是对象"));
            return;
        }
        respondResult(id, callTool(name, argsValue.toObject()));
        return;
    }
    if (isNotification) {
        return;
    }
    respondError(id, -32601, QStringLiteral("未知方法：%1").arg(method));
}

} // namespace

int runMcpStdio()
{
    logStderr(QStringLiteral("stdio 服务已启动（newline-delimited JSON-RPC 2.0）"));
    for (;;) {
        QByteArray line;
        const ReadStatus status = readLine(std::cin, &line);
        if (status == ReadStatus::Eof) {
            logStderr(QStringLiteral("stdin 已关闭，退出"));
            return 0;
        }
        if (status == ReadStatus::TooLong) {
            respondError(QJsonValue(QJsonValue::Null), -32700,
                         QStringLiteral("消息超过 %1 字节").arg(MAX_MESSAGE_BYTES));
            continue;
        }
        const QByteArray trimmed = line.trimmed();
        if (trimmed.isEmpty()) {
            continue;
        }
        QJsonParseError parseError{};
        const QJsonDocument document = QJsonDocument::fromJson(trimmed, &parseError);
        if (document.isNull() || !document.isObject()) {
            respondError(QJsonValue(QJsonValue::Null), -32700,
                         QStringLiteral("JSON 解析失败：%1")
                             .arg(parseError.errorString()));
            continue;
        }
        handleMessage(document.object());
    }
}

} // namespace egt::headless
