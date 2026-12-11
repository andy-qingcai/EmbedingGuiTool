#include "core/source/FileSourceProvider.h"

#include <QFile>
#include <QFileInfo>
#include <QMutexLocker>

#include <algorithm>

namespace egt {
namespace {
constexpr qint64 kMaxSourceFileBytes = 64LL * 1024 * 1024;
constexpr int kMaxReadBytes = 4 * 1024 * 1024;
} // namespace

FileSourceProvider::FileSourceProvider(SourceHub *hub) : m_hub(hub) {}

FileSourceProvider::~FileSourceProvider()
{
    clear();
}

std::shared_ptr<FileSourceProvider::Entry> FileSourceProvider::find(
    const QString &sourceId) const
{
    const auto it = m_entries.constFind(sourceId);
    return it == m_entries.constEnd() ? nullptr : it.value();
}

QList<SourceInfo> FileSourceProvider::sources() const
{
    QMutexLocker locker(&m_mutex);
    QList<SourceInfo> result;
    result.reserve(m_order.size());
    for (const QString &id : m_order) {
        const auto it = m_entries.constFind(id);
        if (it != m_entries.constEnd()) {
            result.append(it.value()->info);
        }
    }
    return result;
}

bool FileSourceProvider::subscribe(const QString &sourceId, IRawSourceListener *listener)
{
    Q_UNUSED(sourceId);
    Q_UNUSED(listener);
    // A pull source has no listener side; consumers use read() instead.
    return false;
}

void FileSourceProvider::unsubscribe(const QString &sourceId, IRawSourceListener *listener)
{
    Q_UNUSED(sourceId);
    Q_UNUSED(listener);
}

QString FileSourceProvider::addFile(const QString &path, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error != nullptr) {
            *error = message;
        }
        return QString();
    };
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        return fail(QStringLiteral("文件不存在：%1").arg(path));
    }
    if (info.size() > kMaxSourceFileBytes) {
        return fail(QStringLiteral("文件超过 64 MiB，拒绝载入"));
    }

    QMutexLocker locker(&m_mutex);
    auto entry = std::make_shared<Entry>();
    entry->path = path;
    entry->size = info.size();
    entry->info.id = QStringLiteral("file:%1").arg(m_nextId++);
    entry->info.nativeId = entry->info.id;
    entry->info.kind = SourceKind::File;
    entry->info.title = info.fileName().isEmpty() ? path : info.fileName();
    entry->info.timeBase = SourceTimeBase::SyntheticIndex;
    entry->info.delivery = SourceDelivery::Pull;
    entry->info.capabilities = SourceCapability::Read;
    entry->info.state = SourceState::Open;
    entry->info.detail =
        QStringLiteral("%1（%2 字节）").arg(path).arg(entry->size);
    const QString id = entry->info.id;
    m_entries.insert(id, entry);
    m_order.append(id);
    locker.unlock();

    if (m_hub != nullptr) {
        m_hub->notifySourcesChanged();
    }
    return id;
}

QByteArray FileSourceProvider::read(const QString &sourceId, int maxBytes, bool *eof,
                                    QString *error)
{
    if (eof != nullptr) {
        *eof = false;
    }
    if (error != nullptr) {
        error->clear();
    }
    QMutexLocker locker(&m_mutex);
    const std::shared_ptr<Entry> entry = find(sourceId);
    if (entry == nullptr) {
        if (error != nullptr) {
            *error = QStringLiteral("文件源不存在：%1").arg(sourceId);
        }
        return {};
    }
    const std::thread::id current = std::this_thread::get_id();
    if (entry->claimed && entry->readerThread != current) {
        // Two consumers must not interleave reads of one file position.
        if (error != nullptr) {
            *error = QStringLiteral("文件源正被另一个读者读取：%1").arg(entry->info.title);
        }
        return {};
    }
    if (entry->eof) {
        if (eof != nullptr) {
            *eof = true;
        }
        return {};
    }
    entry->claimed = true;
    entry->readerThread = current;
    if (!entry->file) {
        auto file = std::make_unique<QFile>(entry->path);
        if (!file->open(QIODevice::ReadOnly)) {
            if (error != nullptr) {
                *error = QStringLiteral("无法打开文件：%1").arg(file->errorString());
            }
            entry->eof = true;
            return {};
        }
        entry->file = std::move(file);
    }
    const int budget = std::clamp(maxBytes, 1, kMaxReadBytes);
    const QByteArray data = entry->file->read(budget);
    if (entry->file->atEnd()) {
        entry->eof = true;
        if (eof != nullptr) {
            *eof = true;
        }
    } else if (data.isEmpty() && entry->file->error() != QFileDevice::NoError) {
        if (error != nullptr) {
            *error = QStringLiteral("读取失败：%1").arg(entry->file->errorString());
        }
        entry->eof = true;
    }
    return data;
}

void FileSourceProvider::release(const QString &sourceId)
{
    QMutexLocker locker(&m_mutex);
    const std::shared_ptr<Entry> entry = find(sourceId);
    if (entry == nullptr) {
        return;
    }
    if (entry->claimed && entry->readerThread != std::this_thread::get_id()) {
        // Not the owner: closing the QFile under a running read would corrupt
        // its position. Documented contract: release from the reading thread.
        return;
    }
    if (entry->file) {
        entry->file->close();
        entry->file.reset();
    }
    entry->claimed = false;
    entry->eof = false; // a later attach starts from the beginning again
}

void FileSourceProvider::removeFile(const QString &sourceId)
{
    bool removed = false;
    {
        QMutexLocker locker(&m_mutex);
        if (find(sourceId) != nullptr) {
            m_entries.remove(sourceId);
            m_order.removeAll(sourceId);
            removed = true;
        }
    }
    if (removed && m_hub != nullptr) {
        m_hub->notifySourcesChanged();
    }
}

void FileSourceProvider::clear()
{
    QList<std::shared_ptr<Entry>> owned;
    {
        QMutexLocker locker(&m_mutex);
        for (const QString &id : m_order) {
            if (const std::shared_ptr<Entry> entry = find(id)) {
                owned.append(entry);
            }
        }
        m_entries.clear();
        m_order.clear();
    }
    // Files are closed outside the lock. Removing the entries first means no
    // reader can find them any more; a read that was in flight held the lock,
    // so it has already finished.
    for (const std::shared_ptr<Entry> &entry : owned) {
        if (entry->file) {
            entry->file->close();
        }
    }
}

} // namespace egt
