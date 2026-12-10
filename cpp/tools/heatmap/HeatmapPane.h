#pragma once

#include "core/RawSource.h"
#include "tools/heatmap/domain/FrameData.h"
#include "tools/heatmap/domain/FrameSpec.h"

#include <QElapsedTimer>
#include <QList>
#include <QWidget>

class HeatmapWidget;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;
class QSpinBox;
class QThread;
class QTimer;
class Settings;

namespace egt::heatmap {
class HeatmapFileWorker;
class HeatmapSourceWorker;
}

/// Heatmap page: synthetic demo, live fixed-frame source, colormaps and bounded
/// playback. Decoding runs in a worker; the widget only paints decoded cells.
class HeatmapPane : public QWidget {
    Q_OBJECT
public:
    explicit HeatmapPane(egt::IRawSource *source, Settings *settings, QWidget *parent = nullptr);
    ~HeatmapPane() override;

    void startDemo();
    void shutdown();

private slots:
    void start();
    void stop();
    void tick();
    void onPainted(qint64 elapsedMs);
    void refreshSources();
    void openFile();
    void attachSource();
    void detachSource();
    void applySpec();
    void onFrameReady(const egt::heatmap::FrameData &frame);
    void onSourceStatus(quint64 frames, quint64 skippedBytes, quint64 badFrames,
                        int queuedBytes);
    void onFileFinished(bool ok, const QString &message, quint64 frames);
    void onSliderMoved(int index);
    void onFollowToggled(bool follow);
    void togglePlayback();
    void stepBackward();
    void stepForward();
    void playbackTick();

private:
    void renderCurrent();
    void updateSlider();
    void tryAttachDemoSource();
    void detachRuntime();
    void stopFileLoader();
    egt::heatmap::FrameSpec specFromFields(QString *error) const;

    egt::IRawSource *m_source = nullptr;
    Settings *m_settings = nullptr;
    HeatmapWidget *m_grid = nullptr;
    QSpinBox *m_sizeSpin = nullptr;
    QSpinBox *m_fpsSpin = nullptr;
    QPushButton *m_startButton = nullptr;
    QPushButton *m_stopButton = nullptr;
    QComboBox *m_sourceCombo = nullptr;
    QPushButton *m_refreshButton = nullptr;
    QPushButton *m_fileButton = nullptr;
    QPushButton *m_attachButton = nullptr;
    QPushButton *m_detachButton = nullptr;
    QLabel *m_sourceStatus = nullptr;
    QLineEdit *m_headerEdit = nullptr;
    QSpinBox *m_rowsSpin = nullptr;
    QSpinBox *m_colsSpin = nullptr;
    QComboBox *m_formatCombo = nullptr;
    QComboBox *m_endianCombo = nullptr;
    QSpinBox *m_offsetSpin = nullptr;
    QSpinBox *m_frameLengthSpin = nullptr;
    QPushButton *m_applyButton = nullptr;
    QPushButton *m_playButton = nullptr;
    QPushButton *m_prevButton = nullptr;
    QPushButton *m_nextButton = nullptr;
    QSlider *m_slider = nullptr;
    QLabel *m_frameLabel = nullptr;
    QSpinBox *m_playFpsSpin = nullptr;
    QCheckBox *m_followCheck = nullptr;
    QComboBox *m_colormapCombo = nullptr;
    QLabel *m_status = nullptr;
    QTimer *m_timer = nullptr;
    QTimer *m_playTimer = nullptr;
    QThread *m_sourceThread = nullptr;
    egt::heatmap::HeatmapSourceWorker *m_sourceWorker = nullptr;
    QThread *m_fileThread = nullptr;
    egt::heatmap::HeatmapFileWorker *m_fileWorker = nullptr;
    QString m_attachedSession;
    QElapsedTimer m_clock;
    quint64 m_frames = 0;
    qint64 m_paintMs = 0;
    int m_demoRetries = 0;

    egt::heatmap::FrameSpec m_spec;
    QList<egt::heatmap::FrameData> m_frameStore;
    int m_shown = -1;
    bool m_follow = true;
    bool m_playing = false;
    qint64 m_storeBytes = 0;
};
