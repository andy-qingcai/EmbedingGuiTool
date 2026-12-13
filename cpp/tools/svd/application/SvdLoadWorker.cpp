#include "tools/svd/application/SvdLoadWorker.h"

#include <QDebug>

#include <exception>

namespace egt::svd {

SvdLoadWorker::SvdLoadWorker(std::unique_ptr<ISvdFileLoader> loader, ParseOptions options)
    : m_loader(std::move(loader)), m_options(options)
{
}

SvdLoadWorker::~SvdLoadWorker() = default;

void SvdLoadWorker::setCompletion(Completion completion)
{
    m_completion = std::move(completion);
}

void SvdLoadWorker::setLatestGeneration(quint64 generation)
{
    m_latestGeneration.store(generation);
}

void SvdLoadWorker::load(quint64 generation, const QString &path)
{
    if (generation != m_latestGeneration.load()) {
        return; // a newer load superseded this queued one
    }

    SvdLoadOutcome outcome;
    outcome.generation = generation;
    outcome.path = path;

    try {
        if (!m_loader) {
            throw SvdFileError(QStringLiteral("SVD 文件读取器不可用"));
        }
        const QByteArray bytes = m_loader->read(path);
        auto device = std::make_shared<Device>(parseSvd(bytes, m_options));
        device->sourcePath = path;
        outcome.device = std::move(device);
        outcome.ok = true;
    } catch (const SvdFileError &error) {
        outcome.error = error.message();
    } catch (const SvdParseError &error) {
        outcome.error = error.message();
    } catch (const std::exception &error) {
        outcome.error = QString::fromUtf8(error.what());
    } catch (...) {
        outcome.error = QStringLiteral("读取或解析 SVD 文件时发生未知错误");
    }

    if (!outcome.ok && outcome.error.isEmpty()) {
        outcome.error = QStringLiteral("读取或解析 SVD 文件失败");
    }

    if (m_completion) {
        try {
            m_completion(std::move(outcome));
        } catch (const std::exception &error) {
            qWarning() << "SVD completion handler failed:" << error.what();
        } catch (...) {
            qWarning() << "SVD completion handler failed";
        }
    }
}

} // namespace egt::svd
