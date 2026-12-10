#include "tools/serial/domain/SerialConfig.h"

#include <QRegularExpression>
#include <QStringList>

#include <cmath>

namespace egt::serial {
namespace {
const QRegularExpression &schemePattern()
{
    static const QRegularExpression pattern(QStringLiteral("^([A-Za-z][A-Za-z0-9+.-]*)://"));
    return pattern;
}
} // namespace

QString SerialConfig::scheme() const
{
    const auto match = schemePattern().match(endpoint);
    return match.hasMatch() ? match.captured(1).toLower() : QString();
}

bool SerialConfig::isVirtual() const
{
    return !scheme().isEmpty();
}

QString SerialConfig::endpointKey() const
{
    return isVirtual() ? endpoint : endpoint.toLower();
}

QString SerialConfig::displayName() const
{
    return label.trimmed().isEmpty() ? endpoint : label.trimmed();
}

QString SerialConfig::describe() const
{
    return QStringLiteral("%1 %2%3%4")
        .arg(baudRate)
        .arg(dataBits)
        .arg(paritySymbol(parity))
        .arg(stopBits, 0, 'g', 3);
}

QString paritySymbol(Parity parity)
{
    switch (parity) {
    case Parity::Even:
        return QStringLiteral("E");
    case Parity::Odd:
        return QStringLiteral("O");
    case Parity::Mark:
        return QStringLiteral("M");
    case Parity::Space:
        return QStringLiteral("S");
    case Parity::None:
        break;
    }
    return QStringLiteral("N");
}

bool validateSerialConfig(const SerialConfig &config, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    const QString endpoint = config.endpoint.trimmed();
    if (endpoint.isEmpty()) {
        return fail(QStringLiteral("端口不能为空"));
    }
    if (config.baudRate <= 0 || config.baudRate > kMaxBaudRate) {
        return fail(QStringLiteral("波特率超出范围 1..%1").arg(kMaxBaudRate));
    }
    if (config.dataBits < 5 || config.dataBits > 8) {
        return fail(QStringLiteral("数据位必须是 5..8"));
    }
    if (!(config.stopBits == 1.0 || config.stopBits == 1.5 || config.stopBits == 2.0)) {
        return fail(QStringLiteral("停止位必须是 1 / 1.5 / 2"));
    }
    if (config.encoding.trimmed().isEmpty()) {
        return fail(QStringLiteral("文本编码不能为空"));
    }
    // Qt supports these codecs through QStringDecoder/QTextCodec; keep the same
    // small allow-list the UI offers instead of claiming every iconv name.
    static const QStringList encodings = {QStringLiteral("utf-8"), QStringLiteral("utf-16"),
                                          QStringLiteral("gbk"), QStringLiteral("gb18030"),
                                          QStringLiteral("latin-1"), QStringLiteral("ascii")};
    if (!encodings.contains(config.encoding.trimmed().toLower())) {
        return fail(QStringLiteral("不支持的文本编码：%1").arg(config.encoding));
    }
    return true;
}

} // namespace egt::serial
