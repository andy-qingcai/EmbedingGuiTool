#pragma once

#include "tools/fwmerge/application/dtos.h"

#include <QByteArray>

namespace egt::fwmerge {

/// Cheap content sniffing for ImageFormat::Auto.
///
/// Skips a UTF-8 BOM and ASCII whitespace; the first visible byte decides.
/// An empty or whitespace-only buffer is classified as BIN (the loader then
/// reports the empty file).
ImageFormat detectImageFormat(const QByteArray &bytes);

} // namespace egt::fwmerge
