#pragma once

#include "platform/ToolModule.h"

#include <QList>
#include <QString>

#include <vector>

namespace egt {

/// Owns the built-in tool modules in display order. No dynamic loading: the
/// composition root creates them explicitly.
class ToolRegistry {
public:
    void add(ToolModulePtr module)
    {
        if (module) {
            m_modules.push_back(std::move(module));
        }
    }

    int size() const { return static_cast<int>(m_modules.size()); }
    bool isEmpty() const { return m_modules.empty(); }

    IToolModule *at(int index) const
    {
        if (index < 0 || index >= size()) {
            return nullptr;
        }
        return m_modules[static_cast<size_t>(index)].get();
    }

    IToolModule *find(const QString &id) const
    {
        for (const auto &module : m_modules) {
            if (module->id() == id) {
                return module.get();
            }
        }
        return nullptr;
    }

    QList<IToolModule *> modules() const
    {
        QList<IToolModule *> result;
        result.reserve(size());
        for (const auto &module : m_modules) {
            result.append(module.get());
        }
        return result;
    }

private:
    std::vector<ToolModulePtr> m_modules;
};

} // namespace egt
