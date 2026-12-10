#include "tools/autotest/domain/Plan.h"

#include "tools/autotest/domain/Hex.h"
#include "tools/autotest/domain/TextCodec.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <functional>

namespace egt::autotest {
namespace {

const QStringList kSaveIntFormats = {
    QStringLiteral("s16be"), QStringLiteral("s16le"), QStringLiteral("s32be"),
    QStringLiteral("s32le"), QStringLiteral("u16be"), QStringLiteral("u16le"),
    QStringLiteral("u32be"), QStringLiteral("u32le"), QStringLiteral("u8"),
};

const QStringList kConditionOps = {
    QStringLiteral("!="), QStringLiteral("<"),  QStringLiteral("<="), QStringLiteral("=="),
    QStringLiteral(">"),  QStringLiteral(">="), QStringLiteral("exists"),
    QStringLiteral("not_exists"),
};

const QRegularExpression &placeholderRegex()
{
    static const QRegularExpression regex(
        QStringLiteral("\\{\\{\\s*([A-Za-z_][A-Za-z0-9_]*)\\s*\\}\\}"));
    return regex;
}

const QRegularExpression &identifierRegex()
{
    static const QRegularExpression regex(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    return regex;
}

const QRegularExpression &saveHexRegex()
{
    static const QRegularExpression regex(QStringLiteral("^\\s*(\\d+)\\s*:\\s*(\\d+)\\s*$"));
    return regex;
}

QString join(const QStringList &items)
{
    return items.join(QStringLiteral(", "));
}

QString pyRepr(const QJsonValue &value)
{
    if (value.isString()) {
        return QStringLiteral("'%1'").arg(value.toString());
    }
    if (value.isBool()) {
        return value.toBool() ? QStringLiteral("True") : QStringLiteral("False");
    }
    if (value.isDouble()) {
        const double number = value.toDouble();
        if (std::floor(number) == number && std::abs(number) < 1e15) {
            return QString::number(static_cast<qint64>(number));
        }
        return QString::number(number, 'g', 15);
    }
    if (value.isNull()) {
        return QStringLiteral("None");
    }
    if (value.isArray()) {
        return QStringLiteral("[...]");
    }
    if (value.isObject()) {
        return QStringLiteral("{...}");
    }
    return QStringLiteral("undefined");
}

QString requireText(const QJsonValue &value, const QString &field, int limit, bool allowEmpty = false)
{
    if (!value.isString()) {
        throw PlanError(QStringLiteral("%1 必须是字符串").arg(field).toStdString());
    }
    const QString text = value.toString();
    if (!allowEmpty && text.trimmed().isEmpty()) {
        throw PlanError(QStringLiteral("%1 不能为空").arg(field).toStdString());
    }
    if (text.size() > limit) {
        throw PlanError(
            QStringLiteral("%1 太长（最多 %2 个字符）").arg(field).arg(limit).toStdString());
    }
    return text;
}

int requireInt(const QJsonValue &value, const QString &field, int low, int high)
{
    if (!value.isDouble()) {
        throw PlanError(QStringLiteral("%1 必须是整数").arg(field).toStdString());
    }
    const double number = value.toDouble();
    if (!std::isfinite(number) || std::floor(number) != number) {
        throw PlanError(QStringLiteral("%1 必须是整数").arg(field).toStdString());
    }
    if (number < low || number > high) {
        throw PlanError(
            QStringLiteral("%1 必须在 %2..%3 之间").arg(field).arg(low).arg(high).toStdString());
    }
    return static_cast<int>(number);
}

bool requireBool(const QJsonValue &value, const QString &field)
{
    if (!value.isBool()) {
        throw PlanError(QStringLiteral("%1 必须是 true 或 false").arg(field).toStdString());
    }
    return value.toBool();
}

double requireNumber(const QJsonValue &value, const QString &field)
{
    if (!value.isDouble()) {
        throw PlanError(QStringLiteral("%1 必须是数字").arg(field).toStdString());
    }
    return value.toDouble();
}

QString requireIdentifier(const QJsonValue &value, const QString &field)
{
    const QString text = requireText(value, field, MAX_STEP_NAME_CHARS);
    if (!identifierRegex().match(text).hasMatch()) {
        throw PlanError(QStringLiteral("%1 必须是字母/下划线开头的标识符：'%2'")
                            .arg(field, text)
                            .toStdString());
    }
    return text;
}

QSet<QString> placeholders(const QString &text)
{
    QSet<QString> names;
    QRegularExpressionMatchIterator it = placeholderRegex().globalMatch(text);
    while (it.hasNext()) {
        names.insert(it.next().captured(1));
    }
    return names;
}

QStringList unknownKeys(const QJsonObject &object, const QSet<QString> &allowed)
{
    QStringList unknown;
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        if (!allowed.contains(it.key())) {
            unknown.append(it.key());
        }
    }
    unknown.sort();
    return unknown;
}

void throwUnknown(const QString &path, const QJsonObject &object, const QSet<QString> &allowed)
{
    const QStringList unknown = unknownKeys(object, allowed);
    if (!unknown.isEmpty()) {
        throw PlanError(
            QStringLiteral("%1 有未知字段：%2").arg(path, join(unknown)).toStdString());
    }
}

QString stepPath(const QString &path, int index)
{
    return QStringLiteral("%1[%2]").arg(path).arg(index + 1);
}

QString stepName(const QJsonObject &raw, int index, const QString &path)
{
    const QJsonValue value = raw.contains(QStringLiteral("name"))
        ? raw.value(QStringLiteral("name"))
        : QJsonValue(QStringLiteral("步骤 %1").arg(index + 1));
    return requireText(value, QStringLiteral("%1 的名称").arg(path), MAX_STEP_NAME_CHARS);
}

std::optional<QJsonValue> optionalValue(const QJsonObject &object, const QString &key)
{
    if (!object.contains(key)) {
        return std::nullopt;
    }
    const QJsonValue value = object.value(key);
    if (value.isNull() || value.isUndefined()) {
        return std::nullopt;
    }
    return value;
}

struct SendParts {
    std::optional<QByteArray> resolved;
    std::optional<QString> text;
    std::optional<QString> hex;
};

SendParts parseSend(const QJsonObject &raw, const QString &encoding)
{
    SendParts parts;
    const std::optional<QJsonValue> textValue = optionalValue(raw, QStringLiteral("send"));
    const std::optional<QJsonValue> hexValue = optionalValue(raw, QStringLiteral("send_hex"));
    const QString name = raw.value(QStringLiteral("name")).toString();
    if (textValue.has_value() && hexValue.has_value()) {
        throw PlanError(
            QStringLiteral("步骤「%1」不能同时有 send 和 send_hex").arg(name).toStdString());
    }
    if (textValue.has_value()) {
        const QString text = requireText(*textValue, QStringLiteral("发送文本"), MAX_PAYLOAD_BYTES);
        if (!placeholders(text).isEmpty()) {
            parts.text = text;
            return parts;
        }
        QByteArray payload;
        QString error;
        if (!encodeText(text, encoding, &payload, &error)) {
            throw PlanError(QStringLiteral("发送文本无法用 %1 编码：%2")
                                .arg(encoding, error)
                                .toStdString());
        }
        parts.resolved = payload;
        return parts;
    }
    if (hexValue.has_value()) {
        const QString text = requireText(*hexValue, QStringLiteral("发送 HEX"),
                                         MAX_PAYLOAD_BYTES * 3);
        if (!placeholders(text).isEmpty()) {
            parts.hex = text;
            return parts;
        }
        QByteArray payload;
        QString error;
        if (!parseHex(text, &payload, &error)) {
            throw PlanError(
                QStringLiteral("发送 HEX 格式错误：%1").arg(error).toStdString());
        }
        if (payload.isEmpty()) {
            throw PlanError(QStringLiteral("发送 HEX 不能为空").toStdString());
        }
        if (payload.size() > MAX_PAYLOAD_BYTES) {
            throw PlanError(
                QStringLiteral("发送超过 %1 字节").arg(MAX_PAYLOAD_BYTES).toStdString());
        }
        parts.resolved = payload;
    }
    return parts;
}

std::optional<QByteArray> bytesFromStep(const QJsonObject &raw, const QString &textKey,
                                        const QString &hexKey, const QString &encoding,
                                        const QString &what)
{
    const std::optional<QJsonValue> textValue = optionalValue(raw, textKey);
    const std::optional<QJsonValue> hexValue = optionalValue(raw, hexKey);
    const QString name = raw.value(QStringLiteral("name")).toString();
    if (textValue.has_value() && hexValue.has_value()) {
        throw PlanError(QStringLiteral("步骤「%1」不能同时有 %2 和 %3")
                            .arg(name, textKey, hexKey)
                            .toStdString());
    }
    if (!textValue.has_value() && !hexValue.has_value()) {
        return std::nullopt;
    }
    QByteArray payload;
    if (textValue.has_value()) {
        const QString text = requireText(*textValue, what + QStringLiteral("文本"),
                                         MAX_PAYLOAD_BYTES);
        QString error;
        if (!encodeText(text, encoding, &payload, &error)) {
            throw PlanError(QStringLiteral("%1文本无法用 %2 编码：%3")
                                .arg(what, encoding, error)
                                .toStdString());
        }
    } else {
        const QString text = requireText(*hexValue, what + QStringLiteral(" HEX"),
                                         MAX_PAYLOAD_BYTES * 3);
        QString error;
        if (!parseHex(text, &payload, &error)) {
            throw PlanError(QStringLiteral("%1 HEX 格式错误：%2")
                                .arg(what, error)
                                .toStdString());
        }
        if (payload.isEmpty()) {
            throw PlanError(
                QStringLiteral("%1 HEX 不能为空").arg(what).toStdString());
        }
    }
    if (payload.size() > MAX_PAYLOAD_BYTES) {
        throw PlanError(
            QStringLiteral("%1 超过 %2 字节").arg(what).arg(MAX_PAYLOAD_BYTES).toStdString());
    }
    return payload;
}

std::optional<SaveSpec> parseSave(const QJsonObject &raw)
{
    const std::optional<QJsonValue> nameValue = optionalValue(raw, QStringLiteral("save"));
    const std::optional<QJsonValue> regexValue = optionalValue(raw, QStringLiteral("save_regex"));
    const std::optional<QJsonValue> hexValue = optionalValue(raw, QStringLiteral("save_hex"));
    const std::optional<QJsonValue> intValue = optionalValue(raw, QStringLiteral("save_int"));
    if (!nameValue.has_value()) {
        if (regexValue.has_value() || hexValue.has_value() || intValue.has_value()) {
            throw PlanError(
                QStringLiteral("save_regex / save_hex / save_int 需要同时给 save")
                    .toStdString());
        }
        return std::nullopt;
    }
    SaveSpec spec;
    spec.name = requireIdentifier(*nameValue, QStringLiteral("save"));
    if (regexValue.has_value() == hexValue.has_value()) {
        throw PlanError(QStringLiteral("变量「%1」必须且只能给 save_regex 或 save_hex 之一")
                            .arg(spec.name)
                            .toStdString());
    }
    if (regexValue.has_value()) {
        const QString pattern = requireText(
            *regexValue, QStringLiteral("变量「%1」的 save_regex").arg(spec.name), 4096);
        QRegularExpression regex(pattern);
        if (!regex.isValid()) {
            throw PlanError(QStringLiteral("变量「%1」的 save_regex 不是合法正则：%2")
                                .arg(spec.name, regex.errorString())
                                .toStdString());
        }
        if (regex.captureCount() != 1) {
            throw PlanError(QStringLiteral("变量「%1」的 save_regex 必须正好有一个捕获组")
                                .arg(spec.name)
                                .toStdString());
        }
        spec.regex = regex;
    } else {
        const QString text = hexValue->isString() ? hexValue->toString()
                                                  : pyRepr(*hexValue);
        const QRegularExpressionMatch match = saveHexRegex().match(text);
        if (!match.hasMatch()) {
            throw PlanError(QStringLiteral("变量「%1」的 save_hex 必须是 \"偏移:长度\"（如 3:2）")
                                .arg(spec.name)
                                .toStdString());
        }
        bool ok = false;
        const qint64 offset = match.captured(1).toLongLong(&ok);
        if (!ok) {
            throw PlanError(QStringLiteral("变量「%1」的 save_hex 必须是 \"偏移:长度\"（如 3:2）")
                                .arg(spec.name)
                                .toStdString());
        }
        const qint64 length = match.captured(2).toLongLong(&ok);
        if (!ok || length < 1 || length > MAX_PAYLOAD_BYTES) {
            throw PlanError(QStringLiteral("变量「%1」的 save_hex 长度必须在 1..%2")
                                .arg(spec.name)
                                .arg(MAX_PAYLOAD_BYTES)
                                .toStdString());
        }
        spec.hexOffset = offset;
        spec.hexLength = length;
    }
    if (intValue.has_value()) {
        if (!intValue->isString() || !kSaveIntFormats.contains(intValue->toString())) {
            throw PlanError(QStringLiteral("变量「%1」的 save_int 必须是 %2 之一")
                                .arg(spec.name, join(kSaveIntFormats))
                                .toStdString());
        }
        spec.integerFormat = intValue->toString();
    }
    return spec;
}

std::optional<AssertionSpec> parseAssertions(const QJsonObject &raw,
                                             const std::optional<SaveSpec> &save)
{
    const std::optional<QJsonValue> minimum = optionalValue(raw, QStringLiteral("min"));
    const std::optional<QJsonValue> maximum = optionalValue(raw, QStringLiteral("max"));
    const std::optional<QJsonValue> equals = optionalValue(raw, QStringLiteral("equals"));
    if (!minimum.has_value() && !maximum.has_value() && !equals.has_value()) {
        return std::nullopt;
    }
    if (!save.has_value() || !save->integerFormat.has_value()) {
        throw PlanError(QStringLiteral("min / max / equals 需要 save 且 save_int").toStdString());
    }
    AssertionSpec spec;
    if (minimum.has_value()) {
        spec.minimum = requireNumber(*minimum, QStringLiteral("min"));
    }
    if (maximum.has_value()) {
        spec.maximum = requireNumber(*maximum, QStringLiteral("max"));
    }
    if (equals.has_value()) {
        spec.equals = requireNumber(*equals, QStringLiteral("equals"));
    }
    if (spec.minimum.has_value() && spec.maximum.has_value() && *spec.minimum > *spec.maximum) {
        throw PlanError(QStringLiteral("min 不能大于 max").toStdString());
    }
    return spec;
}

Condition parseCondition(const QJsonValue &value, const QString &field)
{
    if (!value.isObject()) {
        throw PlanError(QStringLiteral("%1 必须是 JSON 对象").arg(field).toStdString());
    }
    const QJsonObject raw = value.toObject();
    const QSet<QString> allowed = {QStringLiteral("var"), QStringLiteral("op"),
                                   QStringLiteral("value")};
    throwUnknown(field, raw, allowed);
    Condition condition;
    condition.var = requireIdentifier(raw.value(QStringLiteral("var")),
                                      field + QStringLiteral(".var"));
    const QJsonValue op = raw.value(QStringLiteral("op"));
    if (!op.isString() || !kConditionOps.contains(op.toString())) {
        throw PlanError(QStringLiteral("%1.op 必须是 %2 之一")
                            .arg(field, join(kConditionOps))
                            .toStdString());
    }
    condition.op = op.toString();
    if (condition.op == QStringLiteral("exists")
        || condition.op == QStringLiteral("not_exists")) {
        if (raw.contains(QStringLiteral("value"))) {
            throw PlanError(QStringLiteral("%1：%2 不接受 value")
                                .arg(field, condition.op)
                                .toStdString());
        }
        return condition;
    }
    if (!raw.contains(QStringLiteral("value"))) {
        throw PlanError(
            QStringLiteral("%1：%2 需要 value").arg(field, condition.op).toStdString());
    }
    const QJsonValue rawValue = raw.value(QStringLiteral("value"));
    if (condition.op == QStringLiteral(">") || condition.op == QStringLiteral("<")
        || condition.op == QStringLiteral(">=") || condition.op == QStringLiteral("<=")) {
        requireNumber(rawValue, field + QStringLiteral(".value"));
    } else if (!(rawValue.isString() || rawValue.isDouble() || rawValue.isBool())) {
        throw PlanError(QStringLiteral("%1.value 必须是字符串、数字或布尔值")
                            .arg(field)
                            .toStdString());
    }
    condition.value = rawValue;
    return condition;
}

std::vector<Step> parseSteps(const QJsonValue &rawSteps, const QString &encoding, int depth,
                             const QString &path);

Step parseStep(const QJsonValue &value, int index, const QString &encoding, const QString &path,
               int depth)
{
    if (!value.isObject()) {
        throw PlanError(QStringLiteral("%1 必须是 JSON 对象").arg(path).toStdString());
    }
    const QJsonObject raw = value.toObject();
    const QJsonValue typeValue = raw.value(QStringLiteral("type"));
    const QString type = typeValue.isUndefined() ? QStringLiteral("action") : typeValue.toString();
    if (type == QStringLiteral("action")) {
        const QSet<QString> allowed = {
            QStringLiteral("type"),       QStringLiteral("name"),
            QStringLiteral("send"),       QStringLiteral("send_hex"),
            QStringLiteral("expect"),     QStringLiteral("expect_hex"),
            QStringLiteral("timeout_ms"), QStringLiteral("delay_ms"),
            QStringLiteral("retries"),    QStringLiteral("continue_on_fail"),
            QStringLiteral("save"),       QStringLiteral("save_regex"),
            QStringLiteral("save_hex"),   QStringLiteral("save_int"),
            QStringLiteral("min"),        QStringLiteral("max"),
            QStringLiteral("equals"),
        };
        throwUnknown(path, raw, allowed);

        Step step;
        step.kind = Step::Kind::Action;
        step.name = stepName(raw, index, path);
        const SendParts send = parseSend(raw, encoding);
        step.send = send.resolved;
        step.sendText = send.text;
        step.sendHex = send.hex;

        const std::optional<QByteArray> expectBytes = bytesFromStep(
            raw, QStringLiteral("expect"), QStringLiteral("expect_hex"), encoding,
            QStringLiteral("期望"));
        if (optionalValue(raw, QStringLiteral("expect")).has_value()) {
            const QString pattern = requireText(
                raw.value(QStringLiteral("expect")),
                QStringLiteral("步骤「%1」的 expect").arg(step.name), MAX_PAYLOAD_BYTES);
            QRegularExpression regex(pattern);
            if (!regex.isValid()) {
                throw PlanError(QStringLiteral("步骤「%1」的 expect 不是合法正则：%2")
                                    .arg(step.name, regex.errorString())
                                    .toStdString());
            }
            step.expectText = regex;
        }
        if (optionalValue(raw, QStringLiteral("expect_hex")).has_value()) {
            step.expectHex = expectBytes;
        }

        const int timeoutMs = raw.contains(QStringLiteral("timeout_ms"))
            ? requireInt(raw.value(QStringLiteral("timeout_ms")),
                         QStringLiteral("步骤「%1」的 timeout_ms").arg(step.name), 1,
                         MAX_TIMEOUT_MS)
            : 1000;
        const int delayMs = raw.contains(QStringLiteral("delay_ms"))
            ? requireInt(raw.value(QStringLiteral("delay_ms")),
                         QStringLiteral("步骤「%1」的 delay_ms").arg(step.name), 0, MAX_DELAY_MS)
            : 0;
        const int retries = raw.contains(QStringLiteral("retries"))
            ? requireInt(raw.value(QStringLiteral("retries")),
                         QStringLiteral("步骤「%1」的 retries").arg(step.name), 0, MAX_RETRIES)
            : 0;
        const bool continueOnFail = raw.contains(QStringLiteral("continue_on_fail"))
            ? requireBool(raw.value(QStringLiteral("continue_on_fail")),
                          QStringLiteral("步骤「%1」的 continue_on_fail").arg(step.name))
            : false;

        step.timeoutS = timeoutMs / 1000.0;
        step.delayS = delayMs / 1000.0;
        step.retries = retries;
        step.continueOnFail = continueOnFail;
        step.save = parseSave(raw);
        step.assertions = parseAssertions(raw, step.save);

        if (step.save.has_value() && expectBytes == std::nullopt) {
            throw PlanError(QStringLiteral("步骤「%1」的 save 需要 expect 或 expect_hex")
                                .arg(step.name)
                                .toStdString());
        }
        if (!step.send.has_value() && !step.sendText.has_value() && !step.sendHex.has_value()
            && !expectBytes.has_value() && delayMs == 0) {
            throw PlanError(QStringLiteral("步骤「%1」既没有发送/期望，也没有延时")
                                .arg(step.name)
                                .toStdString());
        }
        return step;
    }

    if (type == QStringLiteral("if")) {
        const QSet<QString> allowed = {QStringLiteral("type"), QStringLiteral("name"),
                                       QStringLiteral("condition"), QStringLiteral("then"),
                                       QStringLiteral("else")};
        throwUnknown(path, raw, allowed);
        Step step;
        step.kind = Step::Kind::If;
        const QJsonValue nameValue = raw.contains(QStringLiteral("name"))
            ? raw.value(QStringLiteral("name"))
            : QJsonValue(QStringLiteral("如果 %1").arg(index + 1));
        step.name = requireText(nameValue, QStringLiteral("%1 的名称").arg(path),
                                MAX_STEP_NAME_CHARS);
        step.condition = parseCondition(raw.value(QStringLiteral("condition")),
                                        path + QStringLiteral(".condition"));
        step.thenSteps = parseSteps(
            raw.contains(QStringLiteral("then")) ? raw.value(QStringLiteral("then"))
                                                 : QJsonValue(QJsonArray()),
            encoding, depth + 1, path + QStringLiteral(".then"));
        step.elseSteps = parseSteps(
            raw.contains(QStringLiteral("else")) ? raw.value(QStringLiteral("else"))
                                                 : QJsonValue(QJsonArray()),
            encoding, depth + 1, path + QStringLiteral(".else"));
        if (step.thenSteps.empty() && step.elseSteps.empty()) {
            throw PlanError(
                QStringLiteral("%1 的 then/else 不能都为空").arg(path).toStdString());
        }
        return step;
    }

    if (type == QStringLiteral("repeat")) {
        const QSet<QString> allowed = {
            QStringLiteral("type"),           QStringLiteral("name"),
            QStringLiteral("times"),          QStringLiteral("while"),
            QStringLiteral("max_iterations"), QStringLiteral("interval_ms"),
            QStringLiteral("steps"),
        };
        throwUnknown(path, raw, allowed);
        Step step;
        step.kind = Step::Kind::Repeat;
        const QJsonValue nameValue = raw.contains(QStringLiteral("name"))
            ? raw.value(QStringLiteral("name"))
            : QJsonValue(QStringLiteral("重复 %1").arg(index + 1));
        step.name = requireText(nameValue, QStringLiteral("%1 的名称").arg(path),
                                MAX_STEP_NAME_CHARS);
        const std::optional<QJsonValue> timesValue =
            optionalValue(raw, QStringLiteral("times"));
        const std::optional<QJsonValue> whileValue =
            optionalValue(raw, QStringLiteral("while"));
        if (timesValue.has_value() == whileValue.has_value()) {
            throw PlanError(QStringLiteral("%1 必须且只能给 times 或 while 之一")
                                .arg(path)
                                .toStdString());
        }
        if (timesValue.has_value()) {
            step.times = requireInt(*timesValue, path + QStringLiteral(".times"), 1, MAX_REPEAT);
        } else {
            step.whileCondition = parseCondition(*whileValue, path + QStringLiteral(".while"));
            step.maxIterations = raw.contains(QStringLiteral("max_iterations"))
                ? requireInt(raw.value(QStringLiteral("max_iterations")),
                             path + QStringLiteral(".max_iterations"), 1, MAX_REPEAT)
                : 1000;
        }
        const int intervalMs = raw.contains(QStringLiteral("interval_ms"))
            ? requireInt(raw.value(QStringLiteral("interval_ms")),
                         path + QStringLiteral(".interval_ms"), 0, MAX_DELAY_MS)
            : 0;
        step.intervalS = intervalMs / 1000.0;
        step.steps = parseSteps(
            raw.contains(QStringLiteral("steps")) ? raw.value(QStringLiteral("steps"))
                                                  : QJsonValue(QJsonArray()),
            encoding, depth + 1, path + QStringLiteral(".steps"));
        if (step.steps.empty()) {
            throw PlanError(
                QStringLiteral("%1 的 steps 不能为空").arg(path).toStdString());
        }
        return step;
    }

    throw PlanError(QStringLiteral("%1 的 type 必须是 action / if / repeat，收到 %2")
                        .arg(path, pyRepr(typeValue))
                        .toStdString());
}

std::vector<Step> parseSteps(const QJsonValue &rawSteps, const QString &encoding, int depth,
                             const QString &path)
{
    if (depth > MAX_DEPTH) {
        throw PlanError(
            QStringLiteral("嵌套超过 %1 层").arg(MAX_DEPTH).toStdString());
    }
    if (!rawSteps.isArray()) {
        throw PlanError(QStringLiteral("%1 必须是数组").arg(path).toStdString());
    }
    const QJsonArray array = rawSteps.toArray();
    std::vector<Step> steps;
    steps.reserve(static_cast<size_t>(array.size()));
    for (int index = 0; index < array.size(); ++index) {
        steps.push_back(parseStep(array.at(index), index, encoding, stepPath(path, index), depth));
    }
    return steps;
}

void walk(const std::vector<Step> &steps,
          const std::function<void(const Step &)> &visitor)
{
    for (const Step &step : steps) {
        visitor(step);
        if (step.kind == Step::Kind::If) {
            walk(step.thenSteps, visitor);
            walk(step.elseSteps, visitor);
        } else if (step.kind == Step::Kind::Repeat) {
            walk(step.steps, visitor);
        }
    }
}

} // namespace

TestPlan parsePlan(const QString &text)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        int line = 1;
        int column = 1;
        const int offset = qBound(0, parseError.offset, text.size());
        for (int i = 0; i < offset; ++i) {
            if (text.at(i) == QLatin1Char('\n')) {
                ++line;
                column = 1;
            } else {
                ++column;
            }
        }
        throw PlanError(QStringLiteral("计划不是合法 JSON：第 %1 行第 %2 列：%3")
                            .arg(line)
                            .arg(column)
                            .arg(parseError.errorString())
                            .toStdString());
    }
    if (!document.isObject()) {
        throw PlanError(QStringLiteral("计划顶层必须是 JSON 对象").toStdString());
    }
    const QJsonObject raw = document.object();
    const QSet<QString> allowed = {QStringLiteral("name"), QStringLiteral("encoding"),
                                   QStringLiteral("steps")};
    const QStringList unknownTop = unknownKeys(raw, allowed);
    if (!unknownTop.isEmpty()) {
        throw PlanError(
            QStringLiteral("计划有未知字段：%1").arg(join(unknownTop)).toStdString());
    }

    TestPlan plan;
    const QJsonValue nameValue = raw.contains(QStringLiteral("name"))
        ? raw.value(QStringLiteral("name"))
        : QJsonValue(QStringLiteral("未命名产测"));
    plan.name = requireText(nameValue, QStringLiteral("计划名称"), MAX_NAME_CHARS);

    const QJsonValue encodingValue = raw.contains(QStringLiteral("encoding"))
        ? raw.value(QStringLiteral("encoding"))
        : QJsonValue(QStringLiteral("utf-8"));
    if (!encodingValue.isString() || encodingValue.toString().trimmed().isEmpty()) {
        throw PlanError(QStringLiteral("encoding 必须是非空字符串").toStdString());
    }
    plan.encoding = encodingValue.toString();
    if (!isKnownEncoding(plan.encoding)) {
        throw PlanError(
            QStringLiteral("不认识的编码：%1").arg(plan.encoding).toStdString());
    }

    const QJsonValue stepsValue = raw.value(QStringLiteral("steps"));
    if (!stepsValue.isArray() || stepsValue.toArray().isEmpty()) {
        throw PlanError(QStringLiteral("steps 必须是非空数组").toStdString());
    }
    plan.steps = parseSteps(stepsValue, plan.encoding, 1, QStringLiteral("steps"));

    if (countActions(plan.steps) > MAX_STEPS) {
        throw PlanError(
            QStringLiteral("动作步骤太多（最多 %1 个）").arg(MAX_STEPS).toStdString());
    }

    const QStringList saves = saveNames(plan.steps);
    QSet<QString> saveSet;
    for (const QString &name : saves) {
        saveSet.insert(name);
    }
    walk(plan.steps, [&saveSet](const Step &step) {
        if (step.kind == Step::Kind::Action) {
            for (const std::optional<QString> &templateText :
                 {step.sendText, step.sendHex}) {
                if (!templateText.has_value()) {
                    continue;
                }
                const QSet<QString> names = placeholders(*templateText);
                for (const QString &name : names) {
                    if (!saveSet.contains(name)) {
                        throw PlanError(
                            QStringLiteral("步骤「%1」引用了未定义的变量 '%2'")
                                .arg(step.name, name)
                                .toStdString());
                    }
                }
            }
        }
        std::optional<Condition> condition;
        if (step.kind == Step::Kind::If) {
            condition = step.condition;
        } else if (step.kind == Step::Kind::Repeat) {
            condition = step.whileCondition;
        }
        if (condition.has_value() && !saveSet.contains(condition->var)) {
            throw PlanError(QStringLiteral("步骤「%1」的条件引用了未定义的变量 '%2'")
                                .arg(step.name, condition->var)
                                .toStdString());
        }
    });
    return plan;
}

int countActions(const std::vector<Step> &steps)
{
    int total = 0;
    for (const Step &step : steps) {
        if (step.kind == Step::Kind::Action) {
            ++total;
        } else if (step.kind == Step::Kind::If) {
            total += countActions(step.thenSteps) + countActions(step.elseSteps);
        } else {
            total += countActions(step.steps);
        }
    }
    return total;
}

QStringList saveNames(const std::vector<Step> &steps)
{
    QStringList names;
    walk(steps, [&names](const Step &step) {
        if (step.kind == Step::Kind::Action && step.save.has_value()) {
            if (!names.contains(step.save->name)) {
                names.append(step.save->name);
            }
        }
    });
    return names;
}

} // namespace egt::autotest
