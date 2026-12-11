#pragma once

#include "core/source/SourceHub.h"

#include <QHash>
#include <QMutex>
#include <QString>

#include <memory>
#include <thread>

class QFile;

namespace egt {

/// The only file source in the workbench: a log file published as a pull-mode
/// source so any consumer (plot, heatmap, ...) can read it with the same code
/// it uses for a live transport.
///
/// A file has no clock and no back pressure of its own, so it is Pull: the
/// consumer's worker calls read() and therefore sets the pace. That keeps a
/// finite file lossless - no bounded queue in between can drop a line.
///
/// One reader per file source (identified by std::thread::id; a second thread
/// gets a Chinese error instead of silently interleaving file positions). The
/// QFile is opened lazily by the reading thread and never touched by another
/// one; release() closes it and rewinds the source for the next attach.
///
/// Location note: this is an infrastructure-ish adapter (it does file I/O), but
/// it is QtCore-only and lives beside the catalogue on purpose. The catalogue
/// is the shared vocabulary of every tool, core may not import a tool, and each
/// consumer needs the same file source without linking the serial tool or a
/// tool-specific library. If file sources grow real infrastructure (follow a
/// growing file, watchers, remote paths), move this class to a dedicated
/// `egt_source_file` library; callers only see `ISourceProvider` /
/// `ISourceReader` and do not change.
class FileSourceProvider final : public ISourceProvider, public ISourceReader {
public:
    /// `hub` may be null (tests): it is only used to announce catalogue changes.
    explicit FileSourceProvider(SourceHub *hub = nullptr);
    ~FileSourceProvider() override;

    FileSourceProvider(const FileSourceProvider &) = delete;
    FileSourceProvider &operator=(const FileSourceProvider &) = delete;

    QString providerId() const override { return QStringLiteral("file"); }
    QList<SourceInfo> sources() const override;

    /// A pull source has no listener side; always false (use read()).
    bool subscribe(const QString &sourceId, IRawSourceListener *listener) override;
    void unsubscribe(const QString &sourceId, IRawSourceListener *listener) override;

    // ISourceReader. Call from the consumer's reading thread only.
    QByteArray read(const QString &sourceId, int maxBytes, bool *eof,
                    QString *error) override;
    void release(const QString &sourceId) override;

    /// Publish `path` as a new source (GUI thread). Returns its hub-scoped id,
    /// or an empty string with a Chinese error (missing, not a file, > 64 MiB).
    QString addFile(const QString &path, QString *error = nullptr);

    /// Forget a source and notify the catalogue. The caller must have let go of
    /// it first (its consumer released or detached); tests and shutdown do.
    void removeFile(const QString &sourceId);

    /// Forget every source (shutdown). Does not notify: it runs while the
    /// catalogue itself is being torn down.
    void clear();

private:
    struct Entry {
        SourceInfo info;
        QString path;
        qint64 size = 0;
        std::unique_ptr<QFile> file; ///< opened by the reading thread
        bool eof = false;
        bool claimed = false;
        std::thread::id readerThread;
    };

    std::shared_ptr<Entry> find(const QString &sourceId) const;

    SourceHub *m_hub = nullptr;
    mutable QMutex m_mutex;
    QHash<QString, std::shared_ptr<Entry>> m_entries;
    QList<QString> m_order;
    int m_nextId = 1;
};

} // namespace egt
