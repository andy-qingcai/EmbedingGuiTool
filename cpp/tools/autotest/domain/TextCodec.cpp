#include "tools/autotest/domain/TextCodec.h"

#include <QStringConverter>

#if defined(__APPLE__) || defined(__unix__)
#include <cerrno>
#include <iconv.h>
#define EGT_AUTOTEST_HAVE_ICONV 1
#endif

namespace egt::autotest {
namespace {

QString canonicalName(const QString &name)
{
    QString text = name.trimmed().toLower();
    text.replace(QLatin1Char('_'), QLatin1Char('-'));
    if (text == QStringLiteral("utf8")) {
        return QStringLiteral("utf-8");
    }
    if (text == QStringLiteral("utf-16") || text == QStringLiteral("utf16")) {
        return QStringLiteral("utf-16le");
    }
    if (text == QStringLiteral("utf-32") || text == QStringLiteral("utf32")) {
        return QStringLiteral("utf-32le");
    }
    if (text == QStringLiteral("latin-1") || text == QStringLiteral("iso8859-1")
        || text == QStringLiteral("iso-8859-1") || text == QStringLiteral("latin1")) {
        return QStringLiteral("latin1");
    }
    if (text == QStringLiteral("us-ascii") || text == QStringLiteral("ascii")) {
        return QStringLiteral("ascii");
    }
    return text;
}

bool builtinEncoding(const QString &canonical, QStringConverter::Encoding *encoding, bool *mark)
{
    *mark = false;
    if (canonical == QStringLiteral("utf-8")) {
        *encoding = QStringConverter::Utf8;
        return true;
    }
    if (canonical == QStringLiteral("latin1") || canonical == QStringLiteral("ascii")) {
        *encoding = QStringConverter::Latin1;
        *mark = true;
        return true;
    }
    if (canonical == QStringLiteral("utf-16le")) {
        *encoding = QStringConverter::Utf16LE;
        return true;
    }
    if (canonical == QStringLiteral("utf-16be")) {
        *encoding = QStringConverter::Utf16BE;
        return true;
    }
    if (canonical == QStringLiteral("utf-32le")) {
        *encoding = QStringConverter::Utf32LE;
        return true;
    }
    if (canonical == QStringLiteral("utf-32be")) {
        *encoding = QStringConverter::Utf32BE;
        return true;
    }
    return false;
}

#ifdef EGT_AUTOTEST_HAVE_ICONV
bool iconvKnown(const QByteArray &name)
{
    iconv_t cd = iconv_open(name.constData(), "UTF-8");
    if (cd == reinterpret_cast<iconv_t>(-1)) {
        return false;
    }
    iconv_close(cd);
    return true;
}

bool iconvEncode(const QString &text, const QByteArray &name, QByteArray *out, QString *error)
{
    iconv_t cd = iconv_open(name.constData(), "UTF-8");
    if (cd == reinterpret_cast<iconv_t>(-1)) {
        if (error != nullptr) {
            *error = QStringLiteral("不认识的编码");
        }
        return false;
    }
    const QByteArray utf8 = text.toUtf8();
    char *input = const_cast<char *>(utf8.constData());
    size_t inputLeft = static_cast<size_t>(utf8.size());
    QByteArray result;
    char buffer[4096];
    bool ok = true;
    while (inputLeft > 0) {
        char *output = buffer;
        size_t outputLeft = sizeof(buffer);
        const size_t converted = iconv(cd, &input, &inputLeft, &output, &outputLeft);
        result.append(buffer, static_cast<int>(sizeof(buffer) - outputLeft));
        if (converted == static_cast<size_t>(-1)) {
            if (errno == E2BIG) {
                continue;
            }
            ok = false;
            if (error != nullptr) {
                *error = errno == EILSEQ ? QStringLiteral("字符无法用该编码表示")
                                         : QStringLiteral("编码转换失败");
            }
            break;
        }
    }
    iconv_close(cd);
    if (ok && out != nullptr) {
        *out = result;
    }
    return ok;
}

QString iconvDecode(const QByteArray &bytes, const QByteArray &name)
{
    iconv_t cd = iconv_open("UTF-8", name.constData());
    if (cd == reinterpret_cast<iconv_t>(-1)) {
        return QString::fromUtf8(bytes);
    }
    char *input = const_cast<char *>(bytes.constData());
    size_t inputLeft = static_cast<size_t>(bytes.size());
    QByteArray result;
    char buffer[4096];
    while (inputLeft > 0) {
        char *output = buffer;
        size_t outputLeft = sizeof(buffer);
        const size_t converted = iconv(cd, &input, &inputLeft, &output, &outputLeft);
        result.append(buffer, static_cast<int>(sizeof(buffer) - outputLeft));
        if (converted == static_cast<size_t>(-1)) {
            if (errno == E2BIG) {
                continue;
            }
            // Malformed sequence: emit a replacement character and skip one byte.
            result.append("\xEF\xBF\xBD", 3);
            if (inputLeft > 0) {
                ++input;
                --inputLeft;
            }
        }
    }
    iconv_close(cd);
    return QString::fromUtf8(result);
}
#endif

} // namespace

bool isKnownEncoding(const QString &name)
{
    if (name.trimmed().isEmpty()) {
        return false;
    }
    const QString canonical = canonicalName(name);
    QStringConverter::Encoding encoding = QStringConverter::Utf8;
    bool mark = false;
    if (builtinEncoding(canonical, &encoding, &mark)) {
        return true;
    }
#ifdef EGT_AUTOTEST_HAVE_ICONV
    return iconvKnown(name.trimmed().toUtf8());
#else
    return false;
#endif
}

bool encodeText(const QString &text, const QString &encoding, QByteArray *out, QString *error)
{
    const QString canonical = canonicalName(encoding);
    QStringConverter::Encoding converter = QStringConverter::Utf8;
    bool mark = false;
    if (builtinEncoding(canonical, &converter, &mark)) {
        if (mark) {
            const bool ascii = canonical == QStringLiteral("ascii");
            QByteArray bytes;
            bytes.reserve(text.size());
            for (const QChar ch : text) {
                const ushort value = ch.unicode();
                if (value > 0xFF || (ascii && value > 0x7F)) {
                    if (error != nullptr) {
                        *error = QStringLiteral("字符无法用该编码表示");
                    }
                    return false;
                }
                bytes.append(static_cast<char>(value));
            }
            if (out != nullptr) {
                *out = bytes;
            }
            return true;
        }
        QStringEncoder encoder(converter);
        if (!encoder.isValid()) {
            if (error != nullptr) {
                *error = QStringLiteral("不认识的编码");
            }
            return false;
        }
        const QByteArray encoded = encoder.encode(text);
        if (encoder.hasError()) {
            if (error != nullptr) {
                *error = QStringLiteral("字符无法用该编码表示");
            }
            return false;
        }
        if (out != nullptr) {
            *out = encoded;
        }
        return true;
    }
#ifdef EGT_AUTOTEST_HAVE_ICONV
    return iconvEncode(text, encoding.trimmed().toUtf8(), out, error);
#else
    if (error != nullptr) {
        *error = QStringLiteral("不认识的编码");
    }
    return false;
#endif
}

QString decodeText(const QByteArray &bytes, const QString &encoding)
{
    const QString canonical = canonicalName(encoding);
    QStringConverter::Encoding converter = QStringConverter::Utf8;
    bool mark = false;
    if (builtinEncoding(canonical, &converter, &mark)) {
        if (mark) {
            QString text;
            text.reserve(bytes.size());
            for (const char byte : bytes) {
                text.append(QChar(static_cast<uchar>(byte)));
            }
            return text;
        }
        QStringDecoder decoder(converter);
        if (!decoder.isValid()) {
            return QString::fromUtf8(bytes);
        }
        return decoder.decode(bytes);
    }
#ifdef EGT_AUTOTEST_HAVE_ICONV
    if (iconvKnown(encoding.trimmed().toUtf8())) {
        return iconvDecode(bytes, encoding.trimmed().toUtf8());
    }
#endif
    return QString::fromUtf8(bytes);
}

} // namespace egt::autotest
