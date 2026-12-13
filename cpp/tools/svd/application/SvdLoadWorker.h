#pragma once

#include "tools/svd/application/Dtos.h"
#include "tools/svd/application/Ports.h"
#include "tools/svd/domain/Parser.h"

#include <QObject>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>

namespace egt::svd {

/// The object that lives on the `svd-worker` thread: reads the file through the
/// injected loader and parses it. One load at a time; a newer generation makes
/// a queued older load a no-op.
class SvdLoadWorker final : public QObject {
    Q_OBJECT
public:
    using Completion = std::function<void(SvdLoadOutcome)>;

    explicit SvdLoadWorker(std::unique_ptr<ISvdFileLoader> loader,
                           ParseOptions options = {});
    ~SvdLoadWorker() override;

    void setCompletion(Completion completion);
    void setLatestGeneration(quint64 generation);

public slots:
    void load(quint64 generation, const QString &path);

private:
    std::unique_ptr<ISvdFileLoader> m_loader;
    ParseOptions m_options;
    Completion m_completion;
    std::atomic<quint64> m_latestGeneration{0};
};

} // namespace egt::svd
