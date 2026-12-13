#include "tools/fwmerge/application/format.h"

namespace egt::fwmerge {

ImageFormat detectImageFormat(const QByteArray &bytes)
{
    qsizetype index = 0;
    if (bytes.startsWith("\xEF\xBB\xBF")) {
        index = 3;
    }
    for (; index < bytes.size(); ++index) {
        const char character = bytes.at(index);
        if (character == ' ' || character == '\t' || character == '\r'
            || character == '\n') {
            continue;
        }
        return character == ':' ? ImageFormat::IntelHex : ImageFormat::Binary;
    }
    return ImageFormat::Binary;
}

} // namespace egt::fwmerge
