#include "tools/qlog/application/QlogRuntime.h"

#include "tools/qlog/application/QlogMessages.h"
#include "tools/qlog/domain/QlogFormatter.h"
#include "tools/qlog/domain/QlogStreamParser.h"

#include <QDebug>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <vector>

namespace egt::qlog {

namespace {

constexpr int kQueueCapacity = 8;

struct Command {
    enum class Type { Open, Filter, ExportDictionary };
    Type type = Type::Open;
    QString elfPath;
    QString dictionaryJsonPath;
    QString streamPath;
    QString exportPath;
    ProtocolConfig config;
    QlogFilter filter;
};

} // namespace

struct QlogRuntimeState {
    std::shared_ptr<QlogFilePort> files;
    std::shared_ptr<QlogDictionaryPort> dictionaries;
    QlogRuntimeOptions options;

    std::mutex mutex;
    std::condition_variable commandCv;
    std::condition_variable idleCv;
    std::condition_variable doneCv;

    std::deque<Command> pending;
    std::vector<QlogListener *> listeners;
    int dispatching = 0;

    bool stop = false;
    bool finished = false;

    // worker-owned data
    Dictionary dictionary;
    QVector<QlogRow> records;
    quint64 generation = 0;

    // published state (guarded by the mutex, mutated on the worker)
    QlogState state = QlogState::Idle;
    QString elfPath;
    QString dictionaryJsonPath;
    QString streamPath;
    QString error;
    QString notice;
    ProtocolConfig config;
    qint64 fileSize = 0;
    quint64 progressBytes = 0;
    int progressRecords = 0;
    QlogStats stats;
    QlogFilter filter;
    int matches = 0;
    QVector<QlogRow> rows;
    bool rowsTruncated = false;
    bool recordsTruncated = false;
    quint64 revision = 0;
    std::chrono::steady_clock::time_point lastProgress = std::chrono::steady_clock::now();

    bool hasQueuedOpenLocked() const
    {
        return std::any_of(pending.begin(), pending.end(), [](const Command &command) {
            return command.type == Command::Type::Open;
        });
    }
};

namespace {

using State = QlogRuntimeState;

QlogSnapshotPtr buildSnapshotLocked(const State &state)
{
    auto snapshot = std::make_shared<QlogSnapshot>();
    snapshot->revision = state.revision;
    snapshot->state = state.state;
    snapshot->elfPath = state.elfPath;
    snapshot->dictionaryJsonPath = state.dictionaryJsonPath;
    snapshot->streamPath = state.streamPath;
    snapshot->error = state.error;
    snapshot->notice = state.notice;
    snapshot->config = state.config;
    snapshot->fileSize = state.fileSize;
    snapshot->progressBytes = state.progressBytes;
    snapshot->progressRecords = state.progressRecords;
    snapshot->stats = state.stats;
    snapshot->stats.recordsKept = state.records.size();
    snapshot->filter = state.filter;
    snapshot->matches = state.matches;
    snapshot->rows = state.rows;
    snapshot->rowsTruncated = state.rowsTruncated;
    snapshot->recordsTruncated = state.recordsTruncated;
    snapshot->loading = state.state == QlogState::Loading;
    return snapshot;
}

QlogSnapshotPtr publishLocked(State &state)
{
    ++state.revision;
    return buildSnapshotLocked(state);
}

void dispatch(const std::shared_ptr<State> &state, const QlogSnapshotPtr &snapshot, bool progress)
{
    std::vector<QlogListener *> listeners;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        listeners = state->listeners;
        if (listeners.empty()) {
            return;
        }
        ++state->dispatching;
    }
    for (QlogListener *listener : listeners) {
        try {
            if (progress) {
                listener->onProgress(snapshot);
            } else {
                listener->onSnapshot(snapshot);
            }
        } catch (const std::exception &error) {
            qWarning() << "qlog worker: listener failed:" << error.what();
        } catch (...) {
            qWarning() << "qlog worker: listener failed with an unknown exception";
        }
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        --state->dispatching;
        if (state->dispatching == 0) {
            state->idleCv.notify_all();
        }
    }
}

bool superseded(const std::shared_ptr<State> &state, quint64 generation)
{
    std::lock_guard<std::mutex> lock(state->mutex);
    return state->stop || state->generation != generation || state->hasQueuedOpenLocked();
}

void failLoad(const std::shared_ptr<State> &state, quint64 generation, const QString &text)
{
    QlogSnapshotPtr snapshot;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop || state->generation != generation) {
            return;
        }
        state->state = QlogState::Error;
        state->error = text;
        state->notice.clear();
        state->rows.clear();
        state->matches = 0;
        state->rowsTruncated = false;
        state->recordsTruncated = false;
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);
}

void containBug(const std::shared_ptr<State> &state, const QString &reason)
{
    QlogSnapshotPtr snapshot;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->error = messages::workerFailed(reason);
        state->state = QlogState::Error;
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);
}

bool publishProgress(const std::shared_ptr<State> &state, quint64 generation, int records,
                     quint64 bytes, bool force)
{
    QlogSnapshotPtr snapshot;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop || state->generation != generation) {
            return false;
        }
        state->progressRecords = records;
        state->progressBytes = bytes;
        const auto now = std::chrono::steady_clock::now();
        const auto interval =
            std::chrono::milliseconds(std::max(state->options.progressIntervalMs, 0));
        if (force || (now - state->lastProgress) >= interval) {
            state->lastProgress = now;
            snapshot = publishLocked(*state);
        }
    }
    if (snapshot != nullptr) {
        dispatch(state, snapshot, true);
    }
    return true;
}

void selectRows(const QVector<QlogRow> &records, const QlogFilter &filter, int maxRows,
                QVector<QlogRow> *rows, int *matches, bool *truncated)
{
    rows->clear();
    *matches = 0;
    *truncated = false;
    const int limit = std::max(maxRows, 1);
    for (const QlogRow &row : records) {
        if (!filter.severities.isEmpty() && !filter.severities.contains(int(row.severity))) {
            continue;
        }
        if (!filter.text.isEmpty()
            && !row.message.contains(filter.text, Qt::CaseInsensitive)) {
            continue;
        }
        ++(*matches);
        if (rows->size() < limit) {
            rows->append(row);
        }
    }
    *truncated = *matches > rows->size();
}

QString hexArgs(const QByteArray &args)
{
    return QString::fromLatin1(args.toHex());
}

QlogRow buildRow(const Record &record, const Dictionary &dictionary,
                 const ProtocolConfig &config, int index, bool *unknown, bool *mismatch)
{
    QlogRow row;
    row.index = index;
    row.severity = record.severity;
    row.timestamp = record.timestamp;
    row.stringId = record.stringId;

    const std::optional<QString> text = dictionary.textFor(record.stringId);
    if (!text.has_value()) {
        *unknown = true;
        row.knownString = false;
        row.message = unknownIdText(record.stringId);
        if (!record.rawArgs.isEmpty()) {
            row.message += QStringLiteral(" args=") + hexArgs(record.rawArgs);
        }
        return row;
    }
    if (record.decoded) {
        row.message = formatMessage(*text, record.values, config);
        return row;
    }
    *mismatch = true;
    row.message = *text + QStringLiteral(" <missing>");
    return row;
}

void applyOpen(const std::shared_ptr<State> &state, const Command &command)
{
    quint64 generation = 0;
    QlogSnapshotPtr snapshot;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop) {
            return;
        }
        generation = ++state->generation;
        state->state = QlogState::Loading;
        state->elfPath = command.elfPath;
        state->dictionaryJsonPath = command.dictionaryJsonPath;
        state->streamPath = command.streamPath;
        state->config = command.config;
        state->fileSize = 0;
        state->progressBytes = 0;
        state->progressRecords = 0;
        state->error.clear();
        state->notice.clear();
        state->stats = QlogStats{};
        state->matches = 0;
        state->rows.clear();
        state->rowsTruncated = false;
        state->recordsTruncated = false;
        state->lastProgress = std::chrono::steady_clock::now();
        // Worker-owned, but the snapshot builder reads their sizes.
        state->dictionary.clear();
        state->records.clear();
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);

    QlogDictionaryLoad loaded;
    bool loadedOk = false;
    if (!command.dictionaryJsonPath.isEmpty()) {
        if (state->dictionaries == nullptr) {
            failLoad(state, generation, messages::noDictionaryPort());
            return;
        }
        loaded = state->dictionaries->loadJson(command.dictionaryJsonPath);
        loadedOk = loaded.ok;
        if (loaded.source.isEmpty()) {
            loaded.source = QStringLiteral("json");
        }
    } else if (!command.elfPath.isEmpty()) {
        if (state->dictionaries == nullptr) {
            failLoad(state, generation, messages::noDictionaryPort());
            return;
        }
        loaded = state->dictionaries->loadElf(command.elfPath);
        loadedOk = loaded.ok;
    } else {
        failLoad(state, generation, messages::dictionarySourceRequired());
        return;
    }
    if (!loadedOk) {
        failLoad(state, generation,
                 loaded.error.isEmpty() ? messages::workerFailed(QStringLiteral("字典加载失败"))
                                        : loaded.error);
        return;
    }
    if (superseded(state, generation)) {
        return;
    }

    state->dictionary = loaded.dictionary;
    const int dictionaryCount = loaded.dictionary.size();
    QString notice = messages::dictionarySummary(loaded.source, loaded.elfType,
                                                 dictionaryCount, loaded.blindCount);
    if (dictionaryCount == 0) {
        notice += QStringLiteral("；") + messages::dictionaryEmpty();
    }
    if (!command.dictionaryJsonPath.isEmpty() && !command.elfPath.isEmpty()) {
        notice += QStringLiteral("；") + messages::dictionaryJsonTakesPrecedence();
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop || state->generation != generation) {
            return;
        }
        state->stats.dictionaryCount = dictionaryCount;
        state->stats.dictionarySymbols = loaded.symbolCount;
        state->stats.dictionaryBlind = loaded.blindCount;
        state->stats.dictionarySource = loaded.source;
        state->stats.elfType = loaded.elfType;
        state->notice = notice;
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);

    if (command.streamPath.isEmpty()) {
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->stop || state->generation != generation) {
                return;
            }
            state->state = QlogState::Ready;
            state->notice = notice + QStringLiteral("；") + messages::streamPathOptional();
            snapshot = publishLocked(*state);
        }
        dispatch(state, snapshot, false);
        return;
    }

    if (state->files == nullptr) {
        failLoad(state, generation, messages::noFilePort());
        return;
    }
    const QlogFileInfo info = state->files->size(command.streamPath);
    if (!info.ok) {
        failLoad(state, generation,
                 info.error.isEmpty() ? messages::streamUnreadable(command.streamPath)
                                      : info.error);
        return;
    }
    if (info.size <= 0) {
        failLoad(state, generation, messages::streamEmpty(command.streamPath));
        return;
    }
    if (info.size > state->options.maxStreamBytes) {
        failLoad(state, generation,
                 messages::streamTooLarge(command.streamPath, info.size,
                                          state->options.maxStreamBytes));
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop || state->generation != generation) {
            return;
        }
        state->fileSize = info.size;
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);

    const QlogFileRead read = state->files->read(command.streamPath,
                                                 state->options.maxStreamBytes);
    if (!read.ok) {
        failLoad(state, generation,
                 read.error.isEmpty() ? messages::streamUnreadable(command.streamPath)
                                      : read.error);
        return;
    }
    if (superseded(state, generation)) {
        return;
    }

    StreamParser parser(loaded.dictionary, command.config,
                        std::max(state->options.maxRecordsPerFeed, 1));
    const int maxRecords = std::max(state->options.maxRecords, 1);
    QVector<QlogRow> kept;
    kept.reserve(std::min(maxRecords, 4096));
    int total = 0;
    int publishedRecords = 0;
    quint64 unknownIds = 0;
    quint64 argMismatches = 0;
    quint64 parsedBytes = 0;
    const int chunkBytes = std::max(state->options.chunkBytes, 1);

    for (int offset = 0; offset < read.data.size(); offset += chunkBytes) {
        if (superseded(state, generation)) {
            return;
        }
        QVector<Record> decoded = parser.feed(read.data.mid(offset, chunkBytes));
        for (;;) {
            for (const Record &record : decoded) {
                ++total;
                if (kept.size() < maxRecords) {
                    bool unknown = false;
                    bool mismatch = false;
                    kept.append(buildRow(record, state->dictionary, command.config,
                                         total - 1, &unknown, &mismatch));
                    if (unknown) {
                        ++unknownIds;
                    }
                    if (mismatch) {
                        ++argMismatches;
                    }
                } else {
                    // Beyond the cap only the counters matter: skip rendering.
                    if (!state->dictionary.textFor(record.stringId).has_value()) {
                        ++unknownIds;
                    } else if (!record.decoded) {
                        ++argMismatches;
                    }
                }
            }
            if (decoded.size() < parser.maxRecordsPerFeed()) {
                break;
            }
            decoded = parser.feed(QByteArray());
        }
        parsedBytes = quint64(std::min<qint64>(qint64(offset) + chunkBytes, read.data.size()));
        const bool due = (total - publishedRecords) >= state->options.progressEvery;
        if (due) {
            publishedRecords = total;
        }
        if (!publishProgress(state, generation, total, parsedBytes, due)) {
            return;
        }
    }

    ParserStats parserStats;
    parser.finish(&parserStats);

    QVector<QlogRow> rows;
    int matches = 0;
    bool truncated = false;
    selectRows(kept, state->filter, state->options.maxRows, &rows, &matches, &truncated);

    QString finalNotice = notice;
    if (parserStats.truncatedTail > 0) {
        finalNotice += QStringLiteral("；") + messages::truncatedTail(parserStats.truncatedTail);
    }
    if (total > kept.size()) {
        finalNotice += QStringLiteral("；") + messages::recordsTruncated(kept.size(), total);
    }

    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop || state->generation != generation) {
            return;
        }
        state->records = kept;
        state->state = QlogState::Ready;
        state->error.clear();
        state->notice = finalNotice;
        state->stats.framesOk = parserStats.framesOk;
        state->stats.crcErrors = parserStats.crcErrors;
        state->stats.resyncs = parserStats.resyncs;
        state->stats.bytesDropped = parserStats.bytesDropped;
        state->stats.truncatedTail = parserStats.truncatedTail;
        state->stats.unknownIds = unknownIds;
        state->stats.argMismatches = argMismatches;
        state->stats.bytesRead = parsedBytes;
        state->stats.recordsTotal = total;
        state->stats.recordsKept = kept.size();
        state->stats.dictionaryCount = dictionaryCount;
        state->matches = matches;
        state->rows = rows;
        state->rowsTruncated = truncated;
        state->recordsTruncated = total > kept.size();
        state->progressBytes = parsedBytes;
        state->progressRecords = total;
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);
}

void applyFilter(const std::shared_ptr<State> &state, const QlogFilter &filter)
{
    QVector<QlogRow> rows;
    int matches = 0;
    bool truncated = false;
    selectRows(state->records, filter, state->options.maxRows, &rows, &matches, &truncated);
    QlogSnapshotPtr snapshot;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop) {
            return;
        }
        // A newer filter command, if any, runs after this one and publishes
        // its own result; publishing this intermediate one is harmless.
        state->filter = filter;
        state->rows = rows;
        state->matches = matches;
        state->rowsTruncated = truncated;
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);
}

void applyExport(const std::shared_ptr<State> &state, const Command &command)
{
    QString notice;
    if (state->dictionary.isEmpty()) {
        notice = messages::dictionaryExportEmpty();
    } else if (state->dictionaries == nullptr) {
        notice = messages::noDictionaryPort();
    } else {
        QString error;
        if (state->dictionaries->saveJson(command.exportPath, state->dictionary, &error)) {
            notice = messages::dictionaryExported(command.exportPath,
                                                  state->dictionary.size());
        } else {
            notice = error.isEmpty() ? messages::dictionaryExportFailed(command.exportPath)
                                     : error;
        }
    }
    QlogSnapshotPtr snapshot;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop) {
            return;
        }
        state->notice = notice;
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);
}

void run(const std::shared_ptr<State> &state)
{
    for (;;) {
        Command command;
        {
            std::unique_lock<std::mutex> lock(state->mutex);
            state->commandCv.wait(lock, [&state]() {
                return !state->pending.empty() || state->stop;
            });
            if (state->stop) {
                break;
            }
            command = std::move(state->pending.front());
            state->pending.pop_front();
        }
        try {
            switch (command.type) {
            case Command::Type::Open:
                applyOpen(state, command);
                break;
            case Command::Type::Filter:
                applyFilter(state, command.filter);
                break;
            case Command::Type::ExportDictionary:
                applyExport(state, command);
                break;
            }
        } catch (const std::exception &error) {
            containBug(state, QString::fromUtf8(error.what()));
        } catch (...) {
            containBug(state, QStringLiteral("未知异常"));
        }
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->finished = true;
    }
    state->doneCv.notify_all();
}

void post(const std::shared_ptr<State> &state, Command command)
{
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop) {
            return;
        }
        if (int(state->pending.size()) >= kQueueCapacity) {
            // Drop a queued request of the same kind first; otherwise the
            // oldest one (a newer request always reflects newer user intent).
            const auto same = std::find_if(state->pending.begin(), state->pending.end(),
                                           [&command](const Command &queued) {
                                               return queued.type == command.type;
                                           });
            if (same != state->pending.end()) {
                state->pending.erase(same);
            } else {
                qWarning() << "qlog worker: command queue is full, dropping the oldest request";
                state->pending.pop_front();
            }
        }
        state->pending.erase(
            std::remove_if(state->pending.begin(), state->pending.end(),
                           [&command](const Command &queued) {
                               return queued.type == command.type;
                           }),
            state->pending.end());
        state->pending.push_back(std::move(command));
    }
    state->commandCv.notify_all();
}

} // namespace

QlogRuntime::QlogRuntime(std::shared_ptr<QlogFilePort> filePort,
                         std::shared_ptr<QlogDictionaryPort> dictionaryPort,
                         QlogRuntimeOptions options)
    : m_state(std::make_shared<QlogRuntimeState>())
{
    m_state->files = std::move(filePort);
    m_state->dictionaries = std::move(dictionaryPort);
    m_state->options = options;
    m_state->options.maxStreamBytes = std::max<qint64>(options.maxStreamBytes, 1);
    m_state->options.maxRecords = std::max(options.maxRecords, 1);
    m_state->options.maxRows = std::max(options.maxRows, 1);
    m_state->options.progressEvery = std::max(options.progressEvery, 1);
    m_state->options.progressIntervalMs = std::max(options.progressIntervalMs, 0);
    m_state->options.chunkBytes = std::max(options.chunkBytes, 1);
    m_state->options.maxRecordsPerFeed = std::max(options.maxRecordsPerFeed, 1);
    m_thread = std::thread([state = m_state]() { run(state); });
}

QlogRuntime::~QlogRuntime()
{
    if (!m_thread.joinable()) {
        return;
    }
    if (!stop(3.0)) {
        // The worker is still in a file read; detaching is safe because the
        // thread function owns a shared reference to the state, not this.
        m_thread.detach();
    }
}

void QlogRuntime::postOpen(const QString &elfPath, const QString &dictionaryJsonPath,
                           const QString &streamPath, const ProtocolConfig &config)
{
    Command command;
    command.type = Command::Type::Open;
    command.elfPath = elfPath;
    command.dictionaryJsonPath = dictionaryJsonPath;
    command.streamPath = streamPath;
    command.config = config;
    post(m_state, std::move(command));
}

void QlogRuntime::postFilter(const QlogFilter &filter)
{
    Command command;
    command.type = Command::Type::Filter;
    command.filter = filter;
    post(m_state, std::move(command));
}

void QlogRuntime::postExportDictionary(const QString &path)
{
    Command command;
    command.type = Command::Type::ExportDictionary;
    command.exportPath = path;
    post(m_state, std::move(command));
}

QlogSnapshotPtr QlogRuntime::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return buildSnapshotLocked(*m_state);
}

void QlogRuntime::addListener(QlogListener *listener)
{
    if (listener == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->listeners.push_back(listener);
}

void QlogRuntime::removeListener(QlogListener *listener)
{
    std::unique_lock<std::mutex> lock(m_state->mutex);
    const auto found = std::find(m_state->listeners.begin(), m_state->listeners.end(), listener);
    if (found != m_state->listeners.end()) {
        m_state->listeners.erase(found);
    }
    m_state->idleCv.wait(lock, [this]() { return m_state->dispatching == 0; });
}

void QlogRuntime::dropListeners()
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->listeners.clear();
}

bool QlogRuntime::stop(double timeoutSeconds)
{
    bool finished = false;
    {
        std::unique_lock<std::mutex> lock(m_state->mutex);
        m_state->stop = true;
        m_state->listeners.clear();
        m_state->commandCv.notify_all();
        const auto timeout = std::chrono::milliseconds(
            static_cast<qint64>(std::max(timeoutSeconds, 0.0) * 1000.0));
        finished = m_state->doneCv.wait_for(lock, timeout,
                                            [this]() { return m_state->finished; });
    }
    if (finished && m_thread.joinable()) {
        m_thread.join();
    }
    return finished;
}

} // namespace egt::qlog
