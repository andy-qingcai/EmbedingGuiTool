#include "core/SeriesBuffer.h"
#include "tools/plot/PlotChart.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

namespace {
double percentile(std::vector<double> values, double p)
{
    if (values.empty()) {
        return 0;
    }
    std::sort(values.begin(), values.end());
    const size_t index = static_cast<size_t>(p * (values.size() - 1));
    return values[index];
}
} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    constexpr int kPoints = 1000000;
    constexpr int kBuckets = 1200;
    constexpr int kRetainedPoints = 1200000;

    SeriesBuffer buffer(kPoints);
    std::vector<PlotPoint> points;
    points.resize(kPoints);
    for (int i = 0; i < kPoints; ++i) {
        const double x = static_cast<double>(i) / 1000.0;
        points[static_cast<size_t>(i)] = {x, std::sin(0.7 * x) + 0.05 * std::sin(3.1 * x)};
    }

    QElapsedTimer timer;
    timer.start();
    buffer.append(points.data(), kPoints);
    const double appendMs = timer.nsecsElapsed() / 1.0e6;

    std::vector<double> foldTimes;
    for (int i = 0; i < 20; ++i) {
        timer.restart();
        const auto folded = buffer.minMaxBuckets(0, 1000, kBuckets);
        foldTimes.push_back(timer.nsecsElapsed() / 1.0e6);
        if (folded.size() != static_cast<size_t>(kBuckets)) {
            std::fprintf(stderr, "bad bucket count\n");
            return 1;
        }
    }

    // Retention: more points than the raw ring holds. The oldest points stay
    // visible as summarized history instead of being dropped.
    SeriesBuffer retained(1000000);
    std::vector<PlotPoint> retainedPoints(kRetainedPoints);
    for (int i = 0; i < kRetainedPoints; ++i) {
        const double x = static_cast<double>(i) / 1000.0;
        retainedPoints[static_cast<size_t>(i)] = {x, std::sin(0.4 * x)};
    }
    retained.append(retainedPoints.data(), kRetainedPoints);
    std::vector<double> retainTimes;
    int retainedBuckets = 0;
    for (int i = 0; i < 20; ++i) {
        timer.restart();
        const auto folded = retained.minMaxBuckets(0, 1200, kBuckets);
        retainTimes.push_back(timer.nsecsElapsed() / 1.0e6);
        retainedBuckets = 0;
        for (const PlotBucket &bucket : folded) {
            retainedBuckets += bucket.has ? 1 : 0;
        }
    }
    if (retained.summarizedPoints() == 0 || retainedBuckets < kBuckets / 2) {
        std::fprintf(stderr, "retention lost the old range\n");
        return 1;
    }

    std::vector<double> paintTimes;
    {
        PlotChart chart;
        chart.resize(1400, 700);
        chart.setSeriesCount(8);
        constexpr int kSeriesPoints = 200000;
        std::vector<PlotPoint> seriesPoints(kSeriesPoints);
        for (int s = 0; s < 8; ++s) {
            for (int i = 0; i < kSeriesPoints; ++i) {
                const double x = static_cast<double>(i) / 1000.0;
                seriesPoints[static_cast<size_t>(i)] = {
                    x, std::sin(0.5 * x + s) + 0.1 * std::sin(4.0 * x + s)};
            }
            chart.series(s)->append(seriesPoints.data(), kSeriesPoints);
        }
        chart.resetView();
        QImage frame(1400, 700, QImage::Format_ARGB32_Premultiplied);
        for (int i = 0; i < 10; ++i) {
            frame.fill(Qt::transparent);
            QPainter painter(&frame);
            timer.restart();
            chart.render(&painter);
            painter.end();
            paintTimes.push_back(timer.nsecsElapsed() / 1.0e6);
        }
    }

    // Narrow viewport over eight full rings: 0.1% of the x range. Only the
    // visible slice of each ring is folded, so the cost tracks the viewport
    // (1200 buckets) instead of the 8,000,000 stored points.
    constexpr int kNarrowSeries = 8;
    constexpr int kNarrowPoints = 1000000;
    constexpr double kFullSpan = 1000.0;
    std::vector<std::unique_ptr<SeriesBuffer>> narrowSeries;
    narrowSeries.reserve(kNarrowSeries);
    std::vector<PlotPoint> narrowPoints(kNarrowPoints);
    for (int s = 0; s < kNarrowSeries; ++s) {
        for (int i = 0; i < kNarrowPoints; ++i) {
            const double x = static_cast<double>(i) / 1000.0;
            narrowPoints[static_cast<size_t>(i)] = {
                x, std::sin(0.5 * x + s) + 0.1 * std::sin(4.0 * x + s)};
        }
        auto buffer = std::make_unique<SeriesBuffer>(kNarrowPoints);
        buffer->append(narrowPoints.data(), kNarrowPoints);
        narrowSeries.push_back(std::move(buffer));
    }
    const double narrowWidth = kFullSpan * 0.001;
    const double narrowCentre = kFullSpan / 2.0;
    std::vector<double> narrowTimes;
    int narrowBuckets = 0;
    for (int i = 0; i < 50; ++i) {
        timer.restart();
        int nonEmpty = 0;
        for (const std::unique_ptr<SeriesBuffer> &buffer : narrowSeries) {
            const auto folded = buffer->minMaxBuckets(
                narrowCentre - narrowWidth / 2.0, narrowCentre + narrowWidth / 2.0,
                kBuckets);
            for (const PlotBucket &bucket : folded) {
                nonEmpty += bucket.has ? 1 : 0;
            }
        }
        narrowTimes.push_back(timer.nsecsElapsed() / 1.0e6);
        narrowBuckets = nonEmpty;
    }
    if (narrowBuckets < kBuckets / 2) {
        std::fprintf(stderr, "narrow fold lost the visible points\n");
        return 1;
    }

    std::printf("EGT-CPP benchmark\n");
    std::printf("append 1,000,000 points: %.2f ms\n", appendMs);
    std::printf("fold 1,000,000 points -> %d buckets: median %.2f ms, p95 %.2f ms\n",
                kBuckets, percentile(foldTimes, 0.5), percentile(foldTimes, 0.95));
    std::printf("paint 8 x 200,000 points @1400x700: median %.2f ms, p95 %.2f ms\n",
                percentile(paintTimes, 0.5), percentile(paintTimes, 0.95));
    std::printf("retain 1,200,000 points -> 1,000,000 raw + %llu summarized; "
                "fold full range into %d non-empty buckets: median %.2f ms, p95 %.2f ms\n",
                static_cast<unsigned long long>(retained.summarizedPoints()), retainedBuckets,
                percentile(retainTimes, 0.5), percentile(retainTimes, 0.95));
    std::printf("narrow 8 x 1,000,000 points, 0.1%% of x range -> %d buckets "
                "(%d non-empty): median %.3f ms, p95 %.3f ms\n",
                kBuckets, narrowBuckets, percentile(narrowTimes, 0.5),
                percentile(narrowTimes, 0.95));
    return 0;
}
