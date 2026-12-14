#include "infrastructure/SymbolSource.h"

#include <QFile>

namespace egt::debug {

ElfSymbolTable SymbolSource::load(const QString &path)
{
    ElfSymbolTable table;
    const QString canonical = path.trimmed();
    if (canonical.isEmpty()) {
        table.error = QStringLiteral("ELF 文件路径不能为空");
        return table;
    }

    QFile file(canonical);
    if (!file.open(QIODevice::ReadOnly)) {
        table.error = QStringLiteral("打不开 ELF 文件 %1：%2")
                          .arg(canonical, file.errorString());
        return table;
    }
    if (file.size() > MaxFileBytes) {
        table.error = QStringLiteral("ELF 文件 %1 有 %2 字节，超过 %3 字节上限")
                          .arg(canonical)
                          .arg(file.size())
                          .arg(MaxFileBytes);
        return table;
    }
    const QByteArray data = file.read(MaxFileBytes + 1);
    if (data.size() > MaxFileBytes) {
        table.error = QStringLiteral("ELF 文件 %1 超过 %2 字节上限")
                          .arg(canonical)
                          .arg(MaxFileBytes);
        return table;
    }
    if (file.error() != QFileDevice::NoError) {
        table.error = QStringLiteral("读取 ELF 文件 %1 失败：%2")
                          .arg(canonical, file.errorString());
        return table;
    }
    return parseElfSymbols(data);
}

} // namespace egt::debug
