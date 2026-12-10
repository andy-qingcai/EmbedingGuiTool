#pragma once

#include <memory>
#include <typeindex>
#include <unordered_map>

namespace egt {

/// Constructor-injected service lookup. The composition root fills it once,
/// before windows are shown; there is deliberately no process-wide singleton.
/// Not thread-safe: register and resolve on the GUI thread.
class ServiceRegistry {
public:
    template <typename T>
    void add(std::shared_ptr<T> service)
    {
        m_services[std::type_index(typeid(T))] = std::move(service);
    }

    template <typename T>
    std::shared_ptr<T> get() const
    {
        const auto it = m_services.find(std::type_index(typeid(T)));
        if (it == m_services.end()) {
            return {};
        }
        return std::static_pointer_cast<T>(it->second);
    }

    template <typename T>
    bool has() const
    {
        return m_services.find(std::type_index(typeid(T))) != m_services.end();
    }

    void clear() { m_services.clear(); }

private:
    std::unordered_map<std::type_index, std::shared_ptr<void>> m_services;
};

} // namespace egt
