#include "tools/ppk2/domain/model.h"

#include <QJsonValue>

#include <algorithm>
#include <cmath>

namespace egt::ppk2::domain {

namespace {

bool isFieldName(const QString &field)
{
    static const QStringList names = {QStringLiteral("r"),   QStringLiteral("gs"),
                                      QStringLiteral("gi"),  QStringLiteral("o"),
                                      QStringLiteral("s"),   QStringLiteral("i"),
                                      QStringLiteral("ug")};
    return names.contains(field);
}

std::array<double, kRangeCount> *arrayFor(CalibrationTable &table, const QString &field)
{
    if (field == QLatin1String("r")) {
        return &table.r;
    }
    if (field == QLatin1String("gs")) {
        return &table.gs;
    }
    if (field == QLatin1String("gi")) {
        return &table.gi;
    }
    if (field == QLatin1String("o")) {
        return &table.o;
    }
    if (field == QLatin1String("s")) {
        return &table.s;
    }
    if (field == QLatin1String("i")) {
        return &table.i;
    }
    if (field == QLatin1String("ug")) {
        return &table.ug;
    }
    return nullptr;
}

} // namespace

CalibrationTable CalibrationTable::overridden(const QString &field, int index, double value) const
{
    if (!isFieldName(field)) {
        throw std::invalid_argument("unknown calibration field");
    }
    if (index < 0 || index >= kRangeCount) {
        throw std::invalid_argument("calibration index outside 0..4");
    }
    if (field == QLatin1String("r") && value == 0.0) {
        return *this; // official behaviour: R = 0 counts as bad calibration and is not applied
    }
    CalibrationTable copy = *this;
    std::array<double, kRangeCount> *target = arrayFor(copy, field);
    (*target)[static_cast<size_t>(index)] = value;
    return copy;
}

SourceVoltage::SourceVoltage(int millivolts)
    : millivolts(std::max(kVddMinMv, std::min(kVddMaxMv, millivolts)))
{
}

std::pair<int, int> SourceVoltage::encoded() const
{
    const int diff = millivolts - kVddMinMv + 32;
    return {3 + diff / 256, diff % 256};
}

SampleWord SampleWord::fromUint32(quint32 word)
{
    SampleWord out;
    out.adc14 = static_cast<int>(word & 0x3FFFu) * 4;
    out.range = static_cast<int>((word >> 14) & 0x7u);
    out.counter = static_cast<int>((word >> 18) & 0x3Fu);
    out.logic = static_cast<int>((word >> 24) & 0xFFu);
    return out;
}

int counterGap(std::optional<int> previous, int current)
{
    if (!previous.has_value()) {
        return 0;
    }
    const int delta = (current - *previous - 1) % kCounterMod;
    return delta < 0 ? delta + kCounterMod : delta;
}

QStringList CaptureMeta::fieldNames()
{
    return {QStringLiteral("capture_id"),  QStringLiteral("mode"),
            QStringLiteral("vdd_mv"),      QStringLiteral("sample_rate"),
            QStringLiteral("n_samples"),   QStringLiteral("started_at"),
            QStringLiteral("duration_s"),  QStringLiteral("missed_samples"),
            QStringLiteral("calibrated"),  QStringLiteral("hw_code"),
            QStringLiteral("path")};
}

QJsonObject CaptureMeta::toJson() const
{
    QJsonObject object;
    object.insert(QStringLiteral("capture_id"), captureId);
    object.insert(QStringLiteral("mode"), mode);
    object.insert(QStringLiteral("vdd_mv"), vddMv);
    object.insert(QStringLiteral("sample_rate"), sampleRate);
    object.insert(QStringLiteral("n_samples"), nSamples);
    object.insert(QStringLiteral("started_at"), startedAt);
    object.insert(QStringLiteral("duration_s"), durationS);
    object.insert(QStringLiteral("missed_samples"), missedSamples);
    object.insert(QStringLiteral("calibrated"), calibrated);
    object.insert(QStringLiteral("hw_code"), hwCode.has_value() ? QJsonValue(*hwCode)
                                                                : QJsonValue(QJsonValue::Null));
    object.insert(QStringLiteral("path"), path);
    return object;
}

CaptureMeta CaptureMeta::fromJson(const QJsonObject &object, bool *ok, QString *error)
{
    CaptureMeta meta;
    auto fail = [&](const QString &why) {
        if (ok) {
            *ok = false;
        }
        if (error) {
            *error = why;
        }
        return CaptureMeta();
    };
    const QStringList required = {
        QStringLiteral("capture_id"), QStringLiteral("mode"),          QStringLiteral("vdd_mv"),
        QStringLiteral("sample_rate"), QStringLiteral("n_samples"),    QStringLiteral("started_at"),
        QStringLiteral("duration_s"), QStringLiteral("missed_samples"), QStringLiteral("calibrated")};
    for (const QString &key : required) {
        if (!object.contains(key)) {
            return fail(QStringLiteral("missing meta field %1").arg(key));
        }
    }
    if (!object.value(QStringLiteral("capture_id")).isString()
        || !object.value(QStringLiteral("mode")).isString()) {
        return fail(QStringLiteral("meta id/mode are not strings"));
    }
    meta.captureId = object.value(QStringLiteral("capture_id")).toString();
    meta.mode = object.value(QStringLiteral("mode")).toString();
    meta.vddMv = object.value(QStringLiteral("vdd_mv")).toInt();
    meta.sampleRate = object.value(QStringLiteral("sample_rate")).toDouble();
    meta.nSamples = static_cast<qint64>(object.value(QStringLiteral("n_samples")).toDouble());
    meta.startedAt = object.value(QStringLiteral("started_at")).toDouble();
    meta.durationS = object.value(QStringLiteral("duration_s")).toDouble();
    meta.missedSamples =
        static_cast<qint64>(object.value(QStringLiteral("missed_samples")).toDouble());
    meta.calibrated = object.value(QStringLiteral("calibrated")).toBool();
    const QJsonValue hw = object.value(QStringLiteral("hw_code"));
    if (!hw.isNull() && !hw.isUndefined()) {
        meta.hwCode = hw.toInt();
    }
    meta.path = object.value(QStringLiteral("path")).toString();
    if (ok) {
        *ok = true;
    }
    return meta;
}

std::optional<double> finiteOrNone(std::optional<double> value)
{
    if (!value.has_value() || !std::isfinite(*value)) {
        return std::nullopt;
    }
    return value;
}

} // namespace egt::ppk2::domain
