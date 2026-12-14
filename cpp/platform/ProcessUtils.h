#pragma once

#include <QProcess>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#    define NOMINMAX
#endif
#include <windows.h>
#endif

namespace egt {

/// Hide the console window of a child process on Windows.
///
/// A GUI-subsystem parent (egt_cpp.exe) starting a console child (pyOCD,
/// OpenOCD, addr2line) lets Windows allocate a new console window for every
/// child. CREATE_NO_WINDOW suppresses that window; stdout/stderr still reach
/// QProcess pipes. No-op on other platforms.
inline void hideChildConsole(QProcess *process)
{
#ifdef Q_OS_WIN
    if (process == nullptr) {
        return;
    }
    process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *arguments) {
        arguments->flags |= CREATE_NO_WINDOW;
    });
#else
    Q_UNUSED(process)
#endif
}

} // namespace egt
