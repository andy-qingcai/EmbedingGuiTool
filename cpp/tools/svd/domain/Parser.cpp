#include "tools/svd/domain/Parser.h"

#include "tools/svd/domain/Numbers.h"

#include <QHash>
#include <QRegularExpression>
#include <QStringList>
#include <QXmlStreamReader>

#include <algorithm>
#include <limits>

namespace egt::svd {

SvdParseError::SvdParseError(QString message) : m_message(std::move(message)) {}

const char *SvdParseError::what() const noexcept
{
    try {
        m_utf8 = m_message.toUtf8();
        return m_utf8.constData();
    } catch (...) {
        return "SVD parse error";
    }
}

namespace {

[[noreturn]] void fail(const QString &message)
{
    throw SvdParseError(message);
}

/// A tiny namespace-free tree. QXmlStreamReader already reports local names,
/// which is how the default xmlns on <device> is stripped.
struct XmlNode {
    QString name;
    QString text;
    QVector<QPair<QString, QString>> attributes;
    QVector<XmlNode> children;
};

struct ParseContext {
    ParseOptions options;
    int nodeCount = 0;
    QStringList truncatedArrays;
    quint64 truncatedArrayCount = 0;

    void markTruncated(const QString &name)
    {
        ++truncatedArrayCount;
        const QString shown = name.isEmpty() ? QStringLiteral("<未命名>") : name;
        if (truncatedArrays.size() < 50 && !truncatedArrays.contains(shown)) {
            truncatedArrays.append(shown);
        }
    }
};

QString attributeOf(const XmlNode &node, const QString &name)
{
    for (const auto &attribute : node.attributes) {
        if (attribute.first == name) {
            return attribute.second;
        }
    }
    return {};
}

const XmlNode *childNode(const XmlNode &node, const QString &name)
{
    for (const XmlNode &child : node.children) {
        if (child.name == name) {
            return &child;
        }
    }
    return nullptr;
}

QString childText(const XmlNode &node, const QString &name)
{
    const XmlNode *child = childNode(node, name);
    return child == nullptr ? QString() : child->text;
}

QString requiredText(const XmlNode &node, const QString &name, const QString &context)
{
    const QString text = childText(node, name);
    if (text.isEmpty()) {
        fail(QStringLiteral("%1 缺少 %2").arg(context, name));
    }
    return text;
}

std::optional<quint64> optionalInteger(const XmlNode &node, const QString &name,
                                       const QString &context)
{
    const QString text = childText(node, name);
    if (text.isEmpty()) {
        return std::nullopt;
    }
    QString error;
    const std::optional<quint64> value = parseSvdInteger(text, &error);
    if (!value.has_value()) {
        fail(QStringLiteral("%1 的 %2：%3").arg(context, name, error));
    }
    return value;
}

quint64 requiredInteger(const XmlNode &node, const QString &name, const QString &context)
{
    const std::optional<quint64> value = optionalInteger(node, name, context);
    if (!value.has_value()) {
        fail(QStringLiteral("%1 缺少 %2").arg(context, name));
    }
    return *value;
}

std::optional<int> optionalInt(const XmlNode &node, const QString &name,
                               const QString &context)
{
    const std::optional<quint64> value = optionalInteger(node, name, context);
    if (!value.has_value()) {
        return std::nullopt;
    }
    if (*value > quint64(std::numeric_limits<int>::max())) {
        fail(QStringLiteral("%1 的 %2 超出范围：%3").arg(context, name).arg(*value));
    }
    return static_cast<int>(*value);
}

int requiredInt(const XmlNode &node, const QString &name, const QString &context)
{
    const std::optional<int> value = optionalInt(node, name, context);
    if (!value.has_value()) {
        fail(QStringLiteral("%1 缺少 %2").arg(context, name));
    }
    return *value;
}

XmlNode readElement(QXmlStreamReader &reader, ParseContext &ctx, int depth)
{
    if (depth > ctx.options.maxXmlDepth) {
        fail(QStringLiteral("XML 嵌套层级超过上限 %1").arg(ctx.options.maxXmlDepth));
    }
    XmlNode node;
    node.name = reader.name().toString();
    for (const QXmlStreamAttribute &attribute : reader.attributes()) {
        node.attributes.append(qMakePair(attribute.name().toString(),
                                         attribute.value().toString()));
    }

    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType token = reader.readNext();
        if (token == QXmlStreamReader::StartElement) {
            ++ctx.nodeCount;
            if (ctx.nodeCount > ctx.options.maxXmlNodes) {
                fail(QStringLiteral("XML 节点数超过上限 %1").arg(ctx.options.maxXmlNodes));
            }
            node.children.append(readElement(reader, ctx, depth + 1));
        } else if (token == QXmlStreamReader::Characters) {
            node.text += reader.text().toString();
        } else if (token == QXmlStreamReader::EntityReference) {
            node.text += reader.text().toString();
        } else if (token == QXmlStreamReader::EndElement) {
            break;
        } else if (token == QXmlStreamReader::DTD) {
            fail(QStringLiteral("不支持包含 DTD 的 SVD 文件"));
        }
    }
    node.text = node.text.trimmed();
    return node;
}

QString expandTemplate(const QString &text, const QString &index)
{
    if (text.contains(QStringLiteral("%s"))) {
        QString expanded = text;
        expanded.replace(QStringLiteral("%s"), index);
        return expanded;
    }
    return QStringLiteral("%1[%2]").arg(text, index);
}

struct ExpandedIndices {
    QStringList values;
    quint64 total = 0;
    bool truncated = false;
};

/// Expand dimIndex ("A,B,C", "0-3", "0-3,8-11", ...) and keep at most `cap`
/// values. The declared length must equal dim; a mismatch is a parse error.
ExpandedIndices expandIndices(quint64 dim, const QString &dimIndex, int cap,
                              const QString &context)
{
    ExpandedIndices result;
    const int safeCap = qMax(0, cap);

    if (dimIndex.trimmed().isEmpty()) {
        result.total = dim;
        const quint64 take = qMin<quint64>(dim, quint64(safeCap));
        for (quint64 i = 0; i < take; ++i) {
            result.values.append(QString::number(i));
        }
        result.truncated = dim > take;
        return result;
    }

    static const QRegularExpression numericRange(
        QStringLiteral("^(\\d+)-(\\d+)$"));
    static const QRegularExpression alphaRange(
        QStringLiteral("^([A-Za-z])-([A-Za-z])$"));

    quint64 total = 0;
    const QStringList parts = dimIndex.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &rawPart : parts) {
        const QString part = rawPart.trimmed();
        if (part.isEmpty()) {
            continue;
        }

        const QRegularExpressionMatch numeric = numericRange.match(part);
        if (numeric.hasMatch()) {
            bool ok = false;
            const quint64 first = numeric.captured(1).toULongLong(&ok);
            if (!ok) {
                fail(QStringLiteral("%1 的 dimIndex “%2” 无法解析").arg(context, dimIndex));
            }
            const quint64 last = numeric.captured(2).toULongLong(&ok);
            if (!ok || last < first) {
                fail(QStringLiteral("%1 的 dimIndex “%2” 不是递增范围").arg(context, dimIndex));
            }
            const quint64 length = last - first + 1;
            if (length > dim - qMin(total, dim)) {
                total = dim + 1; // enough to report a mismatch
                break;
            }
            total += length;
            const quint64 room = safeCap > 0 ? quint64(safeCap) - qMin<quint64>(result.values.size(), quint64(safeCap)) : 0;
            const quint64 take = qMin(length, room);
            for (quint64 i = 0; i < take; ++i) {
                result.values.append(QString::number(first + i));
            }
            continue;
        }

        const QRegularExpressionMatch alpha = alphaRange.match(part);
        if (alpha.hasMatch()) {
            const QChar first = alpha.captured(1).at(0);
            const QChar last = alpha.captured(2).at(0);
            if (last < first) {
                fail(QStringLiteral("%1 的 dimIndex “%2” 不是递增范围").arg(context, dimIndex));
            }
            const quint64 length = quint64(last.unicode() - first.unicode()) + 1;
            if (length > dim - qMin(total, dim)) {
                total = dim + 1;
                break;
            }
            total += length;
            const quint64 room = safeCap > 0 ? quint64(safeCap) - qMin<quint64>(result.values.size(), quint64(safeCap)) : 0;
            const quint64 take = qMin(length, room);
            for (quint64 i = 0; i < take; ++i) {
                result.values.append(QString(QChar(first.unicode() + int(i))));
            }
            continue;
        }

        if (total >= dim) {
            total = dim + 1;
            break;
        }
        ++total;
        if (result.values.size() < safeCap) {
            result.values.append(part);
        }
    }

    if (total != dim) {
        fail(QStringLiteral("%1 的 dimIndex “%2” 展开为 %3 项，但 dim=%4")
                 .arg(context, dimIndex)
                 .arg(total)
                 .arg(dim));
    }
    result.total = dim;
    result.truncated = quint64(result.values.size()) < dim;
    return result;
}

Field parseFieldNode(const XmlNode &node, const QString &fieldName){
    Field field;
    field.name = fieldName;
    field.description = childText(node, QStringLiteral("description"));
    field.access = childText(node, QStringLiteral("access"));

    const QString context = QStringLiteral("字段 %1").arg(fieldName);
    const QString bitRange = childText(node, QStringLiteral("bitRange"));
    const QString msbText = childText(node, QStringLiteral("msb"));
    const QString lsbText = childText(node, QStringLiteral("lsb"));
    const QString bitOffsetText = childText(node, QStringLiteral("bitOffset"));
    const QString bitWidthText = childText(node, QStringLiteral("bitWidth"));

    if (!bitRange.isEmpty()) {
        static const QRegularExpression rangeExpression(
            QStringLiteral("^\\[\\s*(\\d+)\\s*:\\s*(\\d+)\\s*\\]$"));
        const QRegularExpressionMatch match = rangeExpression.match(bitRange);
        if (!match.hasMatch()) {
            fail(QStringLiteral("%1 的 bitRange “%2” 不是 [msb:lsb]").arg(context, bitRange));
        }
        bool msbOk = false;
        bool lsbOk = false;
        field.msb = match.captured(1).toInt(&msbOk);
        field.lsb = match.captured(2).toInt(&lsbOk);
        if (!msbOk || !lsbOk) {
            fail(QStringLiteral("%1 的 bitRange “%2” 超出支持范围").arg(context, bitRange));
        }
    } else if (!msbText.isEmpty() || !lsbText.isEmpty()) {
        if (msbText.isEmpty() || lsbText.isEmpty()) {
            fail(QStringLiteral("%1 必须同时提供 msb 与 lsb").arg(context));
        }
        QString error;
        const std::optional<quint64> msb = parseSvdInteger(msbText, &error);
        if (!msb.has_value()) {
            fail(QStringLiteral("%1 的 msb：%2").arg(context, error));
        }
        const std::optional<quint64> lsb = parseSvdInteger(lsbText, &error);
        if (!lsb.has_value()) {
            fail(QStringLiteral("%1 的 lsb：%2").arg(context, error));
        }
        if (*msb > quint64(std::numeric_limits<int>::max())
            || *lsb > quint64(std::numeric_limits<int>::max())) {
            fail(QStringLiteral("%1 的位范围超出支持范围").arg(context));
        }
        field.msb = static_cast<int>(*msb);
        field.lsb = static_cast<int>(*lsb);
    } else if (!bitOffsetText.isEmpty()) {
        QString error;
        const std::optional<quint64> offset = parseSvdInteger(bitOffsetText, &error);
        if (!offset.has_value()) {
            fail(QStringLiteral("%1 的 bitOffset：%2").arg(context, error));
        }
        quint64 width = 1;
        if (!bitWidthText.isEmpty()) {
            const std::optional<quint64> parsedWidth = parseSvdInteger(bitWidthText, &error);
            if (!parsedWidth.has_value() || *parsedWidth == 0) {
                fail(QStringLiteral("%1 的 bitWidth 必须为正整数").arg(context));
            }
            width = *parsedWidth;
        }
        if (*offset > quint64(std::numeric_limits<int>::max())
            || width > quint64(std::numeric_limits<int>::max())) {
            fail(QStringLiteral("%1 的位范围超出支持范围").arg(context));
        }
        const qint64 msb = qint64(*offset) + qint64(width) - 1;
        if (msb > qint64(std::numeric_limits<int>::max())) {
            fail(QStringLiteral("%1 的位范围超出支持范围").arg(context));
        }
        field.lsb = static_cast<int>(*offset);
        field.msb = static_cast<int>(msb);
    } else {
        fail(QStringLiteral("%1 缺少位范围（bitRange / msb+lsb / bitOffset+bitWidth）")
                 .arg(context));
    }

    if (field.lsb < 0 || field.msb < field.lsb) {
        fail(QStringLiteral("%1 的位范围无效（msb=%2, lsb=%3）")
                 .arg(context)
                 .arg(field.msb)
                 .arg(field.lsb));
    }

    for (const XmlNode &valuesNode : node.children) {
        if (valuesNode.name != QStringLiteral("enumeratedValues")) {
            continue;
        }
        const QString usage = attributeOf(valuesNode, QStringLiteral("usage"));
        QVector<EnumeratedValue> values;
        for (const XmlNode &valueNode : valuesNode.children) {
            if (valueNode.name != QStringLiteral("enumeratedValue")) {
                continue;
            }
            EnumeratedValue value;
            value.name = childText(valueNode, QStringLiteral("name"));
            value.description = childText(valueNode, QStringLiteral("description"));
            value.isDefault = childText(valueNode, QStringLiteral("isDefault"))
                                  .compare(QStringLiteral("true"), Qt::CaseInsensitive)
                == 0;
            const QString raw = childText(valueNode, QStringLiteral("value"));
            if (!raw.isEmpty()) {
                QString error;
                value.value = parseSvdInteger(raw, &error);
                if (!value.value.has_value()) {
                    fail(QStringLiteral("%1 的枚举值 %2：%3").arg(context, value.name, error));
                }
            }
            if (value.name.isEmpty() && !value.value.has_value()) {
                fail(QStringLiteral("%1 的 enumeratedValue 缺少 name 或 value").arg(context));
            }
            values.append(value);
        }
        if (usage == QStringLiteral("read")) {
            field.readValues += values;
        } else if (usage == QStringLiteral("write")) {
            field.writeValues += values;
        } else {
            field.readValues += values;
            field.writeValues += values;
        }
    }

    if (const XmlNode *constraint = childNode(node, QStringLiteral("writeConstraint"))) {
        WriteConstraint parsed;
        if (childNode(*constraint, QStringLiteral("useEnumeratedValues")) != nullptr) {
            parsed.useEnumeratedValues = true;
        } else if (const XmlNode *range = childNode(*constraint, QStringLiteral("range"))) {
            parsed.rangeMin = optionalInteger(*range, QStringLiteral("minimum"), context);
            parsed.rangeMax = optionalInteger(*range, QStringLiteral("maximum"), context);
        }
        field.writeConstraint = parsed;
    }

    return field;
}

QVector<Field> parseFields(const XmlNode &registerNode, ParseContext &ctx,
                           const QString &registerContext, bool *truncated)
{
    QVector<Field> fields;
    const XmlNode *fieldsNode = childNode(registerNode, QStringLiteral("fields"));
    if (fieldsNode == nullptr) {
        return fields;
    }

    for (const XmlNode &fieldNode : fieldsNode->children) {
        if (fieldNode.name != QStringLiteral("field")) {
            continue;
        }
        const QString baseName = requiredText(fieldNode, QStringLiteral("name"),
                                              registerContext + QStringLiteral(" 的字段"));
        const QString context = QStringLiteral("%1 的字段 %2").arg(registerContext, baseName);
        const std::optional<int> dim =
            optionalInt(fieldNode, QStringLiteral("dim"), context);

        if (dim.has_value() && *dim > 0) {
            const int increment = requiredInt(fieldNode, QStringLiteral("dimIncrement"), context);
            const ExpandedIndices indices = expandIndices(
                quint64(*dim), childText(fieldNode, QStringLiteral("dimIndex")),
                ctx.options.maxDimElements, context);
            if (indices.truncated) {
                ctx.markTruncated(baseName);
            }
            const Field proto = parseFieldNode(fieldNode, baseName);
            for (qsizetype i = 0; i < indices.values.size(); ++i) {
                const QString &index = indices.values.at(i);
                bool numericOk = false;
                const int numericIndex = index.toInt(&numericOk);
                if (!numericOk) {
                    fail(QStringLiteral("%1 的 dimIndex “%2” 不是数字，无法计算位偏移")
                             .arg(context, index));
                }
                Field field = proto;
                field.name = expandTemplate(proto.name, index);
                field.description = proto.description;
                field.description.replace(QStringLiteral("%s"), index);
                const qint64 lsb = qint64(proto.lsb) + qint64(numericIndex) * increment;
                const qint64 msb = qint64(proto.msb) + qint64(numericIndex) * increment;
                if (lsb < 0 || msb < lsb
                    || msb > quint64(std::numeric_limits<int>::max())) {
                    fail(QStringLiteral("%1 的第 %2 个元素位范围无效").arg(context, index));
                }
                field.lsb = static_cast<int>(lsb);
                field.msb = static_cast<int>(msb);
                field.arrayTruncated = indices.truncated;
                field.arrayTotalCount = indices.total;
                fields.append(field);
                if (fields.size() >= ctx.options.maxFieldsPerRegister) {
                    *truncated = true;
                    ctx.markTruncated(baseName);
                    break;
                }
            }
        } else {
            fields.append(parseFieldNode(fieldNode, baseName));
            if (fields.size() >= ctx.options.maxFieldsPerRegister) {
                *truncated = true;
                ctx.markTruncated(baseName);
                break;
            }
        }
    }
    return fields;
}

Register parseRegisterNode(const XmlNode &node, ParseContext &ctx,
                           const QString &peripheralName)
{
    Register reg;
    reg.name = requiredText(node, QStringLiteral("name"),
                            QStringLiteral("外设 %1 的寄存器").arg(peripheralName));
    const QString context =
        QStringLiteral("外设 %1 的寄存器 %2").arg(peripheralName, reg.name);

    reg.addressOffset =
        optionalInteger(node, QStringLiteral("addressOffset"), context).value_or(0);
    reg.description = childText(node, QStringLiteral("description"));
    reg.size = optionalInt(node, QStringLiteral("size"), context);
    if (reg.size.has_value() && (*reg.size <= 0 || *reg.size > 1024)) {
        fail(QStringLiteral("%1 的 size 必须是 1..1024 位").arg(context));
    }
    reg.access = childText(node, QStringLiteral("access"));
    reg.resetValue = optionalInteger(node, QStringLiteral("resetValue"), context);
    reg.resetMask = optionalInteger(node, QStringLiteral("resetMask"), context);
    reg.derivedFrom = attributeOf(node, QStringLiteral("derivedFrom")).trimmed();

    bool fieldsTruncated = false;
    reg.fields = parseFields(node, ctx, context, &fieldsTruncated);
    reg.fieldsTruncated = fieldsTruncated;
    return reg;
}

void applyPrefix(Register &reg, const QString &prefix)
{
    if (!prefix.isEmpty()) {
        reg.path = prefix + reg.name;
        reg.name = reg.path;
    }
}

void expandContainer(const XmlNode &container, const QString &prefix, quint64 offset,
                     int depth, ParseContext &ctx, quint64 &remaining,
                     const QString &peripheralName, QVector<Register> &out)
{
    if (depth > ctx.options.maxClusterDepth) {
        fail(QStringLiteral("外设 %1 的 cluster 嵌套超过上限 %2")
                 .arg(peripheralName)
                 .arg(ctx.options.maxClusterDepth));
    }

    for (const XmlNode &child : container.children) {
        if (child.name == QStringLiteral("register")) {
            const QString baseName = requiredText(
                child, QStringLiteral("name"),
                QStringLiteral("外设 %1 的寄存器").arg(peripheralName));
            const QString context =
                QStringLiteral("外设 %1 的寄存器 %2").arg(peripheralName, baseName);
            const std::optional<quint64> dim =
                optionalInteger(child, QStringLiteral("dim"), context);

            if (dim.has_value() && *dim > 0) {
                if (remaining == 0) {
                    ctx.markTruncated(baseName);
                    continue;
                }
                const quint64 increment =
                    requiredInteger(child, QStringLiteral("dimIncrement"), context);
                const ExpandedIndices indices =
                    expandIndices(*dim, childText(child, QStringLiteral("dimIndex")),
                                  ctx.options.maxDimElements, context);
                if (indices.truncated) {
                    ctx.markTruncated(baseName);
                }
                const Register proto = parseRegisterNode(child, ctx, peripheralName);
                for (qsizetype i = 0; i < indices.values.size(); ++i) {
                    if (remaining == 0) {
                        ctx.markTruncated(baseName);
                        break;
                    }
                    const QString &index = indices.values.at(i);
                    Register reg = proto;
                    reg.name = expandTemplate(baseName, index);
                    reg.description = proto.description;
                    reg.description.replace(QStringLiteral("%s"), index);
                    const quint64 step = quint64(i) * increment;
                    if (step > std::numeric_limits<quint64>::max() - offset
                        || offset + step
                            > std::numeric_limits<quint64>::max() - reg.addressOffset) {
                        fail(QStringLiteral("%1 的地址偏移溢出").arg(context));
                    }
                    reg.addressOffset += offset + step;
                    applyPrefix(reg, prefix);
                    for (Field &field : reg.fields) {
                        field.name.replace(QStringLiteral("%s"), index);
                        field.description.replace(QStringLiteral("%s"), index);
                    }
                    reg.isArrayElement = true;
                    reg.arrayName = baseName;
                    reg.arrayIndex = index;
                    reg.arrayTruncated = indices.truncated;
                    reg.arrayTotalCount = *dim;
                    out.append(reg);
                    --remaining;
                }
            } else {
                if (remaining == 0) {
                    ctx.markTruncated(baseName);
                    continue;
                }
                Register reg = parseRegisterNode(child, ctx, peripheralName);
                if (offset > std::numeric_limits<quint64>::max() - reg.addressOffset) {
                    fail(QStringLiteral("%1 的地址偏移溢出").arg(context));
                }
                reg.addressOffset += offset;
                applyPrefix(reg, prefix);
                out.append(reg);
                --remaining;
            }
        } else if (child.name == QStringLiteral("cluster")) {
            const QString clusterName = requiredText(
                child, QStringLiteral("name"),
                QStringLiteral("外设 %1 的 cluster").arg(peripheralName));
            const QString context =
                QStringLiteral("外设 %1 的 cluster %2").arg(peripheralName, clusterName);
            const std::optional<quint64> dim =
                optionalInteger(child, QStringLiteral("dim"), context);
            const quint64 increment =
                optionalInteger(child, QStringLiteral("dimIncrement"), context).value_or(0);
            const quint64 clusterOffset =
                optionalInteger(child, QStringLiteral("addressOffset"), context).value_or(0);

            ExpandedIndices indices;
            if (dim.has_value() && *dim > 0) {
                indices = expandIndices(*dim, childText(child, QStringLiteral("dimIndex")),
                                        ctx.options.maxDimElements, context);
                if (indices.truncated) {
                    ctx.markTruncated(clusterName);
                }
            } else {
                indices.values.append(QString());
                indices.total = 1;
            }

            for (qsizetype i = 0; i < indices.values.size(); ++i) {
                if (remaining == 0) {
                    ctx.markTruncated(clusterName);
                    break;
                }
                const QString &index = indices.values.at(i);
                const QString label = (dim.has_value() && *dim > 0)
                    ? expandTemplate(clusterName, index)
                    : clusterName;
                const quint64 step = quint64(i) * increment;
                if (step > std::numeric_limits<quint64>::max() - offset
                    || offset + step
                        > std::numeric_limits<quint64>::max() - clusterOffset) {
                    fail(QStringLiteral("%1 的地址偏移溢出").arg(context));
                }
                expandContainer(child, prefix + label + QLatin1Char('.'), offset + step + clusterOffset,
                                depth + 1, ctx, remaining, peripheralName, out);
            }
        }
    }
}

Peripheral parsePeripheralNode(const XmlNode &node, const ParseOptions &options)
{
    Peripheral peripheral;
    peripheral.name = requiredText(node, QStringLiteral("name"), QStringLiteral("外设"));
    const QString context = QStringLiteral("外设 %1").arg(peripheral.name);
    peripheral.baseAddress =
        optionalInteger(node, QStringLiteral("baseAddress"), context).value_or(0);
    peripheral.description = childText(node, QStringLiteral("description"));
    peripheral.groupName = childText(node, QStringLiteral("groupName"));
    peripheral.version = childText(node, QStringLiteral("version"));
    peripheral.alternatePeripheral =
        childText(node, QStringLiteral("alternatePeripheral"));
    peripheral.derivedFrom = attributeOf(node, QStringLiteral("derivedFrom")).trimmed();
    peripheral.defaultSize = optionalInt(node, QStringLiteral("size"), context);
    peripheral.defaultAccess = childText(node, QStringLiteral("access"));
    peripheral.defaultResetValue =
        optionalInteger(node, QStringLiteral("resetValue"), context);
    peripheral.defaultResetMask =
        optionalInteger(node, QStringLiteral("resetMask"), context);

    for (const XmlNode &child : node.children) {
        if (child.name == QStringLiteral("interrupt")) {
            Interrupt interrupt;
            interrupt.name = requiredText(
                child, QStringLiteral("name"), context + QStringLiteral(" 的中断"));
            interrupt.value =
                optionalInteger(child, QStringLiteral("value"),
                                context + QStringLiteral(" 的中断 ") + interrupt.name)
                    .value_or(0);
            interrupt.description = childText(child, QStringLiteral("description"));
            peripheral.interrupts.append(interrupt);
        } else if (child.name == QStringLiteral("addressBlock")) {
            AddressBlock block;
            block.offset =
                optionalInteger(child, QStringLiteral("offset"), context).value_or(0);
            block.size =
                optionalInteger(child, QStringLiteral("size"), context).value_or(0);
            block.usage =
                childText(child, QStringLiteral("usage")).isEmpty()
                ? QStringLiteral("registers")
                : childText(child, QStringLiteral("usage"));
            peripheral.addressBlocks.append(block);
        }
    }

    ParseContext ctx;
    ctx.options = options;
    quint64 remaining = quint64(qMax(0, options.maxRegistersPerPeripheral));
    if (const XmlNode *registers = childNode(node, QStringLiteral("registers"))) {
        expandContainer(*registers, QString(), 0, 0, ctx, remaining, peripheral.name,
                        peripheral.registers);
    }
    peripheral.truncatedArrays = ctx.truncatedArrays;
    peripheral.truncatedArrayCount = ctx.truncatedArrayCount;
    return peripheral;
}

void resolvePeripheralDerived(QVector<Peripheral> &peripherals)
{
    QHash<QString, int> indexByName;
    for (qsizetype i = 0; i < peripherals.size(); ++i) {
        if (indexByName.contains(peripherals.at(i).name)) {
            fail(QStringLiteral("外设名重复：%1").arg(peripherals.at(i).name));
        }
        indexByName.insert(peripherals.at(i).name, int(i));
    }

    QVector<bool> resolved(peripherals.size(), false);
    qsizetype unresolvedCount = 0;
    for (qsizetype i = 0; i < peripherals.size(); ++i) {
        if (peripherals.at(i).derivedFrom.isEmpty()) {
            resolved[int(i)] = true;
        } else {
            ++unresolvedCount;
        }
    }

    while (unresolvedCount > 0) {
        bool progress = false;
        for (qsizetype i = 0; i < peripherals.size(); ++i) {
            if (resolved.at(i)) {
                continue;
            }
            Peripheral &peripheral = peripherals[i];
            if (peripheral.derivedFrom == peripheral.name) {
                fail(QStringLiteral("外设 %1 不能从自身派生").arg(peripheral.name));
            }
            const auto parentIt = indexByName.constFind(peripheral.derivedFrom);
            if (parentIt == indexByName.constEnd()) {
                fail(QStringLiteral("外设 %1 的 derivedFrom “%2” 不存在")
                         .arg(peripheral.name, peripheral.derivedFrom));
            }
            const int parentIndex = *parentIt;
            if (!resolved.at(parentIndex)) {
                continue;
            }
            const Peripheral &parent = peripherals.at(parentIndex);

            if (peripheral.description.isEmpty()) {
                peripheral.description = parent.description;
            }
            if (peripheral.groupName.isEmpty()) {
                peripheral.groupName = parent.groupName;
            }
            if (peripheral.version.isEmpty()) {
                peripheral.version = parent.version;
            }
            if (peripheral.alternatePeripheral.isEmpty()) {
                peripheral.alternatePeripheral = parent.alternatePeripheral;
            }
            if (peripheral.addressBlocks.isEmpty()) {
                peripheral.addressBlocks = parent.addressBlocks;
            }
            if (!peripheral.defaultSize.has_value()) {
                peripheral.defaultSize = parent.defaultSize;
            }
            if (peripheral.defaultAccess.isEmpty()) {
                peripheral.defaultAccess = parent.defaultAccess;
            }
            if (!peripheral.defaultResetValue.has_value()) {
                peripheral.defaultResetValue = parent.defaultResetValue;
            }
            if (!peripheral.defaultResetMask.has_value()) {
                peripheral.defaultResetMask = parent.defaultResetMask;
            }
            if (peripheral.interrupts.isEmpty()) {
                peripheral.interrupts = parent.interrupts;
            }
            if (peripheral.registers.isEmpty()) {
                peripheral.registers = parent.registers;
                peripheral.truncatedArrays = parent.truncatedArrays;
                peripheral.truncatedArrayCount = parent.truncatedArrayCount;
            }
            resolved[int(i)] = true;
            --unresolvedCount;
            progress = true;
        }
        if (!progress) {
            QStringList names;
            for (qsizetype i = 0; i < peripherals.size(); ++i) {
                if (!resolved.at(i)) {
                    names.append(peripherals.at(i).name);
                }
            }
            fail(QStringLiteral("derivedFrom 链无法解析（循环？）：%1").arg(names.join(", ")));
        }
    }
}

void resolveRegisterDerived(QVector<Peripheral> &peripherals)
{
    for (Peripheral &peripheral : peripherals) {
        QHash<QString, int> indexByName;
        for (qsizetype i = 0; i < peripheral.registers.size(); ++i) {
            if (indexByName.contains(peripheral.registers.at(i).name)) {
                fail(QStringLiteral("外设 %1 的寄存器名重复：%2")
                         .arg(peripheral.name, peripheral.registers.at(i).name));
            }
            indexByName.insert(peripheral.registers.at(i).name, int(i));
        }

        QVector<bool> resolved(peripheral.registers.size(), false);
        qsizetype unresolvedCount = 0;
        for (qsizetype i = 0; i < peripheral.registers.size(); ++i) {
            if (peripheral.registers.at(i).derivedFrom.isEmpty()) {
                resolved[int(i)] = true;
            } else {
                ++unresolvedCount;
            }
        }

        while (unresolvedCount > 0) {
            bool progress = false;
            for (qsizetype i = 0; i < peripheral.registers.size(); ++i) {
                if (resolved.at(i)) {
                    continue;
                }
                Register &reg = peripheral.registers[i];
                if (reg.derivedFrom == reg.name) {
                    fail(QStringLiteral("寄存器 %1 不能从自身派生").arg(reg.name));
                }
                const auto sourceIt = indexByName.constFind(reg.derivedFrom);
                if (sourceIt == indexByName.constEnd()) {
                    fail(QStringLiteral("外设 %1 的寄存器 %2 的 derivedFrom “%3” 不存在")
                             .arg(peripheral.name, reg.name, reg.derivedFrom));
                }
                const int sourceIndex = *sourceIt;
                if (!resolved.at(sourceIndex)) {
                    continue;
                }
                const Register &source = peripheral.registers.at(sourceIndex);
                if (reg.description.isEmpty()) {
                    reg.description = source.description;
                }
                if (!reg.size.has_value()) {
                    reg.size = source.size;
                }
                if (reg.access.isEmpty()) {
                    reg.access = source.access;
                }
                if (!reg.resetValue.has_value()) {
                    reg.resetValue = source.resetValue;
                }
                if (!reg.resetMask.has_value()) {
                    reg.resetMask = source.resetMask;
                }
                if (reg.fields.isEmpty()) {
                    reg.fields = source.fields;
                    reg.fieldsTruncated = source.fieldsTruncated;
                }
                resolved[int(i)] = true;
                --unresolvedCount;
                progress = true;
            }
            if (!progress) {
                QStringList names;
                for (qsizetype i = 0; i < peripheral.registers.size(); ++i) {
                    if (!resolved.at(i)) {
                        names.append(peripheral.registers.at(i).name);
                    }
                }
                fail(QStringLiteral("外设 %1 的寄存器 derivedFrom 链无法解析（循环？）：%2")
                         .arg(peripheral.name, names.join(", ")));
            }
        }
    }
}

void applyDefaults(Device &device)
{
    for (Peripheral &peripheral : device.peripherals) {
        const std::optional<int> size =
            peripheral.defaultSize.has_value() ? peripheral.defaultSize : device.defaultSize;
        const QString access = !peripheral.defaultAccess.isEmpty()
            ? peripheral.defaultAccess
            : device.defaultAccess;
        const std::optional<quint64> resetValue =
            peripheral.defaultResetValue.has_value() ? peripheral.defaultResetValue
                                                     : device.defaultResetValue;
        const std::optional<quint64> resetMask =
            peripheral.defaultResetMask.has_value() ? peripheral.defaultResetMask
                                                    : device.defaultResetMask;

        for (Register &reg : peripheral.registers) {
            if (!reg.size.has_value()) {
                reg.size = size;
            }
            if (reg.access.isEmpty()) {
                reg.access = access;
            }
            if (!reg.resetValue.has_value()) {
                reg.resetValue = resetValue;
            }
            if (!reg.resetMask.has_value()) {
                reg.resetMask = resetMask;
            }
            for (Field &field : reg.fields) {
                if (field.access.isEmpty()) {
                    field.access = reg.access;
                }
            }
        }
    }
}

int optionalWidth(const XmlNode &root, const QString &name, int fallback)
{
    const std::optional<quint64> value = optionalInteger(root, name, QStringLiteral("device"));
    if (!value.has_value()) {
        return fallback;
    }
    if (*value > quint64(std::numeric_limits<int>::max())) {
        fail(QStringLiteral("device 的 %1 超出范围").arg(name));
    }
    return int(*value);
}

} // namespace

Device parseSvd(const QByteArray &xml, ParseOptions options)
{
    if (xml.trimmed().isEmpty()) {
        fail(QStringLiteral("SVD 文件为空"));
    }
    QXmlStreamReader reader(xml);

    // Reject DTDs before the root element; QXmlStreamReader would otherwise
    // expand internal entities silently.
    bool sawRoot = false;
    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType token = reader.readNext();
        if (token == QXmlStreamReader::DTD) {
            fail(QStringLiteral("不支持包含 DTD 的 SVD 文件"));
        }
        if (token == QXmlStreamReader::StartElement) {
            sawRoot = true;
            break;
        }
        if (token == QXmlStreamReader::Invalid) {
            break;
        }
    }
    if (!sawRoot) {
        if (reader.hasError()) {
            fail(QStringLiteral("XML 解析失败：%1（行 %2，列 %3）")
                     .arg(reader.errorString())
                     .arg(reader.lineNumber())
                     .arg(reader.columnNumber()));
        }
        fail(QStringLiteral("SVD 文件为空"));
    }

    ParseContext ctx;
    ctx.options = options;
    const XmlNode root = readElement(reader, ctx, 0);
    if (reader.hasError()) {
        fail(QStringLiteral("XML 解析失败：%1（行 %2，列 %3）")
                 .arg(reader.errorString())
                 .arg(reader.lineNumber())
                 .arg(reader.columnNumber()));
    }
    if (root.name != QStringLiteral("device")) {
        fail(QStringLiteral("根元素是 <%1>，需要 <device>").arg(root.name));
    }

    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType token = reader.readNext();
        if (token == QXmlStreamReader::StartElement) {
            fail(QStringLiteral("XML 存在多个根元素"));
        }
        if (token == QXmlStreamReader::Invalid) {
            break;
        }
    }
    if (reader.hasError()) {
        fail(QStringLiteral("XML 解析失败：%1（行 %2，列 %3）")
                 .arg(reader.errorString())
                 .arg(reader.lineNumber())
                 .arg(reader.columnNumber()));
    }

    Device device;
    device.name = childText(root, QStringLiteral("name"));
    if (device.name.isEmpty()) {
        device.name = QStringLiteral("未命名器件");
    }
    device.description = childText(root, QStringLiteral("description"));
    device.vendor = childText(root, QStringLiteral("vendor"));
    device.vendorId = childText(root, QStringLiteral("vendorID"));
    device.series = childText(root, QStringLiteral("series"));
    device.version = childText(root, QStringLiteral("version"));
    device.schemaVersion = attributeOf(root, QStringLiteral("schemaVersion"));
    device.addressUnitBits = optionalWidth(root, QStringLiteral("addressUnitBits"), 8);
    device.width = optionalWidth(root, QStringLiteral("width"), 32);
    device.defaultSize = optionalInt(root, QStringLiteral("size"), QStringLiteral("device"));
    device.defaultAccess = childText(root, QStringLiteral("access"));
    device.defaultResetValue =
        optionalInteger(root, QStringLiteral("resetValue"), QStringLiteral("device"));
    device.defaultResetMask =
        optionalInteger(root, QStringLiteral("resetMask"), QStringLiteral("device"));

    if (const XmlNode *cpu = childNode(root, QStringLiteral("cpu"))) {
        device.cpu.name = childText(*cpu, QStringLiteral("name"));
        device.cpu.revision = childText(*cpu, QStringLiteral("revision"));
        device.cpu.endian = childText(*cpu, QStringLiteral("endian"));
        device.cpu.mpuPresent =
            childText(*cpu, QStringLiteral("mpuPresent"))
                .compare(QStringLiteral("true"), Qt::CaseInsensitive)
            == 0;
        device.cpu.fpuPresent =
            childText(*cpu, QStringLiteral("fpuPresent"))
                .compare(QStringLiteral("true"), Qt::CaseInsensitive)
            == 0;
        device.cpu.nvicPrioBits =
            optionalInt(*cpu, QStringLiteral("nvicPrioBits"), QStringLiteral("cpu"))
                .value_or(0);
        device.cpu.deviceNumInterrupts =
            optionalInteger(*cpu, QStringLiteral("deviceNumInterrupts"),
                            QStringLiteral("cpu"));
    }

    if (const XmlNode *peripherals = childNode(root, QStringLiteral("peripherals"))) {
        for (const XmlNode &peripheralNode : peripherals->children) {
            if (peripheralNode.name != QStringLiteral("peripheral")) {
                continue;
            }
            device.peripherals.append(parsePeripheralNode(peripheralNode, options));
        }
    }

    resolvePeripheralDerived(device.peripherals);
    resolveRegisterDerived(device.peripherals);
    applyDefaults(device);

    for (const Peripheral &peripheral : device.peripherals) {
        device.truncatedArrayCount += peripheral.truncatedArrayCount;
        for (const QString &name : peripheral.truncatedArrays) {
            if (device.truncatedArrays.size() < 50
                && !device.truncatedArrays.contains(name)) {
                device.truncatedArrays.append(name);
            }
        }
    }
    return device;
}

} // namespace egt::svd
