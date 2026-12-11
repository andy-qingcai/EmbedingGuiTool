#include "core/source/SourceHub.h"

#include <QSet>

namespace egt {

QString sourceKindName(SourceKind kind)
{
    switch (kind) {
    case SourceKind::Serial:
        return QStringLiteral("serial");
    case SourceKind::Tcp:
        return QStringLiteral("tcp");
    case SourceKind::Udp:
        return QStringLiteral("udp");
    case SourceKind::Rtt:
        return QStringLiteral("rtt");
    case SourceKind::File:
        return QStringLiteral("file");
    case SourceKind::Synthetic:
        break;
    }
    return QStringLiteral("synthetic");
}

void SourceHub::addProvider(ISourceProvider *provider)
{
    if (provider == nullptr || m_providers.contains(provider)) {
        return;
    }
    m_providers.append(provider);
    notifySourcesChanged();
}

void SourceHub::removeProvider(ISourceProvider *provider)
{
    if (provider == nullptr) {
        return;
    }
    if (m_providers.removeAll(provider) > 0) {
        notifySourcesChanged();
    }
}

QList<SourceInfo> SourceHub::sources() const
{
    QList<SourceInfo> result;
    QSet<QString> seen;
    for (ISourceProvider *provider : m_providers) {
        const QList<SourceInfo> providerSources = provider->sources();
        for (const SourceInfo &info : providerSources) {
            if (info.id.isEmpty() || seen.contains(info.id)) {
                continue;
            }
            seen.insert(info.id);
            result.append(info);
        }
    }
    return result;
}

std::optional<SourceInfo> SourceHub::source(const QString &id) const
{
    for (const SourceInfo &info : sources()) {
        if (info.id == id) {
            return info;
        }
    }
    return std::nullopt;
}

ISourceProvider *SourceHub::providerFor(const QString &id) const
{
    for (ISourceProvider *provider : m_providers) {
        const QList<SourceInfo> providerSources = provider->sources();
        for (const SourceInfo &info : providerSources) {
            if (info.id == id) {
                return provider;
            }
        }
    }
    return nullptr;
}

bool SourceHub::attach(const QString &id, IRawSourceListener *listener)
{
    if (listener == nullptr) {
        return false;
    }
    ISourceProvider *provider = providerFor(id);
    if (provider == nullptr) {
        return false;
    }
    const std::optional<SourceInfo> info = source(id);
    if (!info.has_value() || !info->canRead()) {
        return false;
    }
    return provider->subscribe(id, listener);
}

void SourceHub::detach(const QString &id, IRawSourceListener *listener)
{
    if (listener == nullptr) {
        return;
    }
    if (ISourceProvider *provider = providerFor(id)) {
        provider->unsubscribe(id, listener);
    }
}

ISourceReader *SourceHub::reader(const QString &id) const
{
    const std::optional<SourceInfo> info = source(id);
    if (!info.has_value() || info->delivery != SourceDelivery::Pull) {
        return nullptr;
    }
    return dynamic_cast<ISourceReader *>(providerFor(id));
}

ISourceOpener *SourceHub::openerFor(SourceKind kind) const
{
    for (ISourceProvider *provider : m_providers) {
        auto *opener = dynamic_cast<ISourceOpener *>(provider);
        if (opener != nullptr && opener->kinds().contains(kind)) {
            return opener;
        }
    }
    return nullptr;
}

QString SourceHub::openSource(SourceKind kind, const QString &endpoint, bool capture,
                              QString *error)
{
    ISourceOpener *opener = openerFor(kind);
    if (opener == nullptr) {
        if (error != nullptr) {
            *error = QStringLiteral("没有可打开 %1 源的工具").arg(sourceKindName(kind));
        }
        return {};
    }
    const QString id = opener->openSource(kind, endpoint, capture, error);
    if (!id.isEmpty()) {
        // The source may only appear once the transport is open; a provider
        // that reports its own changes will notify again.
        notifySourcesChanged();
    }
    return id;
}

bool SourceHub::isEndpointBusy(const QString &endpoint) const
{
    for (ISourceProvider *provider : m_providers) {
        auto *opener = dynamic_cast<ISourceOpener *>(provider);
        if (opener != nullptr && opener->isEndpointBusy(endpoint)) {
            return true;
        }
    }
    return false;
}

void SourceHub::addCatalogListener(ISourceCatalogListener *listener)
{
    if (listener != nullptr && !m_catalogListeners.contains(listener)) {
        m_catalogListeners.append(listener);
    }
}

void SourceHub::removeCatalogListener(ISourceCatalogListener *listener)
{
    m_catalogListeners.removeAll(listener);
}

void SourceHub::notifySourcesChanged()
{
    // Iterate a snapshot: a listener may add or remove catalog listeners (itself
    // included) from its callback. Such a listener still receives this round;
    // no further round reaches it once removeCatalogListener returned.
    const QList<ISourceCatalogListener *> listeners = m_catalogListeners;
    for (ISourceCatalogListener *listener : listeners) {
        listener->onSourcesChanged();
    }
}

} // namespace egt
