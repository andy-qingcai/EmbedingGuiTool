#include "core/SeriesBuffer.h"
#include "tools/plot/PlotChart.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <cstdio>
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
    std::vector<double> paintTimes;
    for (int i = 0; i < 10; ++i) {
        frame.fill(Qt::transparent);
        QPainter painter(&frame);
        timer.restart();
        chart.render(&painter);
        painter.end();
        paintTimes.push_back(timer.nsecsElapsed() / 1.0e6);
    }

    std::printf("EGT-CPP benchmark\n");
    std::printf("append 1,000,000 points: %.2f ms\n", appendMs);
    std::printf("fold 1,000,000 points -> %d buckets: median %.2f ms, p95 %.2f ms\n",
                kBuckets, percentile(foldTimes, 0.5), percentile(foldTimes, 0.95));
    std::printf("paint 8 x 200,000 points @1400x700: median %.2f ms, p95 %.2f ms\n",
                percentile(paintTimes, 0.5), percentile(paintTimes, 0.95));
    return 0;
}
