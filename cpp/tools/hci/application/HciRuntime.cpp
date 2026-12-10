#include "tools/hci/application/HciRuntime.h"

#include "tools/hci/application/HciMessages.h"
#include "tools/hci/domain/Btsnoop.h"
#include "tools/hci/domain/Hci.h"

#include <QDebug>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <vector>

namespace egt::hci {

namespace {

/// How many commands the queue may hold (one load, one filter, plus slack).
constexpr int kQueueCapacity = 8;

struct Command {
    enum class Type { Load, Filter };
    Type type = Type::Load;
    QString path;
    bool folder = false;
    HciFilter filter;
};

QString hexNumber(int value, int width)
{
    return QStringLiteral("0x")
        + QString::number(value, 16).rightJustified(width, QLatin1Char('0'));
}

QString hexBytes(const QByteArray &data)
{
    QStringList parts;
    parts.reserve(data.size());
    for (char byte : data) {
        parts.append(QStringLiteral("%1").arg(int(static_cast<uchar>(byte)), 2, 16, QLatin1Char('0')));
    }
    return parts.join(QLatin1Char(' '));
}

/// Spaced lowercase hex; a corrupt megabyte record does not become a 3 MB window.
QString detailHex(const QByteArray &data)
{
    const QByteArray shown = data.left(kDetailHexBytes);
    QString text = hexBytes(shown);
    if (data.size() > shown.size()) {
        text += QStringLiteral(" …（只显示前 %1 字节，共 %2 字节）")
                    .arg(shown.size())
                    .arg(data.size());
    }
    return text;
}

std::optional<int> packetTypeInt(const BtsnoopLog &log, int index)
{
    const auto type = log.packetType(index);
    if (!type.has_value()) {
        return std::nullopt;
    }
    return int(*type);
}

QString sourceFile(const std::shared_ptr<const BtsnoopLog> &log, int index)
{
    return log->sourceFile(index);
}

} // namespace

struct HciRuntimeState {
    std::shared_ptr<HciFilePort> port;
    HciRuntimeOptions options;

    std::mutex mutex;
    std::condition_variable commandCv;
    std::condition_variable idleCv;
    std::condition_variable doneCv;

    std::deque<Command> pending;
    std::vector<HciListener *> listeners;
    int dispatching = 0;

    bool stop = false;
    bool finished = false;

    // worker-owned data
    std::shared_ptr<const BtsnoopLog> log;
    quint64 generation = 0;

    // published state (guarded by the mutex, mutated on the worker)
    HciState state = HciState::Idle;
    QString path;
    qint64 fileSize = 0;
    QString error;
    HciFilter filter;
    QVector<HciRow> rows;
    int matches = 0;
    bool rowsTruncated = false;
    bool querying = false;
    int progressRecords = 0;
    qint64 progressBytes = 0;
    quint64 revision = 0;
    std::chrono::steady_clock::time_point lastProgress = std::chrono::steady_clock::now();

    bool hasQueuedLoadLocked() const
    {
        return std::any_of(pending.begin(), pending.end(), [](const Command &command) {
            return command.type == Command::Type::Load;
        });
    }
};

namespace {

using State = HciRuntimeState;

HciSnapshotPtr buildSnapshotLocked(const State &state)
{
    auto snapshot = std::make_shared<HciSnapshot>();
    snapshot->revision = state.revision;
    snapshot->state = state.state;
    snapshot->path = state.path;
    snapshot->fileSize = state.fileSize;
    if (state.log != nullptr) {
        snapshot->header = state.log->header();
        const BtsnoopStats &stats = state.log->stats();
        snapshot->total = state.log->size();
        snapshot->commands = stats.commands;
        snapshot->events = stats.events;
        snapshot->acl = stats.acl;
        snapshot->sco = stats.sco;
        snapshot->iso = stats.iso;
        snapshot->unknown = stats.unknown;
        snapshot->drops = stats.drops;
        snapshot->firstTimestampUs = stats.firstTimestampUs;
        snapshot->lastTimestampUs = stats.lastTimestampUs;
        snapshot->truncated = state.log->truncated();
    }
    snapshot->error = state.error;
    snapshot->filter = state.filter;
    snapshot->matches = state.matches;
    snapshot->rows = state.rows;
    snapshot->rowsTruncated = state.rowsTruncated;
    snapshot->querying = state.querying;
    snapshot->progressRecords = state.progressRecords;
    snapshot->progressBytes = state.progressBytes;
    snapshot->loading = state.state == HciState::Loading;
    return snapshot;
}

HciSnapshotPtr publishLocked(State &state)
{
    ++state.revision;
    return buildSnapshotLocked(state);
}

void dispatch(const std::shared_ptr<State> &state, const HciSnapshotPtr &snapshot, bool progress)
{
    std::vector<HciListener *> listeners;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        listeners = state->listeners;
        if (listeners.empty()) {
            return;
        }
        ++state->dispatching;
    }
    for (HciListener *listener : listeners) {
        try {
            if (progress) {
                listener->onProgress(snapshot);
            } else {
                listener->onSnapshot(snapshot);
            }
        } catch (const std::exception &error) {
            qWarning() << "hci worker: listener failed:" << error.what();
        } catch (...) {
            qWarning() << "hci worker: listener failed with an unknown exception";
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

bool selectRows(const std::shared_ptr<State> &state,
                const std::shared_ptr<const BtsnoopLog> &log,
                const HciFilter &filter,
                quint64 generation,
                QVector<HciRow> *rows,
                int *matches,
                bool *truncated)
{
    rows->clear();
    *matches = 0;
    *truncated = false;
    const QString text = filter.text.toLower();
    QRegularExpression regex;
    if (filter.searchMode == HciSearchMode::Regex && !text.isEmpty()) {
        regex.setPattern(filter.text);
        regex.setPatternOptions(QRegularExpression::CaseInsensitiveOption);
    }
    QString hexNeedle = filter.text;
    hexNeedle.remove(QRegularExpression(QStringLiteral("\\s+")));
    hexNeedle.remove(QRegularExpression(QStringLiteral("0[xX]")));
    hexNeedle = hexNeedle.toLower();
    const int maxRows = std::max(state->options.maxRows, 1);
    for (int index = 0; index < log->size(); ++index) {
        if ((index % 4096) == 0) {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->stop || state->generation != generation) {
                return false;
            }
        }
        if (!filter.directions.isEmpty()) {
            const QString direction =
                directionKey(directionOf(log->sent(index)));
            if (!filter.directions.contains(direction)) {
                continue;
            }
        }
        const PacketKind kind = kindOf(packetTypeInt(*log, index));
        const QString kindText = kindKey(kind);
        if (!filter.kinds.isEmpty() && !filter.kinds.contains(kindText)) {
            continue;
        }
        std::optional<BtsnoopRecord> record;
        std::optional<DecodedPacket> decoded;
        if (!text.isEmpty()) {
            record = log->record(index);
            if (!record.has_value()) {
                continue;
            }
            if (filter.searchMode == HciSearchMode::Hex) {
                const QString payloadHex =
                    QString::fromLatin1(record->payload.toHex());
                if (!payloadHex.contains(hexNeedle)) {
                    continue;
                }
            } else {
                decoded = decodePacket(record->payload);
                if (filter.searchMode == HciSearchMode::Address) {
                    if (!decoded->address.toLower().contains(text)) {
                        continue;
                    }
                } else {
                    QStringList needleParts;
                    needleParts.append(decoded->summary);
                    if (!decoded->address.isEmpty()) {
                        needleParts.append(decoded->address);
                    }
                    if (decoded->opcode.has_value()) {
                        needleParts.append(hexNumber(*decoded->opcode, 4));
                    }
                    if (decoded->eventCode.has_value()) {
                        needleParts.append(hexNumber(*decoded->eventCode, 2));
                    }
                    if (decoded->subevent.has_value()) {
                        needleParts.append(hexNumber(*decoded->subevent, 2));
                    }
                    needleParts.append(log->sourceFile(index));
                    const QString haystack = needleParts.join(QLatin1Char(' '));
                    const bool matched = filter.searchMode == HciSearchMode::Regex
                        ? regex.match(haystack).hasMatch()
                        : haystack.toLower().contains(text);
                    if (!matched) {
                        continue;
                    }
                }
            }
        }
        ++(*matches);
        if (rows->size() >= maxRows) {
            continue;
        }
        if (!record.has_value()) {
            record = log->record(index);
            if (!record.has_value()) {
                continue;
            }
        }
        if (!decoded.has_value()) {
            decoded = decodePacket(record->payload);
        }
        HciRow row;
        row.index = index;
        row.timestampUs = record->timestampUs;
        row.unixTimestampUs = record->unixTimestampUs();
        row.direction = directionKey(directionOf(record->sent()));
        row.kind = kindText;
        row.length = int(record->includedLength);
        row.summary = decoded->summary;
        row.file = sourceFile(log, index);
        rows->append(row);
    }
    *truncated = *matches > rows->size();
    return true;
}

void failLoad(const std::shared_ptr<State> &state,
              const QString &path,
              quint64 generation,
              const QString &text)
{
    HciSnapshotPtr snapshot;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop || state->generation != generation) {
            return;
        }
        state->state = HciState::Error;
        state->path = path;
        state->error = text;
        state->log.reset();
        state->rows.clear();
        state->matches = 0;
        state->rowsTruncated = false;
        state->querying = false;
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);
}

void containBug(const std::shared_ptr<State> &state, const QString &reason)
{
    HciSnapshotPtr snapshot;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->error = messages::workerFailed(reason);
        state->state = HciState::Error;
        state->querying = false;
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);
}

bool parseProgress(const std::shared_ptr<State> &state,
                   quint64 generation,
                   int recordsSeen,
                   qint64 byteOffset)
{
    HciSnapshotPtr snapshot;
    bool superseded = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop || state->generation != generation) {
            return false;
        }
        state->progressRecords = recordsSeen;
        state->progressBytes = byteOffset;
        const auto now = std::chrono::steady_clock::now();
        const auto interval = std::chrono::milliseconds(std::max(state->options.progressIntervalMs, 0));
        const bool due = (now - state->lastProgress) >= interval;
        if (due) {
            state->lastProgress = now;
            snapshot = publishLocked(*state);
        }
        superseded = state->hasQueuedLoadLocked();
    }
    if (superseded) {
        return false;
    }
    if (snapshot != nullptr) {
        dispatch(state, snapshot, true);
    }
    return true;
}

void applyLoad(const std::shared_ptr<State> &state, const Command &command)
{
    const QString label = command.path;
    quint64 generation = 0;
    HciSnapshotPtr snapshot;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop) {
            return;
        }
        ++state->generation;
        generation = state->generation;
        state->state = HciState::Loading;
        state->path = label;
        state->fileSize = 0;
        state->log.reset();
        state->error.clear();
        state->rows.clear();
        state->matches = 0;
        state->rowsTruncated = false;
        state->querying = false;
        state->progressRecords = 0;
        state->progressBytes = 0;
        state->lastProgress = std::chrono::steady_clock::now();
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);

    if (state->port == nullptr) {
        failLoad(state, label, generation,
                 messages::workerFailed(QStringLiteral("没有文件端口")));
        return;
    }

    QStringList paths;
    if (command.folder) {
        QString error;
        paths = state->port->listFiles(label, &error);
        if (paths.isEmpty()) {
            failLoad(state, label, generation,
                     error.isEmpty() ? messages::folderEmpty(label) : error);
            return;
        }
    } else {
        paths.append(label);
    }

    QVector<qint64> sizes;
    qint64 totalSize = 0;
    QStringList loadErrors;
    for (const QString &path : paths) {
        const HciFileSize sizeResult = state->port->size(path);
        if (!sizeResult.ok) {
            loadErrors.append(sizeResult.error);
            continue;
        }
        if (sizeResult.size == 0) {
            loadErrors.append(messages::fileEmpty(path));
            continue;
        }
        if (sizeResult.size > state->options.maxFileBytes) {
            loadErrors.append(messages::fileTooLarge(path, sizeResult.size,
                                                     state->options.maxFileBytes));
            continue;
        }
        totalSize += sizeResult.size;
        sizes.append(sizeResult.size);
        if (!command.folder) {
            break;
        }
    }
    if (sizes.isEmpty()) {
        failLoad(state, label, generation,
                 loadErrors.isEmpty() ? messages::folderEmpty(label)
                                      : loadErrors.join(QStringLiteral("；")));
        return;
    }
    if (totalSize > state->options.maxFolderBytes) {
        failLoad(state, label, generation,
                 messages::folderTooLarge(totalSize, state->options.maxFolderBytes));
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop || state->generation != generation) {
            return;
        }
        state->fileSize = totalSize;
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);

    BtsnoopLog merged;
    int acceptedFiles = 0;
    qint64 handledBytes = 0;
    int handledRecords = 0;
    size_t sizeIndex = 0;
    for (const QString &path : paths) {
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->stop || state->generation != generation
                || state->hasQueuedLoadLocked()) {
                return;
            }
        }
        HciFileSize sizeResult = state->port->size(path);
        if (!sizeResult.ok || sizeResult.size == 0
            || sizeResult.size > state->options.maxFileBytes) {
            continue; // already recorded in loadErrors above
        }
        const qint64 fileSize = sizes.value(static_cast<int>(sizeIndex++), sizeResult.size);
        const HciFileRead readResult = state->port->read(path, state->options.maxFileBytes);
        if (!readResult.ok) {
            loadErrors.append(readResult.error);
            continue;
        }
        const int baseRecords = handledRecords;
        const qint64 baseBytes = handledBytes;
        BtsnoopParseResult parsed = parseBtsnoop(
            readResult.data,
            [state, generation, baseRecords, baseBytes](int recordsSeen, qint64 byteOffset) {
                return parseProgress(state, generation, baseRecords + recordsSeen,
                                     baseBytes + byteOffset);
            },
            state->options.progressEvery);
        if (parsed.cancelled) {
            return;
        }
        if (!parsed.ok) {
            loadErrors.append(QFileInfo(path).fileName() + QStringLiteral(": ")
                              + parsed.error);
            continue;
        }
        merged.appendLog(parsed.log, QFileInfo(path).fileName());
        handledBytes += fileSize;
        handledRecords += parsed.log.size();
        ++acceptedFiles;
    }
    if (merged.size() == 0) {
        failLoad(state, label, generation,
                 loadErrors.isEmpty() ? messages::folderEmpty(label)
                                      : loadErrors.join(QStringLiteral("；")));
        return;
    }

    auto log = std::make_shared<BtsnoopLog>(std::move(merged));
    QVector<HciRow> rows;
    int matches = 0;
    bool truncated = false;
    if (!selectRows(state, log, state->filter, generation, &rows, &matches, &truncated)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop || state->generation != generation) {
            return;
        }
        state->log = log;
        state->state = HciState::Ready;
        state->error = loadErrors.join(QStringLiteral("；"));
        if (state->error.isEmpty()) {
            state->error = log->error();
        } else if (!log->error().isEmpty()) {
            state->error += QStringLiteral("；") + log->error();
        }
        state->rows = rows;
        state->matches = matches;
        state->rowsTruncated = truncated;
        state->querying = false;
        state->progressRecords = log->size();
        state->progressBytes = totalSize;
        snapshot = publishLocked(*state);
    }
    dispatch(state, snapshot, false);
}

void applyFilter(const std::shared_ptr<State> &state, const HciFilter &filter)
{
    HciSnapshotPtr snapshot;
    std::shared_ptr<const BtsnoopLog> log;
    bool querying = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop) {
            return;
        }
        state->filter = filter;
        log = state->log;
        if (log == nullptr) {
            snapshot = publishLocked(*state);
        } else {
            state->querying = true;
            querying = true;
            snapshot = publishLocked(*state);
        }
    }
    dispatch(state, snapshot, false);
    if (!querying) {
        return;
    }
    quint64 generation = 0;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        generation = state->generation;
    }
    QVector<HciRow> rows;
    int matches = 0;
    bool truncated = false;
    if (!selectRows(state, log, filter, generation, &rows, &matches, &truncated)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop || state->generation != generation) {
            return;
        }
        if (state->filter != filter) {
            return; // a newer filter is queued and will publish its own result
        }
        state->rows = rows;
        state->matches = matches;
        state->rowsTruncated = truncated;
        state->querying = false;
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
            if (command.type == Command::Type::Load) {
                applyLoad(state, command);
            } else {
                applyFilter(state, command.filter);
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
            // One of each kind can be queued; reaching this means something
            // posted faster than the worker runs. Drop the oldest filter (it
            // is superseded anyway), otherwise refuse - never grow silently.
            auto filter = std::find_if(state->pending.begin(), state->pending.end(),
                                       [](const Command &queued) {
                                           return queued.type == Command::Type::Filter;
                                       });
            if (filter != state->pending.end()) {
                state->pending.erase(filter);
            } else {
                qWarning() << "hci worker: command queue is full, dropping one request";
                return;
            }
        }
        state->pending.erase(
            std::remove_if(state->pending.begin(), state->pending.end(),
                           [&command](const Command &queued) { return queued.type == command.type; }),
            state->pending.end());
        state->pending.push_back(std::move(command));
    }
    state->commandCv.notify_all();
}

HciRecordResult recordDetail(const std::shared_ptr<State> &state, int index)
{
    HciRecordResult result;
    if (index < 0) {
        result.status = HciRecordResult::Status::Invalid;
        result.error = QStringLiteral("a record index must be a non-negative int, got %1").arg(index);
        return result;
    }
    std::shared_ptr<const BtsnoopLog> log;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        log = state->log;
    }
    if (log == nullptr) {
        return result;
    }
    const auto record = log->record(index);
    if (!record.has_value()) {
        return result;
    }
    const DecodedPacket decoded = decodePacket(record->payload);
    HciRow row;
    row.index = index;
    row.timestampUs = record->timestampUs;
    row.unixTimestampUs = record->unixTimestampUs();
    row.direction = directionKey(directionOf(record->sent()));
    row.kind = kindKey(decoded.kind);
    row.length = int(record->includedLength);
    row.summary = decoded.summary;
    row.file = log->sourceFile(index);

    QVector<QPair<QString, QString>> fields = decoded.fields;
    fields.append(qMakePair(QStringLiteral("原始长度"),
                            QStringLiteral("%1 字节").arg(record->originalLength)));
    fields.append(qMakePair(QStringLiteral("包含长度"),
                            QStringLiteral("%1 字节").arg(record->includedLength)));
    fields.append(qMakePair(
        QStringLiteral("标志"),
        QStringLiteral("%1（%2，%3）")
            .arg(hexNumber(int(record->flags), 2),
                 record->sent() ? QStringLiteral("发送") : QStringLiteral("接收"),
                 record->commandOrEvent() ? QStringLiteral("命令/事件") : QStringLiteral("数据"))));
    fields.append(qMakePair(QStringLiteral("累计丢包"),
                            QString::number(record->cumulativeDrops)));
    fields.append(qMakePair(QStringLiteral("时间戳"),
                            QStringLiteral("%1 µs（自公元 0 年）").arg(record->timestampUs)));

    result.status = HciRecordResult::Status::Found;
    result.detail.row = row;
    result.detail.fields = fields;
    result.detail.hex = detailHex(record->payload);
    result.detail.payload = record->payload;
    return result;
}

} // namespace

HciRuntime::HciRuntime(std::shared_ptr<HciFilePort> port, HciRuntimeOptions options)
    : m_state(std::make_shared<HciRuntimeState>())
{
    m_state->port = std::move(port);
    m_state->options = options;
    m_state->options.maxFileBytes = std::max<qint64>(options.maxFileBytes, 1);
    m_state->options.maxRows = std::max(options.maxRows, 1);
    m_state->options.progressEvery = std::max(options.progressEvery, 1);
    m_state->options.progressIntervalMs = std::max(options.progressIntervalMs, 0);
    m_thread = std::thread([state = m_state]() { run(state); });
}

HciRuntime::~HciRuntime()
{
    if (!m_thread.joinable()) {
        return;
    }
    if (!stop(3.0)) {
        // The worker is still blocked in a file read; detaching is safe because
        // every thread function owns a shared reference to the state, not this.
        m_thread.detach();
    }
}

void HciRuntime::postLoad(const QString &path)
{
    Command command;
    command.type = Command::Type::Load;
    command.path = path;
    post(m_state, std::move(command));
}

void HciRuntime::postLoadFolder(const QString &directory)
{
    Command command;
    command.type = Command::Type::Load;
    command.path = directory;
    command.folder = true;
    post(m_state, std::move(command));
}

void HciRuntime::postFilter(const HciFilter &filter)
{
    Command command;
    command.type = Command::Type::Filter;
    command.filter = filter;
    post(m_state, std::move(command));
}

HciSnapshotPtr HciRuntime::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return buildSnapshotLocked(*m_state);
}

HciRecordResult HciRuntime::record(int index) const
{
    return recordDetail(m_state, index);
}

void HciRuntime::addListener(HciListener *listener)
{
    if (listener == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->listeners.push_back(listener);
}

void HciRuntime::removeListener(HciListener *listener)
{
    std::unique_lock<std::mutex> lock(m_state->mutex);
    const auto found = std::find(m_state->listeners.begin(), m_state->listeners.end(), listener);
    if (found != m_state->listeners.end()) {
        m_state->listeners.erase(found);
    }
    // Wait for a callback that already copied the listener list to finish; the
    // caller may destroy the listener as soon as this returns.
    m_state->idleCv.wait(lock, [this]() { return m_state->dispatching == 0; });
}

void HciRuntime::dropListeners()
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->listeners.clear();
}

bool HciRuntime::stop(double timeoutSeconds)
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

} // namespace egt::hci
