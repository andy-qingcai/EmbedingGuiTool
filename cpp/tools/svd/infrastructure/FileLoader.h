#pragma once

#include "tools/svd/application/Ports.h"

namespace egt::svd {

/// Production file reader: whole-file read with the 64 MiB ceiling.
class SvdFileLoader final : public ISvdFileLoader {
public:
    SvdFileLoader() = default;
    ~SvdFileLoader() override = default;

    QByteArray read(const QString &path) override;
};

} // namespace egt::svd
