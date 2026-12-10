#include "tools/ppk2/presentation/chart.h"

#include "tools/ppk2/domain/model.h"

#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QTimer>
#include <QWheelEvent>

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
    setFocusPolicy(Qt::StrongFocus);
    qRegisterMetaType<RangeStats>("egt::ppk2::presentation::RangeStats");
    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setTimerType(Qt::PreciseTimer);
    m_refreshTimer->setInterval(16);
    connect(m_refreshTimer, &QTimer::timeout, this, [this]() {
        if (isVisible()) {
            update();
        }
    });
}

void PowerChart::setEnvelope(EnvelopeBuffer *envelope)
{
    if (m_envelope != envelope) {
        m_hasSelection = false;
        m_selectionStats = {};
        m_manualView = false;
        m_followLatest = true;
    }
    m_envelope = envelope;
    update();
}

void PowerChart::setWindowSeconds(std::optional<double> seconds)
{
    if (seconds.has_value() && *seconds <= 0.0) {
        throw std::invalid_argument("window must be positive or nullopt");
    }
    m_windowSeconds = seconds;
    m_manualView = false;
    m_followLatest = true;
    update();
}

void PowerChart::setLogScale(bool enabled)
{
    m_logScale = enabled;
    update();
}

void PowerChart::setRefreshIntervalMs(int intervalMs)
{
    m_refreshTimer->setInterval(std::max(8, intervalMs));
}

int PowerChart::refreshIntervalMs() const
{
    return m_refreshTimer->interval();
}

void PowerChart::refresh()
{
    update();
}

void PowerChart::clear()
{
    m_envelope = nullptr;
    m_manualView = false;
    m_followLatest = true;
    if (m_hasSelection) {
        m_hasSelection = false;
        emit selectionCleared();
    }
    update();
}

bool PowerChart::hasData() const
{
    return m_envelope != nullptr && m_envelope->size() > 0;
}

QRect PowerChart::plotRect() const
{
    const int plotWidth = std::max(1, width() - kMarginLeft - kMarginRight);
    const int plotHeight = std::max(1, height() - kMarginTop - kMarginBottom);
    return QRect(kMarginLeft, kMarginTop, plotWidth, plotHeight);
}

bool PowerChart::dataRange(qint64 *first, qint64 *end) const
{
    if (m_envelope == nullptr) {
        return false;
    }
    const std::optional<qint64> start = m_envelope->firstIndex();
    const qint64 last = m_envelope->latestIndex() + 1;
    if (!start.has_value() || last <= *start) {
        return false;
    }
    *first = *start;
    *end = last;
    return true;
}

bool PowerChart::visibleTimeRange(double *t0, double *t1) const
{
    qint64 first = 0;
    qint64 end = 0;
    if (!dataRange(&first, &end)) {
        return false;
    }
    const double dataStart = static_cast<double>(first) / domain::kSampleRateHz;
    const double dataEnd = static_cast<double>(end) / domain::kSampleRateHz;
    double start = 0.0;
    double stop = 0.0;
    if (m_manualView) {
        start = std::max(0.0, m_viewStartS);
        stop = std::max(start + 1e-6, m_viewEndS);
        if (stop > dataEnd) {
            start -= stop - dataEnd;
            stop = dataEnd;
            start = std::max(0.0, start);
        }
        if (stop <= start) {
            stop = std::min(dataEnd, start + 1e-6);
        }
    } else {
        double window = m_windowSeconds.value_or(dataEnd - dataStart);
        window = std::clamp(window, 1e-6, std::max(1e-6, dataEnd - dataStart));
        stop = dataEnd;
        start = std::max(dataStart, dataEnd - window);
    }
    if (!(stop > start)) {
        return false;
    }
    *t0 = start;
    *t1 = stop;
    return true;
}

double PowerChart::timeAtX(double x) const
{
    double t0 = 0.0;
    double t1 = 1.0;
    if (!visibleTimeRange(&t0, &t1)) {
        return 0.0;
    }
    const QRect plot = plotRect();
    const double ratio = std::clamp((x - plot.left()) / std::max(1, plot.width()), 0.0, 1.0);
    return t0 + ratio * (t1 - t0);
}

double PowerChart::xAtTime(double time) const
{
    double t0 = 0.0;
    double t1 = 1.0;
    if (!visibleTimeRange(&t0, &t1)) {
        return plotRect().left();
    }
    const QRect plot = plotRect();
    return plot.left() + (time - t0) / std::max(1e-9, t1 - t0) * plot.width();
}

void PowerChart::followLatest()
{
    m_manualView = false;
    m_followLatest = true;
    update();
}

void PowerChart::setManualRange(double startS, double endS)
{
    qint64 first = 0;
    qint64 end = 0;
    if (!dataRange(&first, &end)) {
        return;
    }
    const double dataStart = static_cast<double>(first) / domain::kSampleRateHz;
    const double dataEnd = static_cast<double>(end) / domain::kSampleRateHz;
    startS = std::max({0.0, dataStart, startS});
    endS = std::max(startS + 1e-6, endS);
    if (endS > dataEnd) {
        startS -= endS - dataEnd;
        endS = dataEnd;
        startS = std::max({0.0, dataStart, startS});
    }
    if (endS - startS < 1e-6) {
        return;
    }
    m_manualView = true;
    m_followLatest = false;
    m_viewStartS = startS;
    m_viewEndS = endS;
    update();
}

void PowerChart::clearSelection()
{
    if (!m_hasSelection) {
        return;
    }
    m_hasSelection = false;
    m_selectionStats = {};
    emit selectionCleared();
    update();
}

void PowerChart::finishSelection()
{
    if (m_envelope == nullptr) {
        clearSelection();
        return;
    }
    const double x1 = std::min(m_selectStartX, m_selectEndX);
    const double x2 = std::max(m_selectStartX, m_selectEndX);
    if (x2 - x1 < 2.0) {
        clearSelection();
        return;
    }
    const double a = timeAtX(x1);
    const double b = timeAtX(x2);
    qint64 startIndex = static_cast<qint64>(std::llround(a * domain::kSampleRateHz));
    qint64 endIndex = static_cast<qint64>(std::llround(b * domain::kSampleRateHz));
    if (endIndex <= startIndex) {
        endIndex = startIndex + 1;
    }
    m_selectionStartS = a;
    m_selectionEndS = b;
    m_selectionStats = m_envelope->rangeStats(startIndex, endIndex);
    m_hasSelection = true;
    emit selectionChanged(m_selectionStats, m_selectionStartS, m_selectionEndS);
    update();
}

void PowerChart::showEvent(QShowEvent *event)
{
    m_refreshTimer->start();
    QWidget::showEvent(event);
}

void PowerChart::hideEvent(QHideEvent *event)
{
    m_refreshTimer->stop();
    QWidget::hideEvent(event);
}

void PowerChart::enterEvent(QEnterEvent *event)
{
    m_mouseInside = plotRect().contains(event->position().toPoint());
    setCursor(m_mouseInside ? Qt::CrossCursor : Qt::ArrowCursor);
    update();
    QWidget::enterEvent(event);
}

void PowerChart::leaveEvent(QEvent *event)
{
    m_mouseInside = false;
    setCursor(Qt::ArrowCursor);
    update();
    QWidget::leaveEvent(event);
}

void PowerChart::wheelEvent(QWheelEvent *event)
{
    double t0 = 0.0;
    double t1 = 1.0;
    if (!visibleTimeRange(&t0, &t1)) {
        event->accept();
        return;
    }
    const int horizontal = event->angleDelta().x();
    const int vertical = event->angleDelta().y();
    const int delta = horizontal != 0 ? horizontal : vertical;
    if (delta == 0) {
        event->accept();
        return;
    }
    // Left/up swipe zooms out; right/down zooms in.
    const double factor = delta > 0 ? 0.8 : 1.25;
    const QRect plot = plotRect();
    const double mouseX = std::clamp(event->position().x(), static_cast<double>(plot.left()),
                                     static_cast<double>(plot.right()));
    const double ratio = (mouseX - plot.left()) / std::max(1, plot.width());
    const double anchor = t0 + ratio * (t1 - t0);
    const double span = std::max(1e-6, (t1 - t0) * factor);
    setManualRange(anchor - ratio * span, anchor + (1.0 - ratio) * span);
    event->accept();
}

void PowerChart::mousePressEvent(QMouseEvent *event)
{
    const QRect plot = plotRect();
    if (event->button() != Qt::LeftButton || !plot.contains(event->position().toPoint())) {
        QWidget::mousePressEvent(event);
        return;
    }
    if (event->modifiers() & Qt::ShiftModifier) {
        m_selecting = true;
        m_selectStartX = std::clamp(event->position().x(), static_cast<double>(plot.left()),
                                    static_cast<double>(plot.right()));
        m_selectEndX = m_selectStartX;
        update();
        event->accept();
        return;
    }
    double t0 = 0.0;
    double t1 = 1.0;
    if (!visibleTimeRange(&t0, &t1)) {
        return;
    }
    m_panning = true;
    m_followLatest = false;
    m_manualView = true;
    m_viewStartS = t0;
    m_viewEndS = t1;
    m_panStart = event->position();
    m_panStartS = t0;
    m_panEndS = t1;
    setCursor(Qt::ClosedHandCursor);
    event->accept();
}

void PowerChart::mouseMoveEvent(QMouseEvent *event)
{
    const QRect plot = plotRect();
    m_mousePos = event->position();
    m_mouseInside = plot.contains(m_mousePos.toPoint());
    if (m_selecting) {
        m_selectEndX = std::clamp(event->position().x(), static_cast<double>(plot.left()),
                                  static_cast<double>(plot.right()));
    }
    update();
    if (!m_panning) {
        if (!m_selecting) {
            setCursor(m_mouseInside ? Qt::CrossCursor : Qt::ArrowCursor);
        }
        return;
    }
    const double span = m_panEndS - m_panStartS;
    const double shift = (m_panStart.x() - event->position().x())
        / std::max(1, plot.width()) * span;
    setManualRange(m_panStartS + shift, m_panEndS + shift);
}

void PowerChart::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        if (m_selecting) {
            m_selecting = false;
            finishSelection();
        }
        m_panning = false;
        setCursor(m_mouseInside ? Qt::CrossCursor : Qt::ArrowCursor);
    }
}

void PowerChart::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (plotRect().contains(event->position().toPoint())) {
        clearSelection();
        followLatest();
    }
}

void PowerChart::drawSelection(QPainter &painter, const QRect &plot, double t0, double t1)
{
    if (!m_hasSelection) {
        return;
    }
    const double a = std::max(m_selectionStartS, t0);
    const double b = std::min(m_selectionEndS, t1);
    if (b <= a) {
        return;
    }
    const double x1 = plot.left() + (a - t0) / (t1 - t0) * plot.width();
    const double x2 = plot.left() + (b - t0) / (t1 - t0) * plot.width();
    const QRectF selection(x1, plot.top(), std::max(1.0, x2 - x1), plot.height());
    painter.fillRect(selection, QColor(9, 105, 218, 55));
    QPen pen(QColor(9, 105, 218, 220));
    pen.setStyle(Qt::DashLine);
    painter.setPen(pen);
    painter.drawLine(QPointF(x1, plot.top()), QPointF(x1, plot.bottom()));
    painter.drawLine(QPointF(x2, plot.top()), QPointF(x2, plot.bottom()));
    painter.setPen(QColor(9, 105, 218, 255));
    painter.drawText(QRectF(std::max<double>(plot.left(), x1), plot.top() + 2,
                            std::max(1.0, x2 - x1), 16),
                     Qt::AlignLeft | Qt::AlignVCenter,
                     QStringLiteral("选区 %1–%2").arg(formatTimeS(m_selectionStartS),
                                                         formatTimeS(m_selectionEndS)));
}

void PowerChart::drawHover(QPainter &painter, const QRect &plot, bool dark, double t0, double t1)
{
    if (!m_mouseInside || !plot.contains(m_mousePos.toPoint()) || m_envelope == nullptr) {
        return;
    }
    const double mouseX = m_mousePos.x();
    const double mouseY = m_mousePos.y();
    const double time = t0 + (mouseX - plot.left()) / plot.width() * (t1 - t0);
    const qint64 index = static_cast<qint64>(std::llround(time * domain::kSampleRateHz));
    const std::optional<Bucket> bucket = m_envelope->bucketAt(index);
    const QColor textColor = dark ? QColor("#c9d1d9") : QColor("#24292f");
    QPen crosshair(dark ? QColor("#6e7681") : QColor("#8c959f"));
    crosshair.setStyle(Qt::DashLine);
    painter.setPen(crosshair);
    painter.drawLine(QPointF(mouseX, plot.top()), QPointF(mouseX, plot.bottom()));
    painter.drawLine(QPointF(plot.left(), mouseY), QPointF(plot.right(), mouseY));

    struct Line {
        QString text;
        QColor color;
    };
    QVector<Line> lines;
    lines.append({QStringLiteral("t = %1").arg(formatTimeS(time)), textColor});
    if (bucket.has_value() && bucket->midUa().has_value()) {
        lines.append({QStringLiteral("I = %1").arg(formatCurrentUa(*bucket->midUa())),
                      QColor(9, 105, 218, 235)});
        lines.append({QStringLiteral("范围 %1 … %2")
                          .arg(formatCurrentUa(*bucket->minUa),
                               formatCurrentUa(*bucket->maxUa)),
                      textColor});
    } else {
        lines.append({QStringLiteral("I = —"), textColor});
    }
    const QFontMetrics metrics(painter.font());
    int textWidth = 0;
    for (const Line &line : lines) {
        textWidth = std::max(textWidth, metrics.horizontalAdvance(line.text));
    }
    const int lineHeight = metrics.lineSpacing();
    const int boxWidth = textWidth + 16;
    const int boxHeight = lines.size() * lineHeight + 12;
    int boxLeft = static_cast<int>(mouseX) + 14;
    if (boxLeft + boxWidth > width() - 4) {
        boxLeft = static_cast<int>(mouseX) - boxWidth - 14;
    }
    boxLeft = std::clamp(boxLeft, 4, std::max(4, width() - boxWidth - 4));
    int boxTop = static_cast<int>(mouseY) + 14;
    if (boxTop + boxHeight > height() - 4) {
        boxTop = static_cast<int>(mouseY) - boxHeight - 14;
    }
    boxTop = std::clamp(boxTop, 4, std::max(4, height() - boxHeight - 4));
    const QRect box(boxLeft, boxTop, boxWidth, boxHeight);
    painter.setPen(dark ? QColor("#30363d") : QColor("#d0d7de"));
    painter.setBrush(dark ? QColor(13, 17, 23, 238) : QColor(255, 255, 255, 245));
    painter.drawRoundedRect(box, 4, 4);
    int baseline = box.top() + 6 + metrics.ascent();
    for (const Line &line : lines) {
        painter.setPen(line.color);
        painter.drawText(box.left() + 8, baseline, line.text);
        baseline += lineHeight;
    }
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
    const QRect plot = plotRect();

    double t0 = 0.0;
    double t1 = 1.0;
    qint64 first = 0;
    qint64 dataEnd = 0;
    if (!m_envelope || !dataRange(&first, &dataEnd) || !visibleTimeRange(&t0, &t1)) {
        painter.setPen(placeholder);
        painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("开始测量后显示电流曲线"));
        return;
    }
    const qint64 startIndex = static_cast<qint64>(std::floor(t0 * domain::kSampleRateHz));
    const qint64 endIndex = static_cast<qint64>(std::ceil(t1 * domain::kSampleRateHz)) + 1;
    const QVector<Bucket> visible = m_envelope->window(startIndex, endIndex);
    if (visible.isEmpty()) {
        painter.setPen(placeholder);
        painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("该区间没有数据"));
        return;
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
        painter.drawText(plot, Qt::AlignCenter, QStringLiteral("没有有效样本"));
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

    painter.setPen(border);
    painter.drawRect(plot);
    painter.setPen(grid);
    for (int i = 1; i < 5; ++i) {
        const int x = plot.left() + plot.width() * i / 5;
        painter.drawLine(x, plot.top(), x, plot.bottom());
        const int y = plot.top() + plot.height() * i / 5;
        painter.drawLine(plot.left(), y, plot.right(), y);
    }

    struct Column {
        bool has = false;
        double min = 0.0;
        double max = 0.0;
        double mid = 0.0;
        bool midValid = false;
        bool gap = false;
    };
    std::vector<Column> columns(static_cast<size_t>(plot.width()));
    auto mapValue = [&](double value) {
        if (m_logScale) {
            value = std::log10(std::max(value, 1e-6));
        }
        return plot.bottom() - (value - lo) / span * static_cast<double>(plot.height());
    };
    for (const Bucket &bucket : visible) {
        const double time = static_cast<double>(bucket.startIndex) / domain::kSampleRateHz;
        int x = static_cast<int>((time - t0) / (t1 - t0) * plot.width());
        x = std::clamp(x, 0, plot.width() - 1);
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

    QVector<QLineF> bands;
    QVector<QPointF> mids;
    bands.reserve(plot.width());
    mids.reserve(plot.width());
    for (int x = 0; x < plot.width(); ++x) {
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
    for (int x = 0; x < plot.width(); ++x) {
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

    drawSelection(painter, plot, t0, t1);

    painter.setPen(label);
    painter.drawText(QRectF(0, 0, kMarginLeft - 6, 16), Qt::AlignRight,
                     formatCurrentUa(m_logScale ? std::pow(10.0, hi) : hi));
    painter.drawText(QRectF(0, plot.bottom() - 16, kMarginLeft - 6, 16), Qt::AlignRight,
                     formatCurrentUa(m_logScale ? std::pow(10.0, lo) : lo));
    painter.drawText(QRectF(plot.left(), plot.bottom() + 2, plot.width(), 16),
                     Qt::AlignLeft, formatTimeS(t0));
    painter.drawText(QRectF(plot.left(), plot.bottom() + 2, plot.width(), 16),
                     Qt::AlignRight, formatTimeS(t1));
    drawHover(painter, plot, dark, t0, t1);
}

} // namespace egt::ppk2::presentation
