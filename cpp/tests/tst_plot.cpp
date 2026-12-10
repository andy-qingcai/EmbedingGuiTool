#include "core/SeriesBuffer.h"
#include "tools/plot/PlotChart.h"

#include <QApplication>
#include <QImage>
#include <QPixmap>
#include <QtTest>

#include <cmath>
#include <vector>

class TestPlot : public QObject {
    Q_OBJECT
private slots:
    void resetViewShowsEveryRetainedRegion();
};

namespace {
bool isSeriesBlue(const QColor &color)
{
    return color.blue() > 150 && color.blue() > color.red() + 40
        && color.blue() > color.green() + 20;
}
}

void TestPlot::resetViewShowsEveryRetainedRegion()
{
    PlotChart chart;
    chart.resize(900, 400);
    chart.setSeriesCount(1);
    SeriesBuffer *series = chart.series(0);
    QVERIFY(series != nullptr);

    // More points than the raw ring holds: the oldest ones are summarized into
    // history blocks. The old implementation dropped them, so a zoomed-out view
    // showed a hole on the left instead of data.
    constexpr int kCount = 1100000;
    std::vector<PlotPoint> points(static_cast<size_t>(kCount));
    for (int i = 0; i < kCount; ++i) {
        const double x = static_cast<double>(i) / 10.0;
        points[static_cast<size_t>(i)] = {x, std::sin(x / 40.0)};
    }
    series->append(points.data(), static_cast<qsizetype>(points.size()));
    QVERIFY(series->summarizedPoints() > 0);

    chart.resetView();
    const QRectF view = chart.xRange();
    QVERIFY(view.left() <= 0.001);
    QVERIFY(view.right() >= 109999.0);

    const QImage image = chart.grab().toImage();
    QVERIFY(!image.isNull());
    // Sample vertical strips across the plot. Every strip must carry at least
    // one blue series pixel, including the far-left one backed only by history.
    const int left = 40;
    const int plotWidth = chart.width() - 48;
    const int top = 12;
    const int bottom = chart.height() - 22;
    int stripsWithData = 0;
    for (int strip = 0; strip < 10; ++strip) {
        const int x0 = left + plotWidth * strip / 10;
        const int x1 = left + plotWidth * (strip + 1) / 10;
        bool found = false;
        for (int x = x0; x < x1 && !found; ++x) {
            for (int y = top; y < bottom; ++y) {
                if (isSeriesBlue(image.pixelColor(x, y))) {
                    found = true;
                    break;
                }
            }
        }
        stripsWithData += found ? 1 : 0;
    }
    QCOMPARE(stripsWithData, 10);
}

QTEST_MAIN(TestPlot)
#include "tst_plot.moc"
