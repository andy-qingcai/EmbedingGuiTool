#pragma once

#include "tools/fwmerge/application/dtos.h"
#include "tools/fwmerge/domain/image.h"

#include <QString>

namespace egt::fwmerge {

/// The only application-layer facade the fwmerge display may talk to.
///
/// Threading contract
/// ------------------
/// * Every method is synchronous and runs on the caller's thread. Files are
///   capped at kMaxSourceFileBytes and images at kMaxImageBytes, so a call is
///   bounded; the pane shows a busy status around it. There is no worker
///   thread, no queue and no listener: the tool has no live source.
/// * Requests validate their arguments first and return false with a Chinese
///   `error` instead of throwing. Domain failures are caught and prefixed with
///   the operation and path.
/// * The service holds no images; the pane owns the loaded slots. All methods
///   are safe to call repeatedly and the service has no shutdown state.
class IFwmergeApi {
public:
    virtual ~IFwmergeApi() = default;

    /// Read, sniff and parse one image. `out` is replaced only on success.
    virtual bool load(const ImageLoadRequest &request,
                      LoadedImage *out,
                      QString *error = nullptr) = 0;

    /// Merge right into left according to `policy`. `out` is replaced only on
    /// success (RejectOnConflict fails with a Chinese conflict message).
    virtual bool merge(const SparseImage &left,
                       const SparseImage &right,
                       MergePolicy policy,
                       MergeResult *out,
                       QString *error = nullptr) = 0;

    /// Compare left against right. `out` is replaced only on success.
    virtual bool compare(const SparseImage &left,
                         const SparseImage &right,
                         ImageComparison *out,
                         QString *error = nullptr) = 0;

    /// Serialise and write one image as HEX or BIN. Auto is refused; the
    /// caller must choose a concrete export format.
    virtual bool exportImage(const SparseImage &image,
                             const ExportRequest &request,
                             ExportResult *out,
                             QString *error = nullptr) = 0;
};

} // namespace egt::fwmerge
