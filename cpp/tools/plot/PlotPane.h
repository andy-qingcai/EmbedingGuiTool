#pragma once

#include <QElapsedTimer>
#include <QWidget>

class PlotChart;
class QLabel;
class QPushButton;
class QSpinBox;
class QTimer;

class PlotPane : public QWidget {
    Q_OBJECT
public:
    explicit PlotPane(QWidget *parent = nullptr);
    void startDemo();
    void shutdown();

private slots:
    void start();
    void stop();
    void clear();
    void tick();
    void benchmark();
    void onPainted(qint64 elapsedMs, int buckets);

private:
    PlotChart *m_chart = nullptr;
    QSpinBox *m_rateSpin = nullptr;
    QSpinBox *m_seriesSpin = nullptr;
    QPushButton *m_startButton = nullptr;
    QPushButton *m_stopButton = nullptr;
    QLabel *m_status = nullptr;
    QTimer *m_timer = nullptr;
    QElapsedTimer m_clock;
    qint64 m_lastTickMs = 0;
    quint64 m_samplesGenerated = 0;
    qint64 m_paintMs = 0;
    int m_buckets = 0;
};
