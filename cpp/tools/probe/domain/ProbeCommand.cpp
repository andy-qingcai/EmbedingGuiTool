#include "tools/probe/domain/ProbeCommand.h"

#include <stdexcept>

namespace egt::probe {

namespace {

QString quotedForDisplay(const QString &value)
{
    if (value.isEmpty()) {
        return QStringLiteral("\"\"");
    }
    if (!value.contains(QLatin1Char(' ')) && !value.contains(QLatin1Char('\t'))
        && !value.contains(QLatin1Char('"')) && !value.contains(QLatin1Char('\''))) {
        return value;
    }
    QString escaped = value;
    escaped.replace(QStringLiteral("\""), QStringLiteral("\\\""));
    return QStringLiteral("\"%1\"").arg(escaped);
}

void requireValid(const QString &problem)
{
    if (!problem.isEmpty()) {
        throw std::runtime_error(problem.toStdString());
    }
}

} // namespace

QString ProbeCommand::displayText() const
{
    QStringList parts;
    parts.reserve(arguments.size() + 1);
    parts.append(quotedForDisplay(program));
    for (const QString &argument : arguments) {
        parts.append(quotedForDisplay(argument));
    }
    return parts.join(QLatin1Char(' '));
}

ProbeCommand buildServerCommand(const ProbeConfig &config)
{
    requireValid(validateServerConfig(config));

    ProbeCommand command;
    command.program = config.executable.trimmed();
    if (config.backend == ProbeBackend::PyOcd) {
        command.arguments = {
            QStringLiteral("gdbserver"),
            QStringLiteral("--target"),
            config.target.trimmed(),
            QStringLiteral("--port"),
            QString::number(config.gdbPort),
        };
    } else {
        command.arguments = {
            QStringLiteral("-f"),
            config.openocdConfig.trimmed(),
            QStringLiteral("-c"),
            QStringLiteral("gdb_port %1").arg(config.gdbPort),
        };
    }
    return command;
}

ProbeCommand buildFlashCommand(const ProbeConfig &config)
{
    requireValid(validateFlashConfig(config));

    ProbeCommand command;
    command.program = config.executable.trimmed();
    const QString image = config.image.trimmed();
    if (config.backend == ProbeBackend::PyOcd) {
        command.arguments = {
            QStringLiteral("flash"),
            QStringLiteral("--target"),
            config.target.trimmed(),
            image,
        };
    } else {
        command.arguments = {
            QStringLiteral("-f"),
            config.openocdConfig.trimmed(),
            QStringLiteral("-c"),
            QStringLiteral("program %1 verify reset exit").arg(image),
        };
    }
    return command;
}

} // namespace egt::probe
