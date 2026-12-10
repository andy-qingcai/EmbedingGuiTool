#include "tools/ppk2/presentation/chart.h"

#include "tools/ppk2/domain/model.h"

#include <QPainter>
#include <QPen>

#include <algorithm>
#include <cmath>
#include <vector>

namespace egt::ppk2::presentation {

namespace {

constexpr int kMarginLeft = 74;
constexpr int kMarginTop = 12;
constexpr int kMarginRight = 16;
constexpr int kMarginBottom = 28;

const QColor kBackground("#0d1117");
const QColor kGrid("#21262d");
const QColor kBorder("#30363d");
const QColor kText("#8b949e");
const QColor kEnvelope(9, 105, 218, 90);
const QColor kMid(9, 105, 218, 220);
const QColor kGap(110, 119, 129, 110);
const QColor kPlaceholder("#6e7781");

} // namespace

QString formatCurrentUa(double valueUa)
{
    const bool negative = valueUa < 0;
    double value = std::abs(valueUa);
    QString text;
    if (value >= 1'000'000.0) {
        text = QStringLiteral("%1 A").arg(value / 1e6, 0, 'g', 3);
    } else if (value >= 1'000.0) {
        text = QStringLiteral("%1 mA").arg(value / 1e3, 0, 'g', 3);
    } else if (value >= 1.0) {
        text = QStringLiteral("%1 µA").arg(value, 0, 'g', 3);
    } else {
        text = QStringLiteral("%1 nA").arg(value * 1e3, 0, 'g', 3);
    }
    return negative ? QStringLiteral("-") + text : text;
}

QString formatTimeS(double seconds)
{
    seconds = std::max(0.0, seconds);
    if (seconds < 1.0) {
        return QStringLiteral("%1 ms").arg(seconds * 1e3, 0, 'f', 0);
    }
    if (seconds < 10.0) {
        return QStringLiteral("%1 s").arg(seconds, 0, 'f', 2);
    }
    if (seconds < 60.0) {
        return QStringLiteral("%1 s").arg(seconds, 0, 'f', 1);
    }
    const int minutes = static_cast<int>(seconds / 60.0);
    const double rest = seconds - minutes * 60.0;
    return QStringLiteral("%1m%2s").arg(minutes).arg(rest, 4, 'f', 1, QLatin1Char('0'));
}

PowerChart::PowerChart(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(240, 140);
    setMouseTracking(true);
}

void PowerChart::setEnvelope(EnvelopeBuffer *envelope)
{
    m_envelope = envelope;
    update();
}

void PowerChart::setWindowSeconds(std::optional<double> seconds)
{
    if (seconds.has_value() && *seconds <= 0.0) {
        throw std::invalid_argument("window must be positive or nullopt");
    }
    m_windowSeconds = seconds;
    update();
}

void PowerChart::setLogScale(bool enabled)
{
    m_logScale = enabled;
    update();
}

void PowerChart::refresh()
{
    update();
}

void PowerChart::clear()
{
    m_envelope = nullptr;
    update();
}

bool PowerChart::hasData() const
{
    return m_envelope != nullptr && m_envelope->size() > 0;
}

void PowerChart::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QColor background = dark ? kBackground : QColor("#ffffff");
    const QColor grid = dark ? kGrid : QColor("#eaeef2");
    const QColor border = dark ? kBorder : QColor("#d0d7de");
    const QColor label = dark ? kText : QColor("#57606a");
    const QColor placeholder = dark ? kPlaceholder : QColor("#57606a");
    painter.fillRect(rect(), background);
    painter.setRenderHint(QPainter::Antialiasing, false);

    const int plotLeft = kMarginLeft;
    const int plotTop = kMarginTop;
    const int plotWidth = std::max(1, width() - plotLeft - kMarginRight);
    const int plotHeight = std::max(1, height() - plotTop - kMarginBottom);
    const QRect plot(plotLeft, plotTop, plotWidth, plotHeight);

    if (!m_envelope || m_envelope->size() == 0) {
        painter.setPen(placeholder);
        painter.drawText(rect(), Qt::AlignCenter,
                         QStringLiteral("开始测量后显示电流曲线"));
        return;
    }
    const std::optional<qint64> first = m_envelope->firstIndex();
    const qint64 end = m_envelope->latestIndex() + 1;
    if (!first.has_value() || end <= *first) {
        painter.setPen(placeholder);
        painter.drawText(rect(), Qt::AlignCenter,
                         QStringLiteral("开始测量后显示电流曲线"));
        return;
    }
    qint64 start = *first;
    if (m_windowSeconds.has_value()) {
        start = std::max(*first, end - static_cast<qint64>(*m_windowSeconds
                                                           * domain::kSampleRateHz));
    }
    const QVector<Bucket> visible = m_envelope->window(start, end);
    if (visible.isEmpty()) {
        painter.setPen(placeholder);
        painter.drawText(rect(), Qt::AlignCenter,
                         QStringLiteral("开始测量后显示电流曲线"));
        return;
    }

    const double t0 = static_cast<double>(visible.first().startIndex)
        / domain::kSampleRateHz;
    const double stepS = static_cast<double>(m_envelope->bucketSamples())
        / domain::kSampleRateHz;
    double t1 = static_cast<double>(visible.last().startIndex) / domain::kSampleRateHz
        + stepS;
    if (t1 <= t0) {
        t1 = t0 + std::max(stepS, 1e-6);
    }
    double lo = 0.0;
    double hi = 0.0;
    bool any = false;
    for (const Bucket &bucket : visible) {
        if (!bucket.minUa.has_value() || !bucket.maxUa.has_value()) {
            continue;
        }
        if (!any) {
            lo = *bucket.minUa;
            hi = *bucket.maxUa;
            any = true;
        } else {
            lo = std::min(lo, *bucket.minUa);
            hi = std::max(hi, *bucket.maxUa);
        }
    }
    if (!any) {
        painter.setPen(placeholder);
        painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("没有有效样本"));
        return;
    }
    if (m_logScale) {
        lo = std::log10(std::max(lo, 1e-6));
        hi = std::log10(std::max(hi, 1e-6));
    }
    if (hi - lo < 1e-9) {
        hi += 1e-6;
        lo -= 1e-6;
    }
    const double pad = (hi - lo) * 0.08;
    lo -= pad;
    hi += pad;
    const double span = hi - lo;

    // -- grid ---------------------------------------------------------------
    painter.setPen(border);
    painter.drawRect(plot);
    painter.setPen(grid);
    for (int i = 1; i < 5; ++i) {
        const int x = plot.left() + plot.width() * i / 5;
        painter.drawLine(x, plot.top(), x, plot.bottom());
        const int y = plot.top() + plot.height() * i / 5;
        painter.drawLine(plot.left(), y, plot.right(), y);
    }

    // -- fold buckets into pixel columns ------------------------------------
    struct Column {
        bool has = false;
        double min = 0.0;
        double max = 0.0;
        double mid = 0.0;
        bool midValid = false;
        bool gap = false;
    };
    std::vector<Column> columns(static_cast<size_t>(plotWidth));
    auto mapValue = [&](double value) {
        if (m_logScale) {
            value = std::log10(std::max(value, 1e-6));
        }
        return plot.bottom()
            - (value - lo) / span * static_cast<double>(plot.height());
    };
    for (const Bucket &bucket : visible) {
        const double time = static_cast<double>(bucket.startIndex) / domain::kSampleRateHz;
        int x = static_cast<int>((time - t0) / (t1 - t0) * plotWidth);
        x = std::clamp(x, 0, plotWidth - 1);
        Column &column = columns[static_cast<size_t>(x)];
        if (!bucket.minUa.has_value() || !bucket.maxUa.has_value()) {
            column.gap = column.gap || !column.has;
            continue;
        }
        if (!column.has) {
            column.has = true;
            column.min = *bucket.minUa;
            column.max = *bucket.maxUa;
        } else {
            column.min = std::min(column.min, *bucket.minUa);
            column.max = std::max(column.max, *bucket.maxUa);
        }
        if (bucket.midUa().has_value()) {
            column.mid = column.midValid ? (column.mid + *bucket.midUa()) / 2.0
                                         : *bucket.midUa();
            column.midValid = true;
        }
    }

    // -- envelope bands + mid line ------------------------------------------
    QVector<QLineF> bands;
    QVector<QPointF> mids;
    bands.reserve(plotWidth);
    mids.reserve(plotWidth);
    for (int x = 0; x < plotWidth; ++x) {
        const Column &column = columns[static_cast<size_t>(x)];
        if (!column.has) {
            continue;
        }
        const double top = mapValue(column.max);
        const double bottom = mapValue(column.min);
        bands.append(QLineF(plot.left() + x + 0.5, top,
                            plot.left() + x + 0.5, std::max(bottom, top + 1.0)));
        if (column.midValid) {
            mids.append(QPointF(plot.left() + x + 0.5, mapValue(column.mid)));
        }
    }
    painter.setPen(QPen(kEnvelope, 1.0));
    painter.drawLines(bands);
    QVector<QLineF> gaps;
    for (int x = 0; x < plotWidth; ++x) {
        const Column &column = columns[static_cast<size_t>(x)];
        if (column.gap) {
            gaps.append(QLineF(plot.left() + x + 0.5, plot.bottom() - 3,
                               plot.left() + x + 0.5, plot.bottom()));
        }
    }
    painter.setPen(QPen(kGap, 2.0));
    painter.drawLines(gaps);
    if (mids.size() >= 2) {
        painter.setPen(QPen(kMid, 1.2));
        painter.drawPolyline(mids);
    }

    // -- axes ---------------------------------------------------------------
    painter.setPen(label);
    painter.drawText(QRectF(0, 0, plotLeft - 6, 16), Qt::AlignRight,
                     formatCurrentUa(m_logScale ? std::pow(10.0, hi) : hi));
    painter.drawText(QRectF(0, plot.bottom() - 16, plotLeft - 6, 16), Qt::AlignRight,
                     formatCurrentUa(m_logScale ? std::pow(10.0, lo) : lo));
    painter.drawText(QRectF(plot.left(), plot.bottom() + 2, plot.width(), 16),
                     Qt::AlignLeft, formatTimeS(t0));
    painter.drawText(QRectF(plot.left(), plot.bottom() + 2, plot.width(), 16),
                     Qt::AlignRight, formatTimeS(t1));
}

} // namespace egt::ppk2::presentation
