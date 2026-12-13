#include "tools/fwmerge/application/service.h"

#include "tools/fwmerge/application/format.h"
#include "tools/fwmerge/application/messages.h"
#include "tools/fwmerge/domain/binary.h"
#include "tools/fwmerge/domain/errors.h"
#include "tools/fwmerge/domain/intel_hex.h"

#include <stdexcept>
#include <utility>

namespace egt::fwmerge {
namespace {

QString detailOf(const std::exception &error)
{
    const QString detail = QString::fromUtf8(error.what()).trimmed();
    return detail.isEmpty() ? QStringLiteral("未知错误") : detail;
}

void assignError(QString *error, const QString &message)
{
    if (error != nullptr) {
        *error = message;
    }
}

} // namespace

FwmergeService::FwmergeService(std::shared_ptr<IImageStore> store)
    : m_store(std::move(store))
{
    if (!m_store) {
        throw std::invalid_argument("FwmergeService needs an image store");
    }
}

bool FwmergeService::load(const ImageLoadRequest &request,
                          LoadedImage *out,
                          QString *error)
{
    if (out == nullptr) {
        assignError(error, messages::resultMissing());
        return false;
    }
    const QString path = request.path.trimmed();
    if (path.isEmpty()) {
        assignError(error, messages::pathRequired());
        return false;
    }

    try {
        const QByteArray bytes = m_store->read(path);
        ImageFormat format = request.format;
        if (format == ImageFormat::Auto) {
            format = detectImageFormat(bytes);
        }

        LoadedImage loaded;
        loaded.info.path = path;
        loaded.info.format = format;
        if (format == ImageFormat::IntelHex) {
            const HexParseResult parsed = parseIntelHex(bytes);
            loaded.image = parsed.image;
            loaded.info.recordCount = parsed.records;
        } else {
            loaded.image = loadBinary(bytes, request.baseAddress);
            loaded.info.recordCount = 0;
        }
        loaded.info.byteCount = loaded.image.byteCount();
        loaded.info.chunkCount = loaded.image.chunkCount();
        loaded.info.firstAddress = loaded.image.firstAddress();
        loaded.info.lastAddress = loaded.image.lastAddress();
        *out = std::move(loaded);
        return true;
    } catch (const std::exception &errorObject) {
        assignError(error, messages::loadFailed(path, detailOf(errorObject)));
        return false;
    }
}

bool FwmergeService::merge(const SparseImage &left,
                           const SparseImage &right,
                           MergePolicy policy,
                           MergeResult *out,
                           QString *error)
{
    if (out == nullptr) {
        assignError(error, messages::resultMissing());
        return false;
    }
    try {
        MergeResult result = mergeImages(left, right, policy);
        *out = std::move(result);
        return true;
    } catch (const std::exception &errorObject) {
        assignError(error, messages::mergeFailed(detailOf(errorObject)));
        return false;
    }
}

bool FwmergeService::compare(const SparseImage &left,
                             const SparseImage &right,
                             ImageComparison *out,
                             QString *error)
{
    if (out == nullptr) {
        assignError(error, messages::resultMissing());
        return false;
    }
    try {
        ImageComparison result = compareImages(left, right);
        *out = std::move(result);
        return true;
    } catch (const std::exception &errorObject) {
        assignError(error, messages::compareFailed(detailOf(errorObject)));
        return false;
    }
}

bool FwmergeService::exportImage(const SparseImage &image,
                                 const ExportRequest &request,
                                 ExportResult *out,
                                 QString *error)
{
    if (out == nullptr) {
        assignError(error, messages::resultMissing());
        return false;
    }
    const QString path = request.path.trimmed();
    if (path.isEmpty()) {
        assignError(error, messages::exportPathRequired());
        return false;
    }
    if (request.format == ImageFormat::Auto) {
        assignError(error, messages::exportFormatRequired());
        return false;
    }
    if (image.isEmpty()) {
        assignError(error, messages::imageEmpty());
        return false;
    }

    try {
        const QByteArray bytes = request.format == ImageFormat::IntelHex
            ? toIntelHex(image)
            : toBinary(image, request.binary);
        m_store->write(path, bytes);
        ExportResult result;
        result.path = path;
        result.format = request.format;
        result.bytesWritten = bytes.size();
        *out = std::move(result);
        return true;
    } catch (const std::exception &errorObject) {
        assignError(error, messages::exportFailed(path, detailOf(errorObject)));
        return false;
    }
}

} // namespace egt::fwmerge
