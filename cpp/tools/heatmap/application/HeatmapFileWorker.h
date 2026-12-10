#pragma once

#include "tools/heatmap/domain/FrameData.h"
#include "tools/heatmap/domain/FrameSpec.h"

#include <QObject>
#include <QString>

namespace egt::heatmap {

/// Decodes fixed frames from a file off the GUI thread. Files are bounded to
/// 64 MiB and at most 5000 frames so the playback store stays bounded.
class HeatmapFileWorker : public QObject {
    Q_OBJECT
public:
    explicit HeatmapFileWorker(QObject *parent = nullptr);

public slots:
    void load(const QString &path, const egt::heatmap::FrameSpec &spec);

signals:
    void framesReady(const QList<egt::heatmap::FrameData> &frames);
    void finished(bool ok, const QString &message, quint64 frames);

private:
    void flushBatch(QList<FrameData> *batch, int *count);
};

} // namespace egt::heatmap
