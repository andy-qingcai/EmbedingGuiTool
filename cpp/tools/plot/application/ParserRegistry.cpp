#include "tools/plot/application/ParserRegistry.h"

namespace egt::plot {

bool ParserRegistry::setSpec(const QString &key, const ParserSpec &spec, QString *error)
{
    if (key.trimmed().isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("数据源键不能为空");
        }
        return false;
    }
    if (!spec.validate(error)) {
        return false;
    }
    m_specs.insert(key, spec);
    return true;
}

ParserSpec ParserRegistry::spec(const QString &key) const
{
    if (key.isEmpty()) {
        return m_default;
    }
    const auto found = m_specs.constFind(key);
    return found == m_specs.constEnd() ? m_default : *found;
}

bool ParserRegistry::remove(const QString &key)
{
    if (key.isEmpty()) {
        return false;
    }
    return m_specs.remove(key) > 0;
}

void ParserRegistry::clear()
{
    m_specs.clear();
}

bool ParserRegistry::contains(const QString &key) const
{
    return !key.isEmpty() && m_specs.contains(key);
}

QStringList ParserRegistry::keys() const
{
    QStringList result = m_specs.keys();
    result.sort();
    return result;
}

int ParserRegistry::size() const
{
    return static_cast<int>(m_specs.size());
}

bool ParserRegistry::setDefaultSpec(const ParserSpec &spec, QString *error)
{
    if (!spec.validate(error)) {
        return false;
    }
    m_default = spec;
    return true;
}

ParserSpec ParserRegistry::defaultSpec() const
{
    return m_default;
}

} // namespace egt::plot
