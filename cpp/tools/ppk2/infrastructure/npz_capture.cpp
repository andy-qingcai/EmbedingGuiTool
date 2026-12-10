#include "tools/ppk2/infrastructure/npz_capture.h"

#include "tools/ppk2/application/dtos.h"
#include "tools/ppk2/domain/model.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace egt::ppk2::infrastructure {

namespace {

constexpr char kNpzMagic[] = "\x93NUMPY";

// -- little-endian helpers ------------------------------------------------------

void appendU16(QByteArray &out, quint16 value)
{
    out.append(static_cast<char>(value & 0xFFu));
    out.append(static_cast<char>((value >> 8) & 0xFFu));
}

void appendU32(QByteArray &out, quint32 value)
{
    out.append(static_cast<char>(value & 0xFFu));
    out.append(static_cast<char>((value >> 8) & 0xFFu));
    out.append(static_cast<char>((value >> 16) & 0xFFu));
    out.append(static_cast<char>((value >> 24) & 0xFFu));
}

quint16 readU16(const QByteArray &data, int offset)
{
    const auto *bytes = reinterpret_cast<const uchar *>(data.constData() + offset);
    return static_cast<quint16>(bytes[0] | (bytes[1] << 8));
}

quint32 readU32(const QByteArray &data, int offset)
{
    const auto *bytes = reinterpret_cast<const uchar *>(data.constData() + offset);
    return static_cast<quint32>(bytes[0]) | (static_cast<quint32>(bytes[1]) << 8)
        | (static_cast<quint32>(bytes[2]) << 16) | (static_cast<quint32>(bytes[3]) << 24);
}

// -- CRC32 (stored ZIP entries) --------------------------------------------------

quint32 crc32Of(const QByteArray &data)
{
    static quint32 table[256] = {};
    static bool ready = false;
    if (!ready) {
        for (quint32 i = 0; i < 256; ++i) {
            quint32 value = i;
            for (int bit = 0; bit < 8; ++bit) {
                value = (value & 1u) ? (0xEDB88320u ^ (value >> 1)) : (value >> 1);
            }
            table[i] = value;
        }
        ready = true;
    }
    quint32 crc = 0xFFFFFFFFu;
    for (const char byte : data) {
        crc = table[(crc ^ static_cast<quint8>(byte)) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

// -- .npy v1 ---------------------------------------------------------------------

QByteArray npyArray(const QByteArray &descr, const QByteArray &payload, qint64 count,
                    bool scalar)
{
    const QString shape = scalar ? QStringLiteral("()")
                                 : QStringLiteral("(%1,)").arg(count);
    QByteArray header = QStringLiteral("{'descr': '%1', 'fortran_order': False, 'shape': %2, }")
                            .arg(QString::fromLatin1(descr), shape)
                            .toUtf8();
    constexpr int prefix = 6 + 2 + 2; // magic + version + header length
    const int total = prefix + header.size() + 1;
    const int pad = (16 - (total % 16)) % 16;
    header.append(QByteArray(pad, ' '));
    header.append('\n');

    QByteArray out;
    out.append(kNpzMagic, 6);
    out.append('\x01');
    out.append('\x00');
    appendU16(out, static_cast<quint16>(header.size()));
    out.append(header);
    out.append(payload);
    return out;
}

QByteArray npyString(const QByteArray &utf8Json)
{
    const QVector<uint> codePoints = QString::fromUtf8(utf8Json).toUcs4();
    QByteArray payload;
    payload.reserve(codePoints.size() * 4);
    for (const uint codePoint : codePoints) {
        appendU32(payload, codePoint);
    }
    const QByteArray descr = QStringLiteral("<U%1").arg(codePoints.size()).toLatin1();
    return npyArray(descr, payload, codePoints.size(), true);
}

QByteArray npyFloat32(const QVector<float> &values)
{
    QByteArray payload;
    payload.reserve(values.size() * 4);
    for (const float value : values) {
        quint32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        appendU32(payload, bits);
    }
    return npyArray("<f4", payload, values.size(), false);
}

QByteArray npyUint8(const QByteArray &values)
{
    return npyArray("|u1", values, values.size(), false);
}

// -- stored ZIP ------------------------------------------------------------------

struct ZipEntry {
    QByteArray name;
    QByteArray data;
};

QByteArray buildStoredZip(const QVector<ZipEntry> &entries)
{
    struct Central {
        QByteArray name;
        quint32 crc = 0;
        quint32 size = 0;
        quint32 offset = 0;
    };
    QByteArray body;
    QVector<Central> central;
    for (const ZipEntry &entry : entries) {
        Central record;
        record.name = entry.name;
        record.crc = crc32Of(entry.data);
        record.size = static_cast<quint32>(entry.data.size());
        record.offset = static_cast<quint32>(body.size());

        appendU32(body, 0x04034B50u); // local file header
        appendU16(body, 20);          // version needed
        appendU16(body, 0);           // flags
        appendU16(body, 0);           // method: stored
        appendU16(body, 0);           // mod time
        appendU16(body, 0x21);        // mod date: 1980-01-01
        appendU32(body, record.crc);
        appendU32(body, record.size);
        appendU32(body, record.size);
        appendU16(body, static_cast<quint16>(record.name.size()));
        appendU16(body, 0); // extra length
        body.append(record.name);
        body.append(entry.data);
        central.append(record);
    }

    const quint32 centralOffset = static_cast<quint32>(body.size());
    for (const Central &record : central) {
        appendU32(body, 0x02014B50u); // central directory header
        appendU16(body, 20);          // version made by
        appendU16(body, 20);          // version needed
        appendU16(body, 0);           // flags
        appendU16(body, 0);           // method
        appendU16(body, 0);           // mod time
        appendU16(body, 0x21);        // mod date
        appendU32(body, record.crc);
        appendU32(body, record.size);
        appendU32(body, record.size);
        appendU16(body, static_cast<quint16>(record.name.size()));
        appendU16(body, 0); // extra
        appendU16(body, 0); // comment
        appendU16(body, 0); // disk number
        appendU16(body, 0); // internal attributes
        appendU32(body, 0); // external attributes
        appendU32(body, record.offset);
        body.append(record.name);
    }
    const quint32 centralSize = static_cast<quint32>(body.size()) - centralOffset;

    appendU32(body, 0x06054B50u); // end of central directory
    appendU16(body, 0);
    appendU16(body, 0);
    appendU16(body, static_cast<quint16>(central.size()));
    appendU16(body, static_cast<quint16>(central.size()));
    appendU32(body, centralSize);
    appendU32(body, centralOffset);
    appendU16(body, 0); // comment length
    return body;
}

// -- reading ---------------------------------------------------------------------

struct NpyArrayInfo {
    QByteArray descr;
    qint64 count = 0;
    bool scalar = false;
    QByteArray payload;
};

NpyArrayInfo parseNpy(const QByteArray &data, const QString &entry)
{
    if (data.size() < 10 || data.left(6) != QByteArray(kNpzMagic, 6)) {
        throw application::CaptureError(
            QStringLiteral("npz 条目 %1 不是 .npy（魔数不符）").arg(entry));
    }
    const int major = static_cast<quint8>(data.at(6));
    if (major != 1) {
        throw application::CaptureError(
            QStringLiteral("npz 条目 %1 使用了不支持的 .npy %2.x 格式").arg(entry).arg(major));
    }
    const int headerLength = readU16(data, 8);
    if (headerLength <= 0 || 10 + headerLength > data.size()) {
        throw application::CaptureError(
            QStringLiteral("npz 条目 %1 的 .npy 头长度非法").arg(entry));
    }
    const QString header = QString::fromLatin1(data.mid(10, headerLength));

    NpyArrayInfo info;
    const int descrStart = header.indexOf(QStringLiteral("'descr': '"));
    if (descrStart < 0) {
        throw application::CaptureError(
            QStringLiteral("npz 条目 %1 缺少 descr").arg(entry));
    }
    const int valueStart = descrStart + 10;
    const int descrEnd = header.indexOf(QLatin1Char('\''), valueStart);
    if (descrEnd < 0) {
        throw application::CaptureError(
            QStringLiteral("npz 条目 %1 的 descr 不完整").arg(entry));
    }
    info.descr = header.mid(valueStart, descrEnd - valueStart).toLatin1();

    const int shapeStart = header.indexOf(QStringLiteral("'shape': ("));
    if (shapeStart < 0) {
        throw application::CaptureError(
            QStringLiteral("npz 条目 %1 缺少 shape").arg(entry));
    }
    const int shapeValue = shapeStart + 10;
    const int shapeEnd = header.indexOf(QLatin1Char(')'), shapeValue);
    if (shapeEnd < 0) {
        throw application::CaptureError(
            QStringLiteral("npz 条目 %1 的 shape 不完整").arg(entry));
    }
    const QString shape = header.mid(shapeValue, shapeEnd - shapeValue).trimmed();
    if (shape.isEmpty()) {
        info.scalar = true;
        info.count = 1;
    } else {
        bool ok = false;
        info.count = shape.section(QLatin1Char(','), 0, 0).trimmed().toLongLong(&ok);
        if (!ok || info.count < 0) {
            throw application::CaptureError(
                QStringLiteral("npz 条目 %1 的 shape 非法").arg(entry));
        }
    }
    info.payload = data.mid(10 + headerLength);
    return info;
}

QByteArray unicodePayloadToUtf8(const QByteArray &payload, qint64 count, const QString &entry)
{
    if (payload.size() != count * 4) {
        throw application::CaptureError(
            QStringLiteral("npz 条目 %1 的字符串长度与 shape 不符").arg(entry));
    }
    QVector<uint> codePoints;
    codePoints.reserve(static_cast<int>(count));
    for (qint64 i = 0; i < count; ++i) {
        codePoints.append(readU32(payload, static_cast<int>(i * 4)));
    }
    return QString::fromUcs4(reinterpret_cast<const char32_t *>(codePoints.constData()),
                             codePoints.size())
        .toUtf8();
}

} // namespace

// -- public ------------------------------------------------------------------------

void validateCaptureId(const QString &captureId)
{
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9_][A-Za-z0-9._-]*$"));
    if (captureId.isEmpty() || !pattern.match(captureId).hasMatch()
        || captureId.contains(QStringLiteral(".."))) {
        throw application::CaptureError(
            QStringLiteral("非法采集 ID：%1").arg(captureId));
    }
}

NpzCapture readNpzCapture(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        throw application::CaptureError(
            QStringLiteral("读取采集失败（%1）：%2").arg(path, file.errorString()));
    }
    const QByteArray raw = file.readAll();
    file.close();

    int eocd = -1;
    const int searchFloor = std::max<int>(0, static_cast<int>(raw.size()) - 65557);
    for (int offset = raw.size() - 22; offset >= searchFloor; --offset) {
        if (readU32(raw, offset) == 0x06054B50u) {
            eocd = offset;
            break;
        }
    }
    if (eocd < 0) {
        throw application::CaptureError(
            QStringLiteral("读取采集失败（%1）：不是 ZIP/npz 文件").arg(path));
    }
    const int entries = readU16(raw, eocd + 10);
    const quint32 centralOffset = readU32(raw, eocd + 16);

    QMap<QString, QByteArray> members;
    int cursor = static_cast<int>(centralOffset);
    for (int index = 0; index < entries; ++index) {
        if (cursor < 0 || cursor + 46 > raw.size()
            || readU32(raw, cursor) != 0x02014B50u) {
            throw application::CaptureError(
                QStringLiteral("读取采集失败（%1）：中央目录损坏").arg(path));
        }
        const quint16 method = readU16(raw, cursor + 10);
        const quint32 crc = readU32(raw, cursor + 16);
        const quint32 compressedSize = readU32(raw, cursor + 20);
        const quint32 uncompressedSize = readU32(raw, cursor + 24);
        const quint16 nameLength = readU16(raw, cursor + 28);
        const quint16 extraLength = readU16(raw, cursor + 30);
        const quint16 commentLength = readU16(raw, cursor + 32);
        const quint32 localOffset = readU32(raw, cursor + 42);
        const QString name = QString::fromUtf8(raw.mid(cursor + 46, nameLength));
        cursor += 46 + nameLength + extraLength + commentLength;

        if (method != 0) {
            throw application::CaptureError(
                QStringLiteral("读取采集失败（%1）：条目 %2 使用了压缩（本读取器仅支持 stored）")
                    .arg(path, name));
        }
        if (localOffset + 30 > static_cast<quint32>(raw.size())
            || readU32(raw, static_cast<int>(localOffset)) != 0x04034B50u) {
            throw application::CaptureError(
                QStringLiteral("读取采集失败（%1）：条目 %2 的本地头损坏").arg(path, name));
        }
        const quint16 localNameLength = readU16(raw, static_cast<int>(localOffset) + 26);
        const quint16 localExtraLength = readU16(raw, static_cast<int>(localOffset) + 28);
        const int dataStart =
            static_cast<int>(localOffset) + 30 + localNameLength + localExtraLength;
        if (dataStart + static_cast<int>(compressedSize) > raw.size()) {
            throw application::CaptureError(
                QStringLiteral("读取采集失败（%1）：条目 %2 数据越界").arg(path, name));
        }
        const QByteArray data = raw.mid(dataStart, static_cast<int>(compressedSize));
        if (compressedSize != uncompressedSize || crc32Of(data) != crc) {
            throw application::CaptureError(
                QStringLiteral("读取采集失败（%1）：条目 %2 校验失败").arg(path, name));
        }
        members.insert(name, data);
    }

    const QSet<QString> expected = {QStringLiteral("meta.npy"), QStringLiteral("current_ua.npy"),
                                    QStringLiteral("logic.npy")};
    QSet<QString> actual;
    for (auto it = members.constBegin(); it != members.constEnd(); ++it) {
        actual.insert(it.key());
    }
    if (actual != expected) {
        throw application::CaptureError(
            QStringLiteral("npz 键集合不符（%1）：期望 meta/current_ua/logic，实际 %2")
                .arg(path, QStringList(actual.values()).join(QLatin1Char(','))));
    }

    const NpyArrayInfo metaArray = parseNpy(members.value(QStringLiteral("meta.npy")),
                                            QStringLiteral("meta"));
    if (!metaArray.descr.startsWith("<U")) {
        throw application::CaptureError(
            QStringLiteral("npz 的 meta 应为 unicode 字符串（%1）").arg(path));
    }
    qint64 metaChars = metaArray.count;
    if (metaArray.scalar) {
        bool charsOk = false;
        metaChars = metaArray.descr.mid(2).toLongLong(&charsOk);
        if (!charsOk) {
            throw application::CaptureError(
                QStringLiteral("npz 的 meta dtype 非法（%1）").arg(path));
        }
    }
    const QByteArray metaJson = unicodePayloadToUtf8(metaArray.payload, metaChars,
                                                     QStringLiteral("meta"));
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(metaJson, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        throw application::CaptureError(
            QStringLiteral("npz 的 meta 不是合法 JSON（%1）：%2")
                .arg(path, parseError.errorString()));
    }
    bool metaOk = false;
    QString metaError;
    domain::CaptureMeta meta = domain::CaptureMeta::fromJson(document.object(), &metaOk,
                                                             &metaError);
    if (!metaOk) {
        throw application::CaptureError(
            QStringLiteral("npz 的 meta 不是合法的 CaptureMeta JSON（%1）：%2")
                .arg(path, metaError));
    }

    const NpyArrayInfo currentArray = parseNpy(
        members.value(QStringLiteral("current_ua.npy")), QStringLiteral("current_ua"));
    if (currentArray.descr != QLatin1String("<f4")) {
        throw application::CaptureError(
            QStringLiteral("npz 的 current_ua 应为 float32（%1）：%2")
                .arg(path, QString::fromLatin1(currentArray.descr)));
    }
    const NpyArrayInfo logicArray = parseNpy(members.value(QStringLiteral("logic.npy")),
                                             QStringLiteral("logic"));
    if (logicArray.descr != QLatin1String("|u1")) {
        throw application::CaptureError(
            QStringLiteral("npz 的 logic 应为 uint8（%1）：%2")
                .arg(path, QString::fromLatin1(logicArray.descr)));
    }
    if (currentArray.payload.size() != currentArray.count * 4
        || logicArray.payload.size() != logicArray.count) {
        throw application::CaptureError(
            QStringLiteral("npz 数组长度与 shape 不符（%1）").arg(path));
    }
    if (currentArray.count != logicArray.count
        || meta.nSamples != currentArray.count) {
        throw application::CaptureError(
            QStringLiteral("npz 的样本数不一致（%1）：meta=%2 current=%3 logic=%4")
                .arg(path)
                .arg(meta.nSamples)
                .arg(currentArray.count)
                .arg(logicArray.count));
    }

    NpzCapture capture;
    capture.path = path;
    capture.meta = meta;
    capture.currentUa.reserve(static_cast<int>(currentArray.count));
    for (qint64 i = 0; i < currentArray.count; ++i) {
        const quint32 bits = readU32(currentArray.payload, static_cast<int>(i * 4));
        float value = 0.0F;
        std::memcpy(&value, &bits, sizeof(value));
        capture.currentUa.append(value);
    }
    capture.logic = logicArray.payload;
    return capture;
}

// -- writer ------------------------------------------------------------------------

NpzCaptureWriter::NpzCaptureWriter(QString spoolPath, QString npzPath,
                                   std::unique_ptr<QFile> handle, const QJsonObject &meta)
    : m_spoolPath(std::move(spoolPath))
    , m_npzPath(std::move(npzPath))
    , m_handle(std::move(handle))
    , m_metaDict(meta)
{
}

NpzCaptureWriter::~NpzCaptureWriter()
{
    closeHandle();
}

QString NpzCaptureWriter::captureId() const
{
    return m_metaDict.value(QStringLiteral("capture_id")).toString();
}

domain::CaptureMeta NpzCaptureWriter::meta() const
{
    bool ok = false;
    QString error;
    const domain::CaptureMeta meta = domain::CaptureMeta::fromJson(refreshedJson(), &ok, &error);
    if (!ok) {
        throw application::CaptureError(
            QStringLiteral("采集元数据损坏：%1").arg(error));
    }
    return meta;
}

void NpzCaptureWriter::append(const application::SampleBatch &batch)
{
    requireOpen(QStringLiteral("写入样本"));
    const int count = batch.currentUa.size();
    if (batch.logic.size() != count) {
        throw application::CaptureError(
            QStringLiteral("样本批不一致：%1 逻辑字节 vs %2 电流值")
                .arg(batch.logic.size())
                .arg(count));
    }
    if (count == 0) {
        return;
    }
    QByteArray records(count * kSpoolItemSize, '\0');
    char *out = records.data();
    for (int i = 0; i < count; ++i) {
        quint32 bits = 0;
        const float value = batch.currentUa.at(i);
        std::memcpy(&bits, &value, sizeof(bits));
        out[0] = static_cast<char>(bits & 0xFFu);
        out[1] = static_cast<char>((bits >> 8) & 0xFFu);
        out[2] = static_cast<char>((bits >> 16) & 0xFFu);
        out[3] = static_cast<char>((bits >> 24) & 0xFFu);
        out[4] = batch.logic.at(i);
        out += kSpoolItemSize;
    }
    if (m_handle->write(records) != records.size() || !m_handle->flush()) {
        throw application::CaptureError(
            QStringLiteral("写入中转文件失败（%1）：%2")
                .arg(m_spoolPath, m_handle->errorString()));
    }
    m_nSamples += count;
}

void NpzCaptureWriter::updateMeta(const QVariantMap &fields)
{
    const QStringList allowed = domain::CaptureMeta::fieldNames();
    for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
        if (!allowed.contains(it.key())) {
            throw application::CaptureError(
                QStringLiteral("updateMeta 收到未知字段：%1，合法字段：%2")
                    .arg(it.key(), allowed.join(QLatin1Char(','))));
        }
        QJsonValue value;
        if (!it.value().isValid() || it.value().isNull()) {
            value = QJsonValue(QJsonValue::Null);
        } else {
            value = QJsonValue::fromVariant(it.value());
        }
        m_metaDict.insert(it.key(), value);
    }
}

QString NpzCaptureWriter::finalize()
{
    requireOpen(QStringLiteral("完结采集"));
    if (!m_handle->flush()) {
        throw application::CaptureError(
            QStringLiteral("刷新中转文件失败（%1）：%2")
                .arg(m_spoolPath, m_handle->errorString()));
    }
    const qint64 spoolSize = m_handle->size();
    if (spoolSize < 0) {
        throw application::CaptureError(
            QStringLiteral("读取中转文件大小失败（%1）").arg(m_spoolPath));
    }
    if (spoolSize % kSpoolItemSize != 0) {
        throw application::CaptureError(
            QStringLiteral("中转文件损坏：%1 大小 %2 不是 %3 字节记录的整数倍；已保留原文件")
                .arg(m_spoolPath)
                .arg(spoolSize)
                .arg(kSpoolItemSize));
    }
    if (!m_handle->seek(0)) {
        throw application::CaptureError(
            QStringLiteral("读取中转文件失败（%1）").arg(m_spoolPath));
    }
    const QByteArray raw = m_handle->readAll();
    if (raw.size() != spoolSize) {
        throw application::CaptureError(
            QStringLiteral("读取中转文件失败（%1）：读到的字节数与文件大小不符")
                .arg(m_spoolPath));
    }
    const qint64 count = spoolSize / kSpoolItemSize;
    QVector<float> currents;
    currents.reserve(static_cast<int>(count));
    QByteArray logic;
    logic.reserve(static_cast<int>(count));
    for (qint64 i = 0; i < count; ++i) {
        const int offset = static_cast<int>(i * kSpoolItemSize);
        const quint32 bits = readU32(raw, offset);
        float value = 0.0F;
        std::memcpy(&value, &bits, sizeof(value));
        currents.append(value);
        logic.append(raw.at(offset + 4));
    }

    if (QFileInfo::exists(m_npzPath)) {
        throw application::CaptureError(
            QStringLiteral("目标 npz 已存在，拒绝覆盖（%1）；已保留中转文件").arg(m_npzPath));
    }
    QJsonObject metaJson = refreshedJson();
    metaJson.insert(QStringLiteral("path"), m_npzPath);
    const QByteArray metaBytes = QJsonDocument(metaJson).toJson(QJsonDocument::Compact);

    QVector<ZipEntry> entries;
    entries.append({QByteArrayLiteral("meta.npy"), npyString(metaBytes)});
    entries.append({QByteArrayLiteral("current_ua.npy"), npyFloat32(currents)});
    entries.append({QByteArrayLiteral("logic.npy"), npyUint8(logic)});
    const QByteArray archive = buildStoredZip(entries);

    const QString tmpPath = m_npzPath + QStringLiteral(".tmp");
    QFile tmp(tmpPath);
    if (!tmp.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        throw application::CaptureError(
            QStringLiteral("写出 npz 失败（%1）：%2").arg(tmpPath, tmp.errorString()));
    }
    const bool written = tmp.write(archive) == archive.size() && tmp.flush();
    tmp.close();
    if (!written) {
        QFile::remove(tmpPath);
        throw application::CaptureError(
            QStringLiteral("写出 npz 失败（%1）").arg(tmpPath));
    }
    // Move the finished npz into place without ever clobbering a file.
    if (QFileInfo::exists(m_npzPath)) {
        QFile::remove(tmpPath);
        throw application::CaptureError(
            QStringLiteral("目标 npz 已被并发创建，拒绝覆盖（%1）；已保留中转文件")
                .arg(m_npzPath));
    }
    if (QFileInfo::exists(m_npzPath)) {
        QFile::remove(tmpPath);
        throw application::CaptureError(
            QStringLiteral("目标 npz 已被并发创建，拒绝覆盖（%1）；已保留中转文件")
                .arg(m_npzPath));
    }
    if (!QFile::rename(tmpPath, m_npzPath)) {
        QFile::remove(tmpPath);
        throw application::CaptureError(
            QStringLiteral("目标 npz 无法晋升（%1）；已保留中转文件").arg(m_npzPath));
    }
    closeHandle();
    if (!QFile::remove(m_spoolPath)) {
        qWarning("ppk2: 删除中转文件 %s 失败（npz 已完成）",
                 qUtf8Printable(m_spoolPath));
    }
    m_finalized = true;
    return m_npzPath;
}

void NpzCaptureWriter::abort()
{
    if (m_finalized) {
        throw application::CaptureError(QStringLiteral("采集已完结，不能再 abort"));
    }
    if (m_aborted) {
        return;
    }
    m_aborted = true;
    closeHandle();
}

QJsonObject NpzCaptureWriter::refreshedJson() const
{
    QJsonObject object = m_metaDict;
    object.insert(QStringLiteral("n_samples"), m_nSamples);
    // The sample axis is the device's fixed 10 us tick, so the duration is the
    // nominal one - the same definition as ppk2_mcp, which reads these files.
    const double duration = std::round(static_cast<double>(m_nSamples)
                                       / domain::kSampleRateHz * 1e6)
        / 1e6;
    object.insert(QStringLiteral("duration_s"), duration);
    return object;
}

void NpzCaptureWriter::requireOpen(const QString &action) const
{
    if (m_finalized) {
        throw application::CaptureError(
            QStringLiteral("%1失败：采集已完结（%2）").arg(action, m_spoolPath));
    }
    if (m_aborted) {
        throw application::CaptureError(
            QStringLiteral("%1失败：采集已放弃（%2）").arg(action, m_spoolPath));
    }
}

void NpzCaptureWriter::closeHandle()
{
    if (m_handle) {
        m_handle->close();
        m_handle.reset();
    }
}

// -- repository --------------------------------------------------------------------

NpzCaptureRepository::NpzCaptureRepository(QString baseDir, application::Clock *clock)
    : m_baseDir(std::move(baseDir))
    , m_clock(clock)
{
    if (!m_clock) {
        m_ownedClock = std::make_unique<application::SystemClock>();
        m_clock = m_ownedClock.get();
    }
}

NpzCaptureRepository::~NpzCaptureRepository() = default;

std::unique_ptr<application::CaptureWriter> NpzCaptureRepository::start(
    const domain::CaptureMeta &meta)
{
    validateCaptureId(meta.captureId);
    const QString runDir = ensureRunDir();
    const QString spoolPath = runDir + QLatin1Char('/') + meta.captureId
        + QString::fromLatin1(kSpoolSuffix);
    const QString npzPath = runDir + QLatin1Char('/') + meta.captureId
        + QStringLiteral(".npz");
    for (const QString &path : {spoolPath, npzPath}) {
        if (QFileInfo::exists(path)) {
            throw application::CaptureError(
                QStringLiteral("采集文件已存在，拒绝覆盖：%1").arg(path));
        }
    }
    auto handle = std::make_unique<QFile>(spoolPath);
    if (!handle->open(QIODevice::ReadWrite | QIODevice::NewOnly)) {
        throw application::CaptureError(
            QStringLiteral("创建中转文件失败（%1）：%2")
                .arg(spoolPath, handle->errorString()));
    }
    return std::make_unique<NpzCaptureWriter>(spoolPath, npzPath, std::move(handle),
                                              meta.toJson());
}

QString NpzCaptureRepository::runDir() const
{
    return m_runDir;
}

QString NpzCaptureRepository::ensureRunDir()
{
    if (!m_runDir.isEmpty()) {
        return m_runDir;
    }
    const QDateTime now =
        QDateTime::fromMSecsSinceEpoch(m_clock->nowNs() / 1'000'000LL);
    const QString stamp = now.toString(QStringLiteral("yyyyMMdd_HHmmss"));
    const QString runDir = m_baseDir + QStringLiteral("/ppk2_") + stamp;
    if (!QDir().mkpath(runDir)) {
        throw application::CaptureError(
            QStringLiteral("创建采集目录失败（%1）").arg(runDir));
    }
    m_runDir = runDir;
    return m_runDir;
}

} // namespace egt::ppk2::infrastructure
