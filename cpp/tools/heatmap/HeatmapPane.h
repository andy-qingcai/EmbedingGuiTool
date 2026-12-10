#pragma once

#include <QElapsedTimer>
#include <QWidget>

class HeatmapWidget;
class QLabel;
class QPushButton;
class QSpinBox;
class QTimer;

class HeatmapPane : public QWidget {
    Q_OBJECT
public:
    explicit HeatmapPane(QWidget *parent = nullptr);
    void startDemo();
    void shutdown();

private slots:
    void start();
    void stop();
    void tick();
    void onPainted(qint64 elapsedMs);

private:
    HeatmapWidget *m_grid = nullptr;
    QSpinBox *m_sizeSpin = nullptr;
    QSpinBox *m_fpsSpin = nullptr;
    QPushButton *m_startButton = nullptr;
    QPushButton *m_stopButton = nullptr;
    QLabel *m_status = nullptr;
    QTimer *m_timer = nullptr;
    QElapsedTimer m_clock;
    quint64 m_frames = 0;
    qint64 m_paintMs = 0;
};
