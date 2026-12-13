#pragma once

#include "tools/fwmerge/application/facade.h"
#include "tools/fwmerge/application/ports.h"

#include <memory>

namespace egt::fwmerge {

/// Synchronous implementation of IFwmergeApi over an injected file store.
///
/// The class keeps no state besides the store: loading/merging/comparing are
/// pure functions over their arguments, which makes the tool deterministic and
/// keeps the pane free of domain logic. It is not restartable because there is
/// nothing to restart.
class FwmergeService final : public IFwmergeApi {
public:
    explicit FwmergeService(std::shared_ptr<IImageStore> store);

    bool load(const ImageLoadRequest &request,
              LoadedImage *out,
              QString *error = nullptr) override;
    bool merge(const SparseImage &left,
               const SparseImage &right,
               MergePolicy policy,
               MergeResult *out,
               QString *error = nullptr) override;
    bool compare(const SparseImage &left,
                 const SparseImage &right,
                 ImageComparison *out,
                 QString *error = nullptr) override;
    bool exportImage(const SparseImage &image,
                     const ExportRequest &request,
                     ExportResult *out,
                     QString *error = nullptr) override;

private:
    std::shared_ptr<IImageStore> m_store;
};

} // namespace egt::fwmerge
