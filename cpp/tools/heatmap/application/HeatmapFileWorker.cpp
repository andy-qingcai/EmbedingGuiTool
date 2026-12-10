#include "tools/heatmap/application/HeatmapFileWorker.h"

#include "tools/heatmap/domain/MatrixFrameDecoder.h"

#include <QFile>
#include <QFileInfo>
#include <QMetaType>

namespace egt::heatmap {
namespace {
constexpr qint64 kMaxFileBytes = 64LL * 1024 * 1024;
constexpr int kChunkBytes = 64 * 1024;
constexpr int kMaxFrames = 5000;
constexpr int kBatchFrames = 200;
}

HeatmapFileWorker::HeatmapFileWorker(QObject *parent) : QObject(parent) {}

void HeatmapFileWorker::load(const QString &path, const FrameSpec &spec)
{
    qRegisterMetaType<QList<egt::heatmap::FrameData>>("QList<egt::heatmap::FrameData>");
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        emit finished(false, QStringLiteral("文件不存在：%1").arg(path), 0);
        return;
    }
    if (info.size() > kMaxFileBytes) {
        emit finished(false, QStringLiteral("文件超过 64 MiB"), 0);
        return;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        emit finished(false, QStringLiteral("无法打开文件：%1").arg(file.errorString()), 0);
        return;
    }
    MatrixFrameDecoder decoder(spec);
    QList<FrameData> batch;
    int frames = 0;
    while (!file.atEnd() && frames < kMaxFrames) {
        const QByteArray chunk = file.read(kChunkBytes);
        const QList<FrameData> decoded = decoder.feed(chunk, 0);
        for (const FrameData &frame : decoded) {
            if (frames >= kMaxFrames) {
                break;
            }
            batch.append(frame);
            ++frames;
            if (batch.size() >= kBatchFrames) {
                flushBatch(&batch, &frames);
            }
        }
    }
    if (!batch.isEmpty()) {
        emit framesReady(batch);
    }
    QString message = QStringLiteral("已载入 %1 帧").arg(frames);
    bool ok = true;
    if (frames >= kMaxFrames) {
        message += QStringLiteral("（达到上限，后续未载入）");
        ok = false;
    }
    emit finished(ok, message, static_cast<quint64>(frames));
}

void HeatmapFileWorker::flushBatch(QList<FrameData> *batch, int *count)
{
    Q_UNUSED(count);
    if (!batch->isEmpty()) {
        emit framesReady(*batch);
        batch->clear();
    }
}

} // namespace egt::heatmap
