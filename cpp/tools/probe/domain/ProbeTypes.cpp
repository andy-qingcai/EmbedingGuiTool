#include "tools/probe/domain/ProbeTypes.h"

#include <QFileInfo>

namespace egt::probe {

namespace {

/// Arguments shared by both actions: a program and a target/board/config.
QString commonProblem(const ProbeConfig &config)
{
    if (config.executable.trimmed().isEmpty()) {
        return QStringLiteral("请填写 %1 可执行文件路径。")
            .arg(backendDisplayName(config.backend));
    }
    if (config.backend == ProbeBackend::PyOcd) {
        if (config.target.trimmed().isEmpty()) {
            return QStringLiteral("请填写 pyOCD 目标/板型（--target）。");
        }
    } else if (config.openocdConfig.trimmed().isEmpty()) {
        return QStringLiteral("请填写 OpenOCD 配置文件（-f）。");
    }
    if (config.gdbPort < 1 || config.gdbPort > 65535) {
        return QStringLiteral("GDB 端口必须在 1..65535 之间。");
    }
    return {};
}

QString imageProblem(const ProbeConfig &config)
{
    const QString image = config.image.trimmed();
    if (image.isEmpty()) {
        return QStringLiteral("请选择要烧录的镜像文件。");
    }
    const QFileInfo info(image);
    if (!info.exists() || !info.isFile()) {
        return QStringLiteral("镜像文件不存在：%1").arg(image);
    }
    return {};
}

} // namespace

QString backendId(ProbeBackend backend)
{
    switch (backend) {
    case ProbeBackend::PyOcd:
        return QStringLiteral("pyocd");
    case ProbeBackend::OpenOcd:
        return QStringLiteral("openocd");
    }
    return QStringLiteral("pyocd");
}

QString backendDisplayName(ProbeBackend backend)
{
    switch (backend) {
    case ProbeBackend::PyOcd:
        return QStringLiteral("pyOCD");
    case ProbeBackend::OpenOcd:
        return QStringLiteral("OpenOCD");
    }
    return QStringLiteral("pyOCD");
}

ProbeBackend backendFromId(const QString &id, ProbeBackend fallback)
{
    if (id.compare(QStringLiteral("pyocd"), Qt::CaseInsensitive) == 0) {
        return ProbeBackend::PyOcd;
    }
    if (id.compare(QStringLiteral("openocd"), Qt::CaseInsensitive) == 0) {
        return ProbeBackend::OpenOcd;
    }
    return fallback;
}

QString defaultExecutable(ProbeBackend backend)
{
    return backend == ProbeBackend::OpenOcd ? QStringLiteral("openocd")
                                            : QStringLiteral("pyocd");
}

QString configTargetText(const ProbeConfig &config)
{
    return config.backend == ProbeBackend::OpenOcd ? config.openocdConfig.trimmed()
                                                   : config.target.trimmed();
}

QString validateServerConfig(const ProbeConfig &config)
{
    return commonProblem(config);
}

QString validateFlashConfig(const ProbeConfig &config)
{
    const QString common = commonProblem(config);
    if (!common.isEmpty()) {
        return common;
    }
    return imageProblem(config);
}

} // namespace egt::probe
