#include "tools/hci/application/HciApi.h"
#include "tools/hci/application/HciMessages.h"
#include "tools/hci/application/HciPorts.h"
#include "tools/hci/application/HciService.h"
#include "tools/hci/application/HciTypes.h"
#include "tools/hci/domain/Btsnoop.h"
#include "tools/hci/domain/Hci.h"
#include "tools/hci/infrastructure/FileSource.h"
#include "tools/hci/module.h"
#include "tools/hci/presentation/HciBridge.h"
#include "tools/hci/presentation/HciPane.h"

#include "platform/ServiceRegistry.h"

#include <QCoreApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QtTest>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>

using namespace egt::hci;

namespace {

constexpr qint64 kUnixTsUs = Q_INT64_C(1700000000123456);
const quint64 kRawTsUs = quint64(kUnixTsUs) + kYearZeroToUnixUs;

// ---- byte builders (mirror tests/support/btsnoop_builder.py) ---------------------

void appendU16(QByteArray &out, quint16 value)
{
    out.append(char(value & 0xFF));
    out.append(char((value >> 8) & 0xFF));
}

void appendU32(QByteArray &out, quint32 value)
{
    for (int shift = 24; shift >= 0; shift -= 8) {
        out.append(char((value >> shift) & 0xFF));
    }
}

void appendU64(QByteArray &out, quint64 value)
{
    for (int shift = 56; shift >= 0; shift -= 8) {
        out.append(char((value >> shift) & 0xFF));
    }
}

QByteArray fileHeader(quint32 version = kSupportedVersion, quint32 datalink = kDatalinkH4,
                      std::optional<quint64> isoTimeUs = std::nullopt)
{
    QByteArray out("btsnoop\0", 8);
    appendU32(out, version);
    appendU32(out, datalink);
    if (isoTimeUs.has_value()) {
        appendU64(out, *isoTimeUs);
    }
    return out;
}

QByteArray record(const QByteArray &packet, bool sent = false,
                  std::optional<bool> commandOrEvent = std::nullopt,
                  quint64 timestampUs = kRawTsUs, quint32 drops = 0,
                  std::optional<quint32> originalLength = std::nullopt,
                  std::optional<quint32> includedLength = std::nullopt,
                  quint32 extraFlags = 0)
{
    quint32 flags = sent ? kFlagSent : 0;
    const bool command = commandOrEvent.value_or(
        !packet.isEmpty() && (packet.at(0) == 0x01 || packet.at(0) == 0x04));
    if (command) {
        flags |= kFlagCommandOrEvent;
    }
    flags |= extraFlags;
    const quint32 original = originalLength.value_or(quint32(packet.size()));
    const quint32 included = includedLength.value_or(quint32(packet.size()));
    QByteArray out;
    appendU32(out, original);
    appendU32(out, included);
    appendU32(out, flags);
    appendU32(out, drops);
    appendU64(out, timestampUs);
    out.append(packet.left(included));
    return out;
}

QByteArray btsnoop(std::initializer_list<QByteArray> records, quint32 version = kSupportedVersion,
                   quint32 datalink = kDatalinkH4,
                   std::optional<quint64> isoTimeUs = std::nullopt)
{
    QByteArray out = fileHeader(version, datalink, isoTimeUs);
    for (const QByteArray &one : records) {
        out.append(one);
    }
    return out;
}

QByteArray command(int opcode, const QByteArray &params = {})
{
    QByteArray out;
    out.append(char(0x01));
    appendU16(out, quint16(opcode));
    out.append(char(params.size()));
    out.append(params);
    return out;
}

QByteArray hciEvent(int code, const QByteArray &params = {})
{
    QByteArray out;
    out.append(char(0x04));
    out.append(char(code));
    out.append(char(params.size()));
    out.append(params);
    return out;
}

QByteArray acl(int handle = 0x0040, const QByteArray &payload = {}, int cid = 0x0004,
               int pb = 2, int bc = 0)
{
    QByteArray l2cap;
    appendU16(l2cap, quint16(payload.size()));
    appendU16(l2cap, quint16(cid));
    l2cap.append(payload);
    QByteArray out;
    out.append(char(0x02));
    appendU16(out, quint16((handle & 0x0FFF) | ((pb & 0x3) << 12) | ((bc & 0x3) << 14)));
    appendU16(out, quint16(l2cap.size()));
    out.append(l2cap);
    return out;
}

QByteArray sco(int handle = 0x0040, const QByteArray &payload = {})
{
    QByteArray out;
    out.append(char(0x03));
    appendU16(out, quint16(handle & 0x0FFF));
    out.append(char(payload.size()));
    out.append(payload);
    return out;
}

QByteArray iso(int handle = 0x0040, const QByteArray &payload = {}, int pb = 0)
{
    QByteArray out;
    out.append(char(0x05));
    appendU16(out, quint16((handle & 0x0FFF) | ((pb & 0x3) << 12)));
    appendU16(out, quint16(payload.size()));
    out.append(payload);
    return out;
}

QByteArray commandComplete(int opcode, int status = 0, const QByteArray &returned = {},
                           int count = 1)
{
    QByteArray out;
    out.append(char(count));
    appendU16(out, quint16(opcode));
    out.append(char(status));
    out.append(returned);
    return out;
}

QByteArray commandStatus(int opcode, int status = 0, int count = 1)
{
    QByteArray out;
    out.append(char(status));
    out.append(char(count));
    appendU16(out, quint16(opcode));
    return out;
}

QByteArray disconnectComplete(int status = 0, int handle = 0x0040, int reason = 0x13)
{
    QByteArray out;
    out.append(char(status));
    appendU16(out, quint16(handle & 0x0FFF));
    out.append(char(reason));
    return out;
}

QByteArray connectionComplete(int status = 0, int handle = 0x0040,
                              const QByteArray &address = QByteArray("\x01\x02\x03\x04\x05\x06", 6))
{
    QByteArray out;
    out.append(char(status));
    appendU16(out, quint16(handle & 0x0FFF));
    out.append(address);
    out.append("\x01\x00", 2);
    return out;
}

QByteArray completedPackets(const QVector<QPair<int, int>> &pairs)
{
    QByteArray out;
    out.append(char(pairs.size()));
    for (const auto &pair : pairs) {
        appendU16(out, quint16(pair.first));
        appendU16(out, quint16(pair.second));
    }
    return out;
}

QByteArray leAdvertisingReport(const QByteArray &address = QByteArray("\x01\x02\x03\x04\x05\x06", 6),
                               int reports = 1, int addressType = 0)
{
    QByteArray one;
    one.append(char(0));
    one.append(char(addressType));
    one.append(address);
    one.append(char(0));
    one.append(char(0xC0));
    QByteArray out;
    out.append(char(0x02));
    out.append(char(reports));
    out.append(one);
    return out;
}

QByteArray leConnectionComplete(int status = 0, int handle = 0x0040)
{
    QByteArray out;
    out.append(char(0x01));
    out.append(char(status));
    appendU16(out, quint16(handle & 0x0FFF));
    out.append(char(0x01)); // role: peripheral
    out.append(char(0x00)); // peer address type
    out.append("\x0a\x0b\x0c\x0d\x0e\x0f", 6);
    return out;
}

QByteArray logThree()
{
    return btsnoop({record(command(0x0C03), true), record(hciEvent(0x0E, commandComplete(0x0C03))),
                    record(acl(0x0040, QByteArray("\x1b\x01", 2)))});
}

// ---- fixtures --------------------------------------------------------------------

bool waitUntil(const std::function<bool()> &predicate, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (predicate()) {
            return true;
        }
        QTest::qWait(5);
    }
    return predicate();
}

class FakeFilePort : public HciFilePort {
public:
    QHash<QString, QByteArray> files;
    QString readError;
    QString gatePath;
    std::mutex gateMutex;
    std::condition_variable gateCv;
    bool gateEnabled = false;
    bool gateOpen = false;
    QVector<QString> sizeCalls;
    QVector<QPair<QString, qint64>> readCalls;

    HciFileSize size(const QString &path) override
    {
        sizeCalls.append(path);
        HciFileSize result;
        if (!files.contains(path)) {
            result.error = messages::fileNotFound(path);
            return result;
        }
        result.ok = true;
        result.size = files.value(path).size();
        return result;
    }

    QStringList listFiles(const QString &directory, QString *error) override
    {
        Q_UNUSED(error);
        QStringList paths;
        for (auto it = files.cbegin(); it != files.cend(); ++it) {
            if (it.key().startsWith(directory)) {
                paths.append(it.key());
            }
        }
        paths.sort();
        return paths;
    }

    HciFileRead read(const QString &path, qint64 maxBytes) override
    {
        readCalls.append(qMakePair(path, maxBytes));
        if (gateEnabled && path == gatePath) {
            std::unique_lock<std::mutex> lock(gateMutex);
            gateCv.wait_for(lock, std::chrono::seconds(3), [this]() { return gateOpen; });
        }
        HciFileRead result;
        if (!readError.isEmpty()) {
            result.error = readError;
            return result;
        }
        if (!files.contains(path)) {
            result.error = messages::fileNotFound(path);
            return result;
        }
        const QByteArray data = files.value(path);
        if (data.size() > maxBytes) {
            result.error = messages::fileTooLarge(path, data.size(), maxBytes);
            return result;
        }
        result.ok = true;
        result.data = data;
        return result;
    }

    void openGate()
    {
        std::lock_guard<std::mutex> lock(gateMutex);
        gateOpen = true;
        gateCv.notify_all();
    }
};

class Recorder : public HciListener {
public:
    void onSnapshot(const HciSnapshotPtr &snapshot) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshots.append(snapshot);
    }

    void onProgress(const HciSnapshotPtr &snapshot) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_progress.append(snapshot);
    }

    int snapshotCount() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return int(m_snapshots.size());
    }

    int progressCount() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return int(m_progress.size());
    }

    HciSnapshotPtr lastSnapshot() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_snapshots.isEmpty() ? nullptr : m_snapshots.last();
    }

    HciSnapshotPtr lastProgress() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_progress.isEmpty() ? nullptr : m_progress.last();
    }

private:
    mutable std::mutex m_mutex;
    QVector<HciSnapshotPtr> m_snapshots;
    QVector<HciSnapshotPtr> m_progress;
};

HciRuntimeOptions makeOptions(qint64 maxFileBytes = kDefaultMaxFileBytes,
                              int maxRows = kMaxRows, int progressEvery = 2000,
                              int progressIntervalMs = 250)
{
    HciRuntimeOptions options;
    options.maxFileBytes = maxFileBytes;
    options.maxRows = maxRows;
    options.progressEvery = progressEvery;
    options.progressIntervalMs = progressIntervalMs;
    return options;
}

HciRow makeRow(int index, const QString &kind = QStringLiteral("command"),
               const QString &direction = QStringLiteral("sent"),
               const QString &summary = QStringLiteral("Reset（opcode 0x0c03，参数 0 字节）"),
               int length = 4, qint64 unixUs = kUnixTsUs)
{
    HciRow row;
    row.index = index;
    row.timestampUs = quint64(unixUs) + kYearZeroToUnixUs;
    row.unixTimestampUs = unixUs;
    row.direction = direction;
    row.kind = kind;
    row.length = length;
    row.summary = summary;
    return row;
}

HciDetail makeDetail(const HciRow &row, const QString &hex = QStringLiteral("01 03 0c 00"))
{
    HciDetail detail;
    detail.row = row;
    detail.fields = {
        {QStringLiteral("opcode"), QStringLiteral("0x0c03")},
        {QStringLiteral("命令"), QStringLiteral("Reset")},
        {QStringLiteral("标志"), QStringLiteral("0x03（发送，命令/事件）")},
    };
    detail.hex = hex;
    return detail;
}

std::shared_ptr<HciSnapshot> makeSnapshot(const QVector<HciRow> &rows,
                                          HciState state = HciState::Ready)
{
    auto snapshot = std::make_shared<HciSnapshot>();
    snapshot->revision = 1;
    snapshot->state = state;
    snapshot->total = int(rows.size());
    snapshot->matches = int(rows.size());
    snapshot->rows = rows;
    return snapshot;
}

class FakeHciApi : public HciApi {
public:
    QStringList requests;
    QStringList loads;
    QVector<HciFilter> filters;
    int shutdownCalls = 0;
    QString loadError;
    QString filterError;
    QString recordError;
    QHash<int, HciDetail> details;
    QVector<HciRow> allRows;
    HciSnapshotPtr current = std::make_shared<HciSnapshot>();
    QVector<HciListener *> listeners;

    void seedSnapshot(std::shared_ptr<HciSnapshot> snapshot, bool notify = true)
    {
        current = snapshot;
        if (notify) {
            for (HciListener *listener : listeners) {
                listener->onSnapshot(current);
            }
        }
    }

    void seedRows(const QVector<HciRow> &rows, bool notify = true)
    {
        allRows = rows;
        seedSnapshot(makeSnapshot(rows), notify);
    }

    void emitProgress(std::shared_ptr<HciSnapshot> snapshot)
    {
        current = snapshot;
        for (HciListener *listener : listeners) {
            listener->onProgress(current);
        }
    }

    bool load(const QString &path, QString *error) override
    {
        requests.append(QStringLiteral("load"));
        if (shutdownCalls > 0) {
            if (error != nullptr) {
                *error = messages::serviceClosed();
            }
            return false;
        }
        const QString trimmed = path.trimmed();
        if (trimmed.isEmpty()) {
            if (error != nullptr) {
                *error = messages::filePathRequired();
            }
            return false;
        }
        if (!loadError.isEmpty()) {
            if (error != nullptr) {
                *error = loadError;
            }
            return false;
        }
        loads.append(trimmed);
        return true;
    }

    bool loadFolder(const QString &directory, QString *error) override
    {
        requests.append(QStringLiteral("loadFolder"));
        if (shutdownCalls > 0) {
            if (error != nullptr) {
                *error = messages::serviceClosed();
            }
            return false;
        }
        if (!loadError.isEmpty()) {
            if (error != nullptr) {
                *error = loadError;
            }
            return false;
        }
        loads.append(directory);
        return true;
    }

    bool setFilter(const HciFilter &filter, QString *error) override
    {
        requests.append(QStringLiteral("set_filter"));
        if (shutdownCalls > 0) {
            if (error != nullptr) {
                *error = messages::serviceClosed();
            }
            return false;
        }
        if (!validateHciFilter(filter, error)) {
            return false;
        }
        if (!filterError.isEmpty()) {
            if (error != nullptr) {
                *error = filterError;
            }
            return false;
        }
        const HciFilter checked = trimmedHciFilter(filter);
        filters.append(checked);
        QVector<HciRow> matched;
        for (const HciRow &row : allRows) {
            if (!checked.directions.isEmpty() && !checked.directions.contains(row.direction)) {
                continue;
            }
            if (!checked.kinds.isEmpty() && !checked.kinds.contains(row.kind)) {
                continue;
            }
            if (!checked.text.isEmpty()
                && !row.summary.toLower().contains(checked.text.toLower())) {
                continue;
            }
            matched.append(row);
        }
        auto snapshot = makeSnapshot(matched, current->state);
        snapshot->path = current->path;
        snapshot->header = current->header;
        snapshot->error = current->error;
        snapshot->truncated = current->truncated;
        snapshot->total = current->total;
        snapshot->filter = checked;
        snapshot->matches = int(matched.size());
        seedSnapshot(snapshot);
        return true;
    }

    HciSnapshotPtr snapshot() const override { return current; }

    HciRecordResult record(int index) const override
    {
        HciRecordResult result;
        if (index < 0) {
            result.status = HciRecordResult::Status::Invalid;
            result.error = QStringLiteral("negative index");
            return result;
        }
        if (!recordError.isEmpty()) {
            result.status = HciRecordResult::Status::Invalid;
            result.error = recordError;
            return result;
        }
        if (details.contains(index)) {
            result.status = HciRecordResult::Status::Found;
            result.detail = details.value(index);
        }
        return result;
    }

    void subscribe(HciListener *listener) override
    {
        requests.append(QStringLiteral("subscribe"));
        if (shutdownCalls == 0) {
            listeners.append(listener);
        }
    }

    void unsubscribe(HciListener *listener) override
    {
        listeners.removeAll(listener);
    }

    void shutdown(double timeoutSeconds = 3.0) override
    {
        Q_UNUSED(timeoutSeconds);
        requests.append(QStringLiteral("shutdown"));
        ++shutdownCalls;
        listeners.clear();
    }
};

class Picker {
public:
    QStringList paths;
    bool throwError = false;

    QString next(QWidget *parent)
    {
        Q_UNUSED(parent);
        if (throwError) {
            throw std::runtime_error("no dialog available");
        }
        if (paths.isEmpty()) {
            return QString();
        }
        return paths.takeFirst();
    }
};

class PaneWire : public HciListener {
public:
    HciPane *pane = nullptr;

    void onSnapshot(const HciSnapshotPtr &snapshot) override
    {
        if (pane != nullptr) {
            pane->applySnapshot(snapshot);
        }
    }

    void onProgress(const HciSnapshotPtr &snapshot) override
    {
        if (pane != nullptr) {
            pane->applyProgress(snapshot);
        }
    }
};

struct PaneHarness {
    FakeHciApi api;
    Picker picker;
    PaneWire wire;
    HciPane *pane = nullptr;

    explicit PaneHarness(int maxRows = kMaxRows)
    {
        pane = new HciPane(&api, nullptr, maxRows,
                           [this](QWidget *parent) { return picker.next(parent); });
        wire.pane = pane;
        api.subscribe(&wire);
        pane->applySnapshot(api.snapshot());
    }

    ~PaneHarness()
    {
        api.unsubscribe(&wire);
        wire.pane = nullptr;
        delete pane;
        pane = nullptr;
    }

    PaneHarness(const PaneHarness &) = delete;
    PaneHarness &operator=(const PaneHarness &) = delete;
};

class FakeHost : public egt::IToolHost {
public:
    QVector<egt::PaneSpec> panes;
    QStringList errors;
    egt::ServiceRegistry registry;

    void addPane(const egt::PaneSpec &pane) override { panes.append(pane); }
    void removePane(const QString &) override {}
    void setPaneTitle(const QString &, const QString &) override {}
    void reportError(const QString &message) override { errors.append(message); }
    void log(const QString &) override {}
    QString workspace() const override { return QString(); }
    egt::ServiceRegistry &services() override { return registry; }
};

} // namespace

class TestHci : public QObject {
    Q_OBJECT
private slots:
    // ---- btsnoop domain ----------------------------------------------------------
    void btsnoopPlainHeader();
    void btsnoopOptionalIsoTime();
    void btsnoopOnlyIsoTime();
    void btsnoopUnknownDatalink();
    void btsnoopBadMagic();
    void btsnoopShortFile();
    void btsnoopBadVersion();
    void btsnoopRecordFields();
    void btsnoopStats();
    void btsnoopDamage();
    void btsnoopProgress();

    // ---- HCI decoder -------------------------------------------------------------
    void hciCommandKnown();
    void hciCommandUnknown();
    void hciCommandShort();
    void hciEventCommandComplete();
    void hciEventCommandStatus();
    void hciEventDisconnectAndConnection();
    void hciEventCompletedPackets();
    void hciEventUnknownAndShort();
    void hciLeMeta();
    void hciAcl();
    void hciScoIsoUnknown();
    void hciRobustnessSweep();
    void hciEveryTableEntryDecodable();

    // ---- file adapter ------------------------------------------------------------
    void fileSourceReadsAndRefuses();

    // ---- application service -----------------------------------------------------
    void serviceGoodFileBecomesReady();
    void serviceFileSizeAndHeader();
    void serviceMissingFile();
    void serviceOversizedNotRead();
    void serviceEmptyAndNotBtsnoop();
    void serviceReadFailure();
    void servicePortThrowIsContained();
    void serviceTruncatedLog();
    void serviceLoadReturnsBeforeRead();
    void serviceNewerLoadSupersedes();
    void serviceProgressReachesListener();
    void serviceRowsCapped();
    void serviceKindFilter();
    void serviceDirectionFilter();
    void serviceCombinedFilter();
    void serviceTextFilter();
    void serviceFilterBeforeLoad();
    void serviceInvalidFilters();
    void serviceRegexAndHexFilters();
    void serviceFolderLoadMergesFiles();
    void serviceDetail();
    void serviceDetailOutOfRange();
    void serviceHugeHexCapped();
    void serviceUnsubscribeStopsEvents();
    void serviceShutdownSemantics();
    void serviceEmptyPathRefused();

    // ---- presentation ------------------------------------------------------------
    void paneConstructionAndEmptyState();
    void paneOpening();
    void paneLoadErrors();
    void paneSnapshotSourceAndStats();
    void paneTableRows();
    void paneStatesAndNotices();
    void paneDetail();
    void paneFilters();
    void paneSearchDebounce();
    void paneExportsCsv();
    void paneClearFilter();
    void paneFilterErrors();
    void paneProgressKeepsRows();
    void bridgeFlushesAndOverflows();
    void bridgeStopStopsFlushing();
    void moduleActivateAddsPane();
};

// ---- btsnoop domain ---------------------------------------------------------------

void TestHci::btsnoopPlainHeader()
{
    const BtsnoopParseResult result =
        parseBtsnoop(btsnoop({record(command(0x0C03), false, std::nullopt, kRawTsUs)}));
    QVERIFY(result.ok);
    QVERIFY(result.error.isEmpty());
    const BtsnoopLog &log = result.log;
    QCOMPARE(log.size(), 1);
    QCOMPARE(log.header().version, 1u);
    QCOMPARE(log.header().datalink, 1002u);
    QVERIFY(log.header().isH4());
    QVERIFY(!log.header().isoTimestampUs.has_value());
    const auto parsedRecord = log.record(0);
    QVERIFY(parsedRecord.has_value());
    QCOMPARE(parsedRecord->index, 0);
    QCOMPARE(parsedRecord->originalLength, quint32(4));
    QCOMPARE(parsedRecord->includedLength, quint32(4));
    QCOMPARE(parsedRecord->packetType().value_or(0), quint8(0x01));
    QCOMPARE(parsedRecord->cumulativeDrops, 0u);
    QCOMPARE(parsedRecord->timestampUs, kRawTsUs);
    QCOMPARE(parsedRecord->unixTimestampUs(), kUnixTsUs);
    QCOMPARE(parsedRecord->payload, command(0x0C03));
}

void TestHci::btsnoopOptionalIsoTime()
{
    const quint64 iso = kYearZeroToUnixUs + 1234567;
    const QByteArray data = btsnoop({record(command(0x0C03))}, 1, 1002, iso);
    const BtsnoopParseResult result = parseBtsnoop(data);
    QVERIFY(result.ok);
    QCOMPARE(result.log.header().isoTimestampUs.value_or(0), iso);
    QCOMPARE(result.log.header().isoTimestampUnixUs().value_or(-1), Q_INT64_C(1234567));
    QCOMPARE(result.log.size(), 1);
}

void TestHci::btsnoopOnlyIsoTime()
{
    const quint64 iso = kYearZeroToUnixUs + 77;
    const BtsnoopParseResult result = parseBtsnoop(fileHeader(1, 1002, iso));
    QVERIFY(result.ok);
    QCOMPARE(result.log.header().isoTimestampUs.value_or(0), iso);
    QCOMPARE(result.log.size(), 0);
    QVERIFY(result.error.isEmpty());
}

void TestHci::btsnoopUnknownDatalink()
{
    const QByteArray data = btsnoop({record(command(0x0C03))}, 1, 1001);
    const BtsnoopParseResult result = parseBtsnoop(data);
    QVERIFY(result.ok);
    QCOMPARE(result.log.header().datalink, 1001u);
    QVERIFY(!result.log.header().isH4());
    QVERIFY(result.log.header().datalinkText().contains(QStringLiteral("未知链路类型")));
    QCOMPARE(result.log.size(), 1);
}

void TestHci::btsnoopBadMagic()
{
    const QByteArray data = QByteArray("not-btsn") + fileHeader().mid(8);
    const BtsnoopParseResult result = parseBtsnoop(data);
    QVERIFY(!result.ok);
    QVERIFY(result.error.contains(QStringLiteral("不是 btsnoop 文件")));
}

void TestHci::btsnoopShortFile()
{
    const BtsnoopParseResult result = parseBtsnoop(QByteArray("btsnoop"));
    QVERIFY(!result.ok);
    QVERIFY(result.error.contains(QStringLiteral("文件太短")));
}

void TestHci::btsnoopBadVersion()
{
    const BtsnoopParseResult result = parseBtsnoop(btsnoop({}, 2));
    QVERIFY(!result.ok);
    QVERIFY(result.error.contains(QStringLiteral("不支持的 btsnoop 版本 2")));
}

void TestHci::btsnoopRecordFields()
{
    const QByteArray reset = command(0x0C03);
    const QByteArray aclPacket = acl(0x0040, QByteArray("\x1b\x01", 2));
    const BtsnoopParseResult result = parseBtsnoop(
        btsnoop({record(reset, true, true), record(aclPacket, false, false, kRawTsUs, 0,
                                                    std::nullopt, std::nullopt, 0x80),
                 record(QByteArray())}));
    QVERIFY(result.ok);
    const BtsnoopLog &log = result.log;
    QCOMPARE(log.size(), 3);
    QVERIFY(log.record(0)->sent());
    QVERIFY(log.record(0)->commandOrEvent());
    QVERIFY(!log.record(1)->sent());
    QVERIFY(!log.record(1)->commandOrEvent());
    QVERIFY((log.record(1)->flags & 0x80) != 0);
    QCOMPARE(log.record(0)->payload, reset);
    QCOMPARE(log.record(1)->payload, aclPacket);
    QVERIFY(!log.record(2)->packetType().has_value());
    QCOMPARE(log.record(2)->includedLength, 0u);
    QVERIFY(!log.record(99).has_value());
    QVERIFY(!log.record(-1).has_value());
}

void TestHci::btsnoopStats()
{
    const QByteArray data = btsnoop(
        {record(command(0x0C03), false, std::nullopt, kRawTsUs),
         record(hciEvent(0x0E, commandComplete(0x0C03)), true, std::nullopt, kRawTsUs + 1000),
         record(acl(0x0040, QByteArray("\x1b\x01", 2)), false, std::nullopt, kRawTsUs + 2000),
         record(sco(0x0040, QByteArray(8, '\0')), false, std::nullopt, kRawTsUs + 3000),
         record(iso(0x0040, QByteArray(4, '\0')), false, std::nullopt, kRawTsUs + 4000),
         record(QByteArray("\x09unknown"), false, std::nullopt, kRawTsUs + 5000)});
    const BtsnoopParseResult result = parseBtsnoop(data);
    QVERIFY(result.ok);
    const BtsnoopStats &stats = result.log.stats();
    QCOMPARE(stats.total, 6);
    QCOMPARE(stats.commands, 1);
    QCOMPARE(stats.events, 1);
    QCOMPARE(stats.acl, 1);
    QCOMPARE(stats.sco, 1);
    QCOMPARE(stats.iso, 1);
    QCOMPARE(stats.unknown, 1);
    QCOMPARE(stats.firstTimestampUs.value_or(0), kUnixTsUs);
    QCOMPARE(stats.lastTimestampUs.value_or(0), kUnixTsUs + 5000);

    const BtsnoopParseResult drops = parseBtsnoop(
        btsnoop({record(command(0x0C03), false, std::nullopt, kRawTsUs, 0),
                 record(hciEvent(0x0E, commandComplete(0x0C03)), false, std::nullopt, kRawTsUs, 5),
                 record(acl(0x0040, QByteArray("\x1b\x01", 2)), false, std::nullopt, kRawTsUs, 3)}));
    QCOMPARE(drops.log.stats().drops, 5u);

    const BtsnoopParseResult empty = parseBtsnoop(fileHeader());
    QVERIFY(empty.ok);
    QCOMPARE(empty.log.stats().total, 0);
    QVERIFY(!empty.log.stats().firstTimestampUs.has_value());
    QVERIFY(!empty.log.stats().lastTimestampUs.has_value());
}

void TestHci::btsnoopDamage()
{
    const QByteArray full =
        btsnoop({record(command(0x0C03)), record(hciEvent(0x0E, commandComplete(0x0C03)))});
    const QByteArray cut = full.left(full.size() - 3);
    const BtsnoopParseResult truncated = parseBtsnoop(cut);
    QVERIFY(truncated.ok);
    QCOMPARE(truncated.log.size(), 1);
    QVERIFY(truncated.log.truncated());
    QVERIFY(truncated.error.contains(QStringLiteral("第 1 条记录不完整")));
    QVERIFY(truncated.error.contains(QStringLiteral("只剩")));

    const BtsnoopParseResult shortHeader = parseBtsnoop(fileHeader() + QByteArray(10, '\0'));
    QVERIFY(shortHeader.ok);
    QCOMPARE(shortHeader.log.size(), 0);
    QVERIFY(shortHeader.error.contains(QStringLiteral("第 0 条记录不完整")));

    QByteArray includedOverOriginal;
    appendU32(includedOverOriginal, 10);
    appendU32(includedOverOriginal, 20);
    appendU32(includedOverOriginal, 0);
    appendU32(includedOverOriginal, 0);
    appendU64(includedOverOriginal, kRawTsUs);
    const BtsnoopParseResult badLengths =
        parseBtsnoop(fileHeader() + includedOverOriginal + QByteArray(20, '\0'));
    QVERIFY(badLengths.ok);
    QCOMPARE(badLengths.log.size(), 0);
    QVERIFY(badLengths.error.contains(QStringLiteral("included_length=20")));
    QVERIFY(badLengths.error.contains(QStringLiteral("original_length=10")));

    QByteArray tooLong;
    appendU32(tooLong, quint32(kMaxRecordBytes) + 1);
    appendU32(tooLong, 0);
    appendU32(tooLong, 0);
    appendU32(tooLong, 0);
    appendU64(tooLong, kRawTsUs);
    const BtsnoopParseResult huge = parseBtsnoop(fileHeader() + tooLong);
    QVERIFY(huge.ok);
    QVERIFY(huge.error.contains(QStringLiteral("超过上限")));

    const BtsnoopParseResult flags = parseBtsnoop(
        btsnoop({record(command(0x0C03), false, std::nullopt, kRawTsUs, 0, std::nullopt,
                         std::nullopt, 0x80)}));
    QVERIFY(flags.ok);
    QCOMPARE(flags.log.size(), 1);

    const BtsnoopParseResult eight = parseBtsnoop(fileHeader() + QByteArray(8, '\0'));
    QVERIFY(eight.ok);
    QVERIFY(!eight.log.header().isoTimestampUs.has_value());
    QVERIFY(!eight.error.isEmpty());
}

void TestHci::btsnoopProgress()
{
    const QByteArray data = btsnoop(
        {record(command(0x0C03)), record(hciEvent(0x0E, commandComplete(0x0C03))),
         record(acl(0x0040, QByteArray("\x1b\x01", 2)))});
    QVector<QPair<int, qint64>> calls;
    const BtsnoopParseResult result =
        parseBtsnoop(data,
                     [&calls](int records, qint64 offset) {
                         calls.append(qMakePair(records, offset));
                         return true;
                     },
                     1);
    QVERIFY(result.ok);
    QCOMPARE(calls.size(), 3);
    QCOMPARE(calls.at(0).first, 1);
    QCOMPARE(calls.at(1).first, 2);
    QCOMPARE(calls.at(2).first, 3);
    for (const auto &call : calls) {
        QVERIFY(call.second > kFileHeaderBytes);
    }

    int zeroCalls = 0;
    parseBtsnoop(
        btsnoop({record(command(0x0C03))}),
        [&zeroCalls](int, qint64) {
            ++zeroCalls;
            return true;
        },
        0);
    QCOMPARE(zeroCalls, 1);

    const BtsnoopParseResult cancelled =
        parseBtsnoop(data, [](int, qint64) { return false; }, 1);
    QVERIFY(cancelled.ok);
    QVERIFY(cancelled.cancelled);
    QCOMPARE(cancelled.log.size(), 1);
}

// ---- HCI decoder ------------------------------------------------------------------

void TestHci::hciCommandKnown()
{
    const DecodedPacket decoded = decodePacket(command(0x0C03));
    QVERIFY(decoded.kind == PacketKind::Command);
    QCOMPARE(decoded.opcode.value_or(-1), 0x0C03);
    QVERIFY(decoded.summary.contains(QStringLiteral("Reset")));
    QVERIFY(decoded.summary.contains(QStringLiteral("0x0c03")));
    QHash<QString, QString> fields;
    for (const auto &field : decoded.fields) {
        fields.insert(field.first, field.second);
    }
    QCOMPARE(fields.value(QStringLiteral("OGF")), QStringLiteral("0x03"));
    QCOMPARE(fields.value(QStringLiteral("OCF")), QStringLiteral("0x003"));
    QCOMPARE(fields.value(QStringLiteral("命令")), QStringLiteral("Reset"));
    QCOMPARE(fields.value(QStringLiteral("参数")), QStringLiteral("（空）"));
}

void TestHci::hciCommandUnknown()
{
    const DecodedPacket decoded = decodePacket(command(0xFC01, QByteArray("\xaa\xbb", 2)));
    QVERIFY(decoded.kind == PacketKind::Command);
    QVERIFY(decoded.summary.contains(QStringLiteral("OGF 0x3f OCF 0x001")));
    QHash<QString, QString> fields;
    for (const auto &field : decoded.fields) {
        fields.insert(field.first, field.second);
    }
    QCOMPARE(fields.value(QStringLiteral("命令")), QStringLiteral("未知"));
    QCOMPARE(fields.value(QStringLiteral("参数")), QStringLiteral("aa bb"));
}

void TestHci::hciCommandShort()
{
    const DecodedPacket shortParams = decodePacket(QByteArray("\x01\x03\x0c\x04\x00", 5));
    QVERIFY(shortParams.summary.contains(QStringLiteral("参数不完整")));
    QVERIFY(shortParams.summary.contains(QStringLiteral("声明 4 字节，实际 1 字节")));

    const DecodedPacket tooShort = decodePacket(QByteArray("\x01\x03", 2));
    QVERIFY(tooShort.kind == PacketKind::Command);
    QVERIFY(tooShort.summary.contains(QStringLiteral("太短")));
}

void TestHci::hciEventCommandComplete()
{
    const DecodedPacket decoded =
        decodePacket(hciEvent(0x0E, commandComplete(0x0C03, 0)));
    QVERIFY(decoded.kind == PacketKind::Event);
    QCOMPARE(decoded.eventCode.value_or(-1), 0x0E);
    QCOMPARE(decoded.opcode.value_or(-1), 0x0C03);
    QCOMPARE(decoded.status.value_or(-1), 0);
    QVERIFY(decoded.summary.contains(QStringLiteral("Command Complete")));
    QVERIFY(decoded.summary.contains(QStringLiteral("成功")));
    QVERIFY(decoded.summary.contains(QStringLiteral("Reset")));
    QHash<QString, QString> fields;
    for (const auto &field : decoded.fields) {
        fields.insert(field.first, field.second);
    }
    QCOMPARE(fields.value(QStringLiteral("状态")), QStringLiteral("成功（0x00）"));

    const DecodedPacket failure =
        decodePacket(hciEvent(0x0E, commandComplete(0x200C, 0x0C)));
    QCOMPARE(failure.status.value_or(-1), 0x0C);
    QVERIFY(failure.summary.contains(QStringLiteral("0x0c")));
}

void TestHci::hciEventCommandStatus()
{
    const DecodedPacket decoded =
        decodePacket(hciEvent(0x0F, commandStatus(0x200C, 0x01)));
    QCOMPARE(decoded.eventCode.value_or(-1), 0x0F);
    QCOMPARE(decoded.status.value_or(-1), 0x01);
    QCOMPARE(decoded.opcode.value_or(-1), 0x200C);
    QVERIFY(decoded.summary.contains(QStringLiteral("Command Status")));
    QVERIFY(decoded.summary.contains(QStringLiteral("Unknown HCI Command")));
}

void TestHci::hciEventDisconnectAndConnection()
{
    const DecodedPacket disconnect =
        decodePacket(hciEvent(0x05, disconnectComplete(0, 0x0042, 0x13)));
    QVERIFY(disconnect.summary.contains(QStringLiteral("handle 0x0042")));
    QVERIFY(disconnect.summary.contains(
        QStringLiteral("Connection Terminated due to Low Resources")));

    const DecodedPacket connection =
        decodePacket(hciEvent(0x03, connectionComplete()));
    QCOMPARE(connection.address, QStringLiteral("06:05:04:03:02:01"));
    QCOMPARE(connection.status.value_or(-1), 0);
    QVERIFY(connection.summary.contains(QStringLiteral("06:05:04:03:02:01")));
}

void TestHci::hciEventCompletedPackets()
{
    const DecodedPacket decoded = decodePacket(
        hciEvent(0x13, completedPackets({{0x0040, 3}, {0x0041, 1}})));
    QVERIFY(decoded.summary.contains(QStringLiteral("handle 0x0040 × 3")));
    QVERIFY(decoded.summary.contains(QStringLiteral("handle 0x0041 × 1")));
}

void TestHci::hciEventUnknownAndShort()
{
    const DecodedPacket unknown = decodePacket(hciEvent(0x7F, QByteArray(1, '\0')));
    QCOMPARE(unknown.eventCode.value_or(-1), 0x7F);
    QVERIFY(unknown.summary.contains(QStringLiteral("未知事件 0x7f")));

    const DecodedPacket tooShort = decodePacket(QByteArray("\x04", 1));
    QVERIFY(tooShort.kind == PacketKind::Event);
    QVERIFY(tooShort.summary.contains(QStringLiteral("太短")));
}

void TestHci::hciLeMeta()
{
    const DecodedPacket advertising = decodePacket(
        hciEvent(0x3E, leAdvertisingReport(QByteArray("\x01\x02\x03\x04\x05\x06", 6), 2)));
    QCOMPARE(advertising.subevent.value_or(-1), 0x02);
    QVERIFY(advertising.summary.contains(QStringLiteral("LE Advertising Report")));
    QCOMPARE(advertising.address, QStringLiteral("06:05:04:03:02:01"));
    QVERIFY(advertising.summary.contains(QStringLiteral("广播 2 个")));

    const DecodedPacket connection =
        decodePacket(hciEvent(0x3E, leConnectionComplete(0, 0x0044)));
    QCOMPARE(connection.subevent.value_or(-1), 0x01);
    QCOMPARE(connection.status.value_or(-1), 0);
    QVERIFY(connection.summary.contains(QStringLiteral("LE Connection Complete")));
    QCOMPARE(connection.address, QStringLiteral("0F:0E:0D:0C:0B:0A"));
    QVERIFY(connection.summary.contains(QStringLiteral("handle 0x0044")));

    const DecodedPacket unknown =
        decodePacket(hciEvent(0x3E, QByteArray("\x7f\x00", 2)));
    QCOMPARE(unknown.subevent.value_or(-1), 0x7F);
    QVERIFY(unknown.summary.contains(QStringLiteral("未知子事件 0x7f")));

    const DecodedPacket missing = decodePacket(hciEvent(0x3E));
    QVERIFY(missing.summary.contains(QStringLiteral("缺少子事件码")));
}

void TestHci::hciAcl()
{
    const DecodedPacket decoded =
        decodePacket(acl(0x0040, QByteArray("\x1b\x01", 2), 0x0004, 2));
    QVERIFY(decoded.kind == PacketKind::Acl);
    QVERIFY(decoded.summary.contains(QStringLiteral("handle 0x0040")));
    QVERIFY(decoded.summary.contains(QStringLiteral("PB 2")));
    QVERIFY(decoded.summary.contains(QStringLiteral("CID 0x0004")));
    QVERIFY(decoded.summary.contains(QStringLiteral("ATT")));
    QHash<QString, QString> fields;
    for (const auto &field : decoded.fields) {
        fields.insert(field.first, field.second);
    }
    QCOMPARE(fields.value(QStringLiteral("L2CAP 长度")), QStringLiteral("2"));
    QCOMPARE(fields.value(QStringLiteral("L2CAP payload")), QStringLiteral("1b 01"));

    const DecodedPacket noL2cap =
        decodePacket(QByteArray("\x02\x40\x00\x02\x00\xaa\xbb", 7));
    QVERIFY(noL2cap.summary.contains(QStringLiteral("不足 L2CAP 头")));

    const DecodedPacket tooShort = decodePacket(QByteArray("\x02\x40", 2));
    QVERIFY(tooShort.kind == PacketKind::Acl);
    QVERIFY(tooShort.summary.contains(QStringLiteral("太短")));
}

void TestHci::hciScoIsoUnknown()
{
    const DecodedPacket scoPacket =
        decodePacket(sco(0x0041, QByteArray(12, '\0')));
    QVERIFY(scoPacket.kind == PacketKind::Sco);
    QVERIFY(scoPacket.summary.contains(QStringLiteral("handle 0x0041")));
    QVERIFY(scoPacket.summary.contains(QStringLiteral("12 字节")));

    const DecodedPacket isoPacket =
        decodePacket(iso(0x0042, QByteArray(20, '\0'), 1));
    QVERIFY(isoPacket.kind == PacketKind::Iso);
    QVERIFY(isoPacket.summary.contains(QStringLiteral("handle 0x0042")));
    QVERIFY(isoPacket.summary.contains(QStringLiteral("PB 1")));
    QVERIFY(isoPacket.summary.contains(QStringLiteral("20 字节")));

    const DecodedPacket unknown = decodePacket(QByteArray("\x09\x01\x02", 3));
    QVERIFY(unknown.kind == PacketKind::Unknown);
    QVERIFY(unknown.summary.contains(QStringLiteral("未知 H4 包类型 0x09")));

    const DecodedPacket empty = decodePacket(QByteArray());
    QVERIFY(empty.kind == PacketKind::Unknown);
    QVERIFY(empty.summary.contains(QStringLiteral("空记录")));
}

void TestHci::hciRobustnessSweep()
{
    for (int packetType = 0; packetType < 32; ++packetType) {
        for (int length = 0; length < 8; ++length) {
            QByteArray packet;
            packet.append(char(packetType));
            packet.append(QByteArray(length, '\0'));
            const DecodedPacket decoded = decodePacket(packet);
            Q_UNUSED(decoded);
        }
    }
}

void TestHci::hciEveryTableEntryDecodable()
{
    for (auto it = commandNames().cbegin(); it != commandNames().cend(); ++it) {
        const DecodedPacket decoded = decodePacket(command(it.key()));
        QCOMPARE(decoded.opcode.value_or(-1), it.key());
    }
    for (auto it = eventNames().cbegin(); it != eventNames().cend(); ++it) {
        const DecodedPacket decoded = decodePacket(hciEvent(it.key()));
        QCOMPARE(decoded.eventCode.value_or(-1), it.key());
    }
    for (auto it = leSubeventNames().cbegin(); it != leSubeventNames().cend(); ++it) {
        const DecodedPacket decoded =
            decodePacket(hciEvent(0x3E, QByteArray(1, char(it.key()))));
        QCOMPARE(decoded.subevent.value_or(-1), it.key());
    }
    QCOMPARE(statusText(0x00), QStringLiteral("成功（0x00）"));
    QVERIFY(statusText(0x08).contains(QStringLiteral("Connection Timeout")));
    QCOMPARE(statusText(0x1F), QStringLiteral("未知状态 0x1f"));
    QVERIFY(kindOf(0x01) == PacketKind::Command);
    QVERIFY(kindOf(0x02) == PacketKind::Acl);
    QVERIFY(kindOf(0x03) == PacketKind::Sco);
    QVERIFY(kindOf(0x04) == PacketKind::Event);
    QVERIFY(kindOf(0x05) == PacketKind::Iso);
    QVERIFY(kindOf(std::nullopt) == PacketKind::Unknown);
    QVERIFY(kindOf(0x7F) == PacketKind::Unknown);
}

// ---- file adapter -----------------------------------------------------------------

void TestHci::fileSourceReadsAndRefuses()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("x.log"));
    const QByteArray data("btsnoop\0payload", 15);
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(data), qint64(data.size()));
    }
    FileSource source;
    const HciFileSize size = source.size(path);
    QVERIFY(size.ok);
    QCOMPARE(size.size, qint64(data.size()));

    const HciFileRead read = source.read(path, 1024);
    QVERIFY(read.ok);
    QCOMPARE(read.data, data);

    const HciFileRead tooLarge = source.read(path, 2);
    QVERIFY(!tooLarge.ok);
    QVERIFY(tooLarge.error.contains(QStringLiteral("太大")));

    const HciFileSize missing = source.size(dir.filePath(QStringLiteral("nope.log")));
    QVERIFY(!missing.ok);
    QVERIFY(missing.error.contains(QStringLiteral("找不到日志文件")));

    const HciFileSize directory = source.size(dir.path());
    QVERIFY(!directory.ok);
    QVERIFY(directory.error.contains(QStringLiteral("不是普通文件")));

    const QString emptyPath = dir.filePath(QStringLiteral("empty.log"));
    {
        QFile file(emptyPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
    }
    const HciFileRead empty = source.read(emptyPath, 8);
    QVERIFY(empty.ok);
    QVERIFY(empty.data.isEmpty());
}

// ---- application service ----------------------------------------------------------

void TestHci::serviceGoodFileBecomesReady()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    HciService service(port);
    Recorder recorder;
    service.subscribe(&recorder);
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    const HciSnapshotPtr snapshot = service.snapshot();
    QCOMPARE(snapshot->path, QStringLiteral("log.btsnoop"));
    QCOMPARE(snapshot->total, 3);
    QCOMPARE(snapshot->commands, 1);
    QCOMPARE(snapshot->events, 1);
    QCOMPARE(snapshot->acl, 1);
    QCOMPARE(snapshot->rows.size(), 3);
    QVERIFY(snapshot->rows.at(0).summary.startsWith(QStringLiteral("Reset")));
    QVERIFY(snapshot->error.isEmpty());
    QVERIFY(!snapshot->loading);
    QVERIFY(recorder.snapshotCount() > 0);
}

void TestHci::serviceFileSizeAndHeader()
{
    auto port = std::make_shared<FakeFilePort>();
    const QByteArray data = logThree();
    port->files.insert(QStringLiteral("log.btsnoop"), data);
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    const HciSnapshotPtr snapshot = service.snapshot();
    QCOMPARE(snapshot->fileSize, qint64(data.size()));
    QVERIFY(snapshot->header.has_value());
    QVERIFY(snapshot->header->isH4());
    QCOMPARE(port->readCalls.size(), 1);
    QCOMPARE(port->readCalls.first().first, QStringLiteral("log.btsnoop"));
    QCOMPARE(port->readCalls.first().second, kDefaultMaxFileBytes);
}

void TestHci::serviceMissingFile()
{
    auto port = std::make_shared<FakeFilePort>();
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("missing.log"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Error; }));
    const HciSnapshotPtr snapshot = service.snapshot();
    QVERIFY(snapshot->error.contains(QStringLiteral("找不到日志文件")));
    QVERIFY(snapshot->rows.isEmpty());
}

void TestHci::serviceOversizedNotRead()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("big.log"), QByteArray(10, 'x'));
    HciService service(port, makeOptions(5));
    QString error;
    QVERIFY(service.load(QStringLiteral("big.log"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Error; }));
    QVERIFY(port->readCalls.isEmpty());
    QVERIFY(service.snapshot()->error.contains(QStringLiteral("太大")));
}

void TestHci::serviceEmptyAndNotBtsnoop()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("empty.log"), QByteArray());
    port->files.insert(QStringLiteral("not.log"), QByteArray("nope", 4) + QByteArray("nope", 4)
                                                     + QByteArray("nope", 4)
                                                     + QByteArray("nope", 4));
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("empty.log"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Error; }));
    QVERIFY(service.snapshot()->error.contains(QStringLiteral("空的")));

    QVERIFY(service.load(QStringLiteral("not.log"), &error));
    QVERIFY(waitUntil([&]() {
        return service.snapshot()->state == HciState::Error
            && service.snapshot()->path == QStringLiteral("not.log");
    }));
    QVERIFY(service.snapshot()->error.contains(QStringLiteral("不是 btsnoop 文件")));
}

void TestHci::serviceReadFailure()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    port->readError = QStringLiteral("disk gone");
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Error; }));
    QVERIFY(service.snapshot()->error.contains(QStringLiteral("disk gone")));
}

void TestHci::servicePortThrowIsContained()
{
    class ThrowingPort : public HciFilePort {
    public:
        HciFileSize size(const QString &) override
        {
            throw std::runtime_error("port exploded");
        }
        HciFileRead read(const QString &, qint64) override { return {}; }
        QStringList listFiles(const QString &, QString *) override { return {}; }
    };
    HciService service(std::make_shared<ThrowingPort>());
    QString error;
    QVERIFY(service.load(QStringLiteral("x.log"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Error; }));
    QVERIFY(service.snapshot()->error.contains(QStringLiteral("HCI 日志处理失败")));
    QVERIFY(service.snapshot()->error.contains(QStringLiteral("port exploded")));
    // The worker survived the exception: a second request still runs.
    QVERIFY(service.load(QStringLiteral("y.log"), &error));
    QVERIFY(waitUntil([&]() {
        return service.snapshot()->state == HciState::Error
            && service.snapshot()->path == QStringLiteral("y.log");
    }));
}

void TestHci::serviceTruncatedLog()
{
    auto port = std::make_shared<FakeFilePort>();
    const QByteArray full = logThree();
    port->files.insert(QStringLiteral("cut.log"), full.left(full.size() - 4));
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("cut.log"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    const HciSnapshotPtr snapshot = service.snapshot();
    QVERIFY(snapshot->truncated);
    QCOMPARE(snapshot->total, 2);
    QCOMPARE(snapshot->rows.size(), 2);
    QVERIFY(snapshot->error.contains(QStringLiteral("第 2 条记录不完整")));
}

void TestHci::serviceLoadReturnsBeforeRead()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    port->gateEnabled = true;
    port->gatePath = QStringLiteral("log.btsnoop");
    HciService service(port);
    QElapsedTimer timer;
    timer.start();
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(timer.elapsed() < 1000);
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Loading; }));
    QVERIFY(service.snapshot()->loading);
    port->openGate();
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
}

void TestHci::serviceNewerLoadSupersedes()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("first.log"),
                       btsnoop({record(command(0x0C03), false, std::nullopt, kRawTsUs, 9)}));
    port->files.insert(QStringLiteral("second.log"),
                       btsnoop({record(hciEvent(0x0E, commandComplete(0x0C03)))}));
    port->gateEnabled = true;
    port->gatePath = QStringLiteral("first.log");
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("first.log"), &error));
    QVERIFY(waitUntil([&]() {
        return service.snapshot()->state == HciState::Loading
            && service.snapshot()->path == QStringLiteral("first.log");
    }));
    QVERIFY(service.load(QStringLiteral("second.log"), &error));
    port->openGate();
    QVERIFY(waitUntil([&]() {
        return service.snapshot()->state == HciState::Ready
            && service.snapshot()->path == QStringLiteral("second.log");
    }));
    const HciSnapshotPtr snapshot = service.snapshot();
    QCOMPARE(snapshot->events, 1);
    QCOMPARE(snapshot->commands, 0);
}

void TestHci::serviceProgressReachesListener()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    HciService service(port, makeOptions(kDefaultMaxFileBytes, kMaxRows, 1, 0));
    Recorder recorder;
    service.subscribe(&recorder);
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    QVERIFY(waitUntil([&]() { return recorder.progressCount() > 0; }));
    QVERIFY(recorder.lastProgress()->progressRecords >= 1);
}

void TestHci::serviceRowsCapped()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    HciService service(port, makeOptions(kDefaultMaxFileBytes, 2));
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    const HciSnapshotPtr snapshot = service.snapshot();
    QCOMPARE(snapshot->matches, 3);
    QCOMPARE(snapshot->rows.size(), 2);
    QVERIFY(snapshot->rowsTruncated);
}

void TestHci::serviceKindFilter()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    HciFilter filter;
    filter.kinds.insert(QStringLiteral("event"));
    QVERIFY(service.setFilter(filter, &error));
    QVERIFY(waitUntil([&]() {
        const HciSnapshotPtr snapshot = service.snapshot();
        return snapshot->filter == filter && !snapshot->querying;
    }));
    const HciSnapshotPtr snapshot = service.snapshot();
    QCOMPARE(snapshot->matches, 1);
    QCOMPARE(snapshot->rows.size(), 1);
    QCOMPARE(snapshot->rows.at(0).kind, QStringLiteral("event"));
}

void TestHci::serviceDirectionFilter()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    HciFilter filter;
    filter.directions.insert(QStringLiteral("sent"));
    QVERIFY(service.setFilter(filter, &error));
    QVERIFY(waitUntil([&]() {
        const HciSnapshotPtr snapshot = service.snapshot();
        return snapshot->filter == filter && !snapshot->querying;
    }));
    QCOMPARE(service.snapshot()->matches, 1);
    QCOMPARE(service.snapshot()->rows.at(0).direction, QStringLiteral("sent"));
}

void TestHci::serviceCombinedFilter()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    HciFilter filter;
    filter.kinds.insert(QStringLiteral("event"));
    filter.directions.insert(QStringLiteral("sent"));
    QVERIFY(service.setFilter(filter, &error));
    QVERIFY(waitUntil([&]() {
        const HciSnapshotPtr snapshot = service.snapshot();
        return snapshot->filter == filter && !snapshot->querying;
    }));
    QCOMPARE(service.snapshot()->matches, 0);
}

void TestHci::serviceTextFilter()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    HciFilter filter;
    filter.text = QStringLiteral("reset");
    QVERIFY(service.setFilter(filter, &error));
    QVERIFY(waitUntil([&]() {
        const HciSnapshotPtr snapshot = service.snapshot();
        return snapshot->filter == filter && !snapshot->querying;
    }));
    QCOMPARE(service.snapshot()->matches, 2);
    for (const HciRow &row : service.snapshot()->rows) {
        QVERIFY(row.summary.contains(QStringLiteral("Reset")));
    }

    auto secondPort = std::make_shared<FakeFilePort>();
    secondPort->files.insert(
        QStringLiteral("log.btsnoop"),
        btsnoop({record(command(0x0C03)),
                 record(hciEvent(0x03, connectionComplete(0, 0x0040,
                                                       QByteArray("\x01\x02\x03\x04\x05\x06", 6))))}));
    HciService second(secondPort);
    QVERIFY(second.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return second.snapshot()->state == HciState::Ready; }));
    HciFilter opcodeFilter;
    opcodeFilter.text = QStringLiteral("0x0c03");
    QVERIFY(second.setFilter(opcodeFilter, &error));
    QVERIFY(waitUntil([&]() {
        const HciSnapshotPtr snapshot = second.snapshot();
        return snapshot->filter == opcodeFilter && !snapshot->querying;
    }));
    QCOMPARE(second.snapshot()->matches, 1);

    HciFilter addressFilter;
    addressFilter.text = QStringLiteral("06:05:04");
    QVERIFY(second.setFilter(addressFilter, &error));
    QVERIFY(waitUntil([&]() {
        const HciSnapshotPtr snapshot = second.snapshot();
        return snapshot->filter == addressFilter && !snapshot->querying;
    }));
    QCOMPARE(second.snapshot()->matches, 1);
    QCOMPARE(second.snapshot()->rows.at(0).kind, QStringLiteral("event"));
}

void TestHci::serviceFilterBeforeLoad()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    HciService service(port);
    HciFilter filter;
    filter.kinds.insert(QStringLiteral("acl"));
    QString error;
    QVERIFY(service.setFilter(filter, &error));
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    const HciSnapshotPtr snapshot = service.snapshot();
    QCOMPARE(snapshot->filter, filter);
    QCOMPARE(snapshot->matches, 1);
    QCOMPARE(snapshot->rows.at(0).kind, QStringLiteral("acl"));
}

void TestHci::serviceInvalidFilters()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    HciService service(port);
    QString error;
    HciFilter badKind;
    badKind.kinds.insert(QStringLiteral("nope"));
    QVERIFY(!service.setFilter(badKind, &error));
    QVERIFY(!error.isEmpty());
    HciFilter badDirection;
    badDirection.directions.insert(QStringLiteral("sideways"));
    QVERIFY(!service.setFilter(badDirection, &error));
    QVERIFY(!error.isEmpty());
    HciFilter longText;
    longText.text = QString(201, QLatin1Char('x'));
    QVERIFY(!service.setFilter(longText, &error));
    QVERIFY(error.contains(QStringLiteral("筛选文字太长")));

    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    HciFilter good;
    good.kinds.insert(QStringLiteral("event"));
    QVERIFY(service.setFilter(good, &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->matches == 1; }));
    QVERIFY(!service.setFilter(badKind, &error));
    QCOMPARE(service.snapshot()->filter.kinds, QSet<QString>{QStringLiteral("event")});
}

void TestHci::serviceDetail()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    const HciRecordResult result = service.record(0);
    QVERIFY(result.status == HciRecordResult::Status::Found);
    QCOMPARE(result.detail.row.index, 0);
    QVERIFY(result.detail.row.summary.startsWith(QStringLiteral("Reset")));
    QHash<QString, QString> fields;
    for (const auto &field : result.detail.fields) {
        fields.insert(field.first, field.second);
    }
    QCOMPARE(fields.value(QStringLiteral("opcode")), QStringLiteral("0x0c03"));
    QCOMPARE(fields.value(QStringLiteral("命令")), QStringLiteral("Reset"));
    QVERIFY(fields.value(QStringLiteral("标志")).startsWith(QStringLiteral("0x03")));
    QCOMPARE(result.detail.hex, QStringLiteral("01 03 0c 00"));
}

void TestHci::serviceDetailOutOfRange()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    QVERIFY(service.record(99).status == HciRecordResult::Status::Missing);
    const HciRecordResult negative = service.record(-1);
    QVERIFY(negative.status == HciRecordResult::Status::Invalid);
    QVERIFY(!negative.error.isEmpty());

    auto emptyPort = std::make_shared<FakeFilePort>();
    HciService empty(emptyPort);
    QVERIFY(empty.record(0).status == HciRecordResult::Status::Missing);
}

void TestHci::serviceHugeHexCapped()
{
    QByteArray packet;
    packet.append(char(0x09));
    packet.append(QByteArray(70000, '\0'));
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("big.log"), btsnoop({record(packet)}));
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("big.log"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    const HciRecordResult result = service.record(0);
    QVERIFY(result.status == HciRecordResult::Status::Found);
    QVERIFY(result.detail.hex.contains(
        QStringLiteral("只显示前 65536 字节，共 70001 字节")));
    QVERIFY(result.detail.hex.split(QLatin1Char(' ')).size() < 70001);
}

void TestHci::serviceUnsubscribeStopsEvents()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("first.log"),
                       btsnoop({record(command(0x0C03))}));
    port->files.insert(QStringLiteral("second.log"),
                       btsnoop({record(hciEvent(0x0E, commandComplete(0x0C03)))}));
    HciService service(port);
    Recorder recorder;
    service.subscribe(&recorder);
    QString error;
    QVERIFY(service.load(QStringLiteral("first.log"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    QVERIFY(waitUntil([&]() {
        const HciSnapshotPtr last = recorder.lastSnapshot();
        return last != nullptr && last->state == HciState::Ready;
    }));
    service.unsubscribe(&recorder);
    const int seen = recorder.snapshotCount();
    QVERIFY(service.load(QStringLiteral("second.log"), &error));
    QVERIFY(waitUntil([&]() {
        return service.snapshot()->state == HciState::Ready
            && service.snapshot()->path == QStringLiteral("second.log");
    }));
    QCOMPARE(recorder.snapshotCount(), seen);
}

void TestHci::serviceShutdownSemantics()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("log.btsnoop"), logThree());
    HciService service(port);
    QString error;
    QVERIFY(service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    service.shutdown();
    QVERIFY(!service.load(QStringLiteral("log.btsnoop"), &error));
    QVERIFY(error.contains(QStringLiteral("已关闭")));
    HciFilter filter;
    QVERIFY(!service.setFilter(filter, &error));
    QCOMPARE(service.snapshot()->total, 3);
    service.shutdown(); // idempotent
}

void TestHci::serviceEmptyPathRefused()
{
    auto port = std::make_shared<FakeFilePort>();
    HciService service(port);
    QString error;
    QVERIFY(!service.load(QStringLiteral("   "), &error));
    QVERIFY(error.contains(QStringLiteral("不能为空")));
    QVERIFY(service.snapshot()->state == HciState::Idle);
}

// ---- presentation -----------------------------------------------------------------

void TestHci::serviceRegexAndHexFilters()
{
    auto port = std::make_shared<FakeFilePort>();
    const QString path = QStringLiteral("log.btsnoop");
    port->files.insert(path, logThree());
    HciService service(port);
    QString error;
    QVERIFY(service.load(path, &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    HciFilter regex;
    regex.searchMode = HciSearchMode::Regex;
    regex.text = QStringLiteral("Command Complete");
    QVERIFY(service.setFilter(regex, &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->matches == 1; }));
    QCOMPARE(service.snapshot()->rows.first().kind, QStringLiteral("event"));

    HciFilter hex;
    hex.searchMode = HciSearchMode::Hex;
    hex.text = QStringLiteral("1b 01");
    QVERIFY(service.setFilter(hex, &error));
    QVERIFY(waitUntil([&]() {
        const auto snapshot = service.snapshot();
        return !snapshot->rows.isEmpty()
            && snapshot->rows.first().kind == QStringLiteral("acl");
    }));
    service.shutdown();
}

void TestHci::serviceFolderLoadMergesFiles()
{
    auto port = std::make_shared<FakeFilePort>();
    port->files.insert(QStringLiteral("/logs/a.log"),
                       btsnoop({record(command(0x0C03), true)}));
    port->files.insert(QStringLiteral("/logs/b.log"),
                       btsnoop({record(hciEvent(0x0E, commandComplete(0x0C03)))}));
    HciService service(port);
    QString error;
    QVERIFY(service.loadFolder(QStringLiteral("/logs"), &error));
    QVERIFY(waitUntil([&]() { return service.snapshot()->state == HciState::Ready; }));
    const HciSnapshotPtr snapshot = service.snapshot();
    QCOMPARE(snapshot->total, 2);
    QCOMPARE(snapshot->rows.size(), 2);
    QCOMPARE(snapshot->rows.at(0).file, QStringLiteral("a.log"));
    QCOMPARE(snapshot->rows.at(1).file, QStringLiteral("b.log"));
    QCOMPARE(snapshot->path, QStringLiteral("/logs"));
    service.shutdown();
}

void TestHci::paneConstructionAndEmptyState()
{
    PaneHarness harness;
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("btsnoop")));
    QCOMPARE(harness.pane->table()->rowCount(), 0);
    QVERIFY(harness.pane->snapshot() != nullptr);
    QVERIFY(!harness.api.requests.contains(QStringLiteral("load")));
    QVERIFY(harness.api.loads.isEmpty());
    QVERIFY(harness.pane->filterFromBar().isEmpty());
}

void TestHci::paneOpening()
{
    PaneHarness harness;
    harness.picker.paths.append(QStringLiteral("/tmp/logs/btsnoop_hci.log"));
    QTest::mouseClick(harness.pane->openButton(), Qt::LeftButton);
    QCOMPARE(harness.api.loads, QStringList{QStringLiteral("/tmp/logs/btsnoop_hci.log")});
    harness.picker.paths.append(QString());
    QTest::mouseClick(harness.pane->openButton(), Qt::LeftButton);
    QCOMPARE(harness.api.loads.size(), 1);
}

void TestHci::paneLoadErrors()
{
    PaneHarness harness;
    harness.api.loadError = QStringLiteral("日志文件太大：/x（9 字节，上限 4 字节）");
    harness.picker.paths.append(QStringLiteral("/x"));
    QTest::mouseClick(harness.pane->openButton(), Qt::LeftButton);
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("日志文件太大")));

    harness.picker.throwError = true;
    QTest::mouseClick(harness.pane->openButton(), Qt::LeftButton);
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("打开日志失败")));
}

void TestHci::paneSnapshotSourceAndStats()
{
    PaneHarness harness;
    const QVector<HciRow> rows = {
        makeRow(0, QStringLiteral("command"), QStringLiteral("sent")),
        makeRow(1, QStringLiteral("event"), QStringLiteral("received"),
                QStringLiteral("Command Complete（事件 0x0e）")),
        makeRow(2, QStringLiteral("acl"), QStringLiteral("received"),
                QStringLiteral("handle 0x0040 · L2CAP CID 0x0004"), 6),
    };
    auto snapshot = makeSnapshot(rows);
    snapshot->path = QStringLiteral("/tmp/logs/btsnoop_hci.log");
    BtsnoopHeader header;
    header.version = 1;
    header.datalink = 1002;
    snapshot->header = header;
    snapshot->commands = 1;
    snapshot->events = 1;
    snapshot->acl = 1;
    snapshot->drops = 2;
    snapshot->fileSize = 1234;
    snapshot->firstTimestampUs = kUnixTsUs;
    snapshot->lastTimestampUs = kUnixTsUs + 5000;
    harness.api.seedSnapshot(snapshot);

    QCOMPARE(harness.pane->sourceLabel()->text(), QStringLiteral("btsnoop_hci.log"));
    QCOMPARE(harness.pane->sourceLabel()->toolTip(),
             QStringLiteral("/tmp/logs/btsnoop_hci.log"));
    QVERIFY(harness.pane->formatLabel()->text().contains(QStringLiteral("HCI UART H4")));
    const QString stats = harness.pane->statsLabel()->text();
    QVERIFY(stats.contains(QStringLiteral("记录 3")));
    QVERIFY(stats.contains(QStringLiteral("命令 1")));
    QVERIFY(stats.contains(QStringLiteral("事件 1")));
    QVERIFY(stats.contains(QStringLiteral("ACL 1")));
    QVERIFY(stats.contains(QStringLiteral("丢包 2")));
    QVERIFY(harness.pane->timeLabel()->text().contains(QStringLiteral("时间")));

    snapshot->header = BtsnoopHeader{1, 1001, std::nullopt};
    harness.api.seedSnapshot(snapshot);
    QVERIFY(harness.pane->formatLabel()->text().contains(QStringLiteral("未知链路类型")));

    snapshot->header = BtsnoopHeader{1, 1002, kYearZeroToUnixUs};
    harness.api.seedSnapshot(snapshot);
    QVERIFY(harness.pane->formatLabel()->text().contains(QStringLiteral("文件头时间")));
}

void TestHci::paneTableRows()
{
    PaneHarness harness;
    const QVector<HciRow> rows = {
        makeRow(0, QStringLiteral("command"), QStringLiteral("sent"),
                QStringLiteral("Reset（opcode 0x0c03）")),
        makeRow(1, QStringLiteral("event"), QStringLiteral("received"),
                QStringLiteral("Command Complete（事件 0x0e）")),
        makeRow(2, QStringLiteral("acl"), QStringLiteral("received"),
                QStringLiteral("handle 0x0040 · L2CAP CID 0x0004"), 6),
    };
    harness.api.seedRows(rows);
    QTableWidget *table = harness.pane->table();
    QCOMPARE(table->rowCount(), 3);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("0"));
    QCOMPARE(table->item(1, 0)->text(), QStringLiteral("1"));
    QCOMPARE(table->item(2, 0)->text(), QStringLiteral("2"));
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("发送"));
    QCOMPARE(table->item(1, 2)->text(), QStringLiteral("接收"));
    QCOMPARE(table->item(0, 3)->text(), QStringLiteral("命令"));
    QCOMPARE(table->item(2, 3)->text(), QStringLiteral("ACL"));
    QCOMPARE(table->item(0, 4)->text(), QStringLiteral("4"));
    QCOMPARE(table->item(1, 6)->text(), rows.at(1).summary);
    QVERIFY(table->item(0, 1)->text().contains(formatTimeUs(kUnixTsUs)));
}

void TestHci::paneStatesAndNotices()
{
    PaneHarness harness;
    auto errorSnapshot = makeSnapshot({}, HciState::Error);
    errorSnapshot->error = QStringLiteral("不是 btsnoop 文件");
    errorSnapshot->path = QStringLiteral("/x");
    harness.api.seedSnapshot(errorSnapshot);
    QCOMPARE(harness.pane->messageText(), QStringLiteral("不是 btsnoop 文件"));

    auto loading = makeSnapshot({}, HciState::Loading);
    loading->path = QStringLiteral("/x.log");
    loading->loading = true;
    loading->progressRecords = 7;
    loading->progressBytes = 99;
    harness.api.emitProgress(loading);
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("正在读取")));
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("已解析 7 条")));

    auto truncated = makeSnapshot({makeRow(0)});
    truncated->path = QStringLiteral("/x.log");
    truncated->truncated = true;
    truncated->error = QStringLiteral("第 1 条记录不完整（文件偏移 40）");
    harness.api.seedSnapshot(truncated);
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("被截断")));
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("第 1 条记录不完整")));

    auto moreMatches = makeSnapshot({makeRow(0), makeRow(1)});
    moreMatches->matches = 10;
    moreMatches->rowsTruncated = true;
    harness.api.seedSnapshot(moreMatches);
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("共 10 条记录")));
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("只显示前 2 行（已截断）")));

    auto empty = makeSnapshot({});
    empty->path = QStringLiteral("/x.log");
    harness.api.seedSnapshot(empty);
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("没有记录")));

    auto noMatch = makeSnapshot({});
    noMatch->path = QStringLiteral("/x.log");
    noMatch->total = 3;
    noMatch->filter.kinds.insert(QStringLiteral("sco"));
    noMatch->matches = 0;
    harness.api.seedSnapshot(noMatch);
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("没有匹配的记录")));

    harness.pane->showOverflow(3);
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("丢弃 3 条刷新")));
}

void TestHci::paneDetail()
{
    PaneHarness harness;
    const QVector<HciRow> rows = {makeRow(0), makeRow(1), makeRow(2)};
    harness.api.seedRows(rows);
    harness.api.details.insert(0, makeDetail(rows.at(0), QStringLiteral("01 03 0c 00")));
    harness.pane->table()->selectRow(0);
    const QString text = harness.pane->detailText();
    QVERIFY(text.contains(QStringLiteral("序号: 0")));
    QVERIFY(text.contains(QStringLiteral("方向: 发送（主机 → 控制器）")));
    QVERIFY(text.contains(QStringLiteral("opcode: 0x0c03")));
    QVERIFY(text.contains(QStringLiteral("01 03 0c 00")));
    QVERIFY(text.contains(formatDatetimeUs(kUnixTsUs)));

    harness.api.details.clear();
    harness.pane->table()->selectRow(1);
    QVERIFY(harness.pane->detailText().contains(QStringLiteral("已不在当前日志里")));

    harness.api.recordError = QStringLiteral("decoder exploded");
    harness.pane->table()->selectRow(2);
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("显示选中记录失败")));

    const HciDetail detail = makeDetail(makeRow(4));
    const QString described = describeDetail(detail);
    QVERIFY(described.contains(QStringLiteral("序号: 4")));
    QVERIFY(described.contains(QStringLiteral("命令: Reset")));
    QVERIFY(described.contains(QStringLiteral("原始 hex:")));
}

void TestHci::paneFilters()
{
    PaneHarness harness;
    const QVector<HciRow> rows = {
        makeRow(0, QStringLiteral("command"), QStringLiteral("sent"),
                QStringLiteral("Reset（opcode 0x0c03）")),
        makeRow(1, QStringLiteral("event"), QStringLiteral("received"),
                QStringLiteral("Command Complete（事件 0x0e）")),
        makeRow(2, QStringLiteral("acl"), QStringLiteral("received"),
                QStringLiteral("handle 0x0040 · L2CAP CID 0x0004"), 6),
    };
    harness.api.seedRows(rows);

    for (const QString &kind : {QStringLiteral("event"), QStringLiteral("acl"),
                                QStringLiteral("sco"), QStringLiteral("iso"),
                                QStringLiteral("unknown")}) {
        harness.pane->kindBox(kind)->setChecked(false);
    }
    QVERIFY(!harness.api.filters.isEmpty());
    QCOMPARE(harness.api.filters.last().kinds, QSet<QString>{QStringLiteral("command")});
    QCOMPARE(harness.pane->table()->rowCount(), 1);
    QCOMPARE(harness.pane->table()->item(0, 3)->text(), QStringLiteral("命令"));

    harness.pane->kindBox(QStringLiteral("event"))->setChecked(false);
    harness.pane->kindBox(QStringLiteral("event"))->setChecked(true);
    for (const QString &kind : {QStringLiteral("acl"), QStringLiteral("sco"),
                                QStringLiteral("iso"), QStringLiteral("unknown")}) {
        harness.pane->kindBox(kind)->setChecked(true);
    }
    QVERIFY(harness.api.filters.last().kinds.isEmpty());

    harness.pane->directionCombo()->setCurrentIndex(1);
    QCOMPARE(harness.api.filters.last().directions, QSet<QString>{QStringLiteral("sent")});
    QCOMPARE(harness.pane->table()->rowCount(), 1);
}

void TestHci::paneExportsCsv()
{
    PaneHarness harness;
    HciRow row = makeRow(3, QStringLiteral("acl"), QStringLiteral("received"),
                         QStringLiteral("handle 0x0040 · L2CAP CID 0x0004"));
    row.file = QStringLiteral("btsnoop_1.log");
    harness.api.seedRows({row});
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("export.csv"));
    QString error;
    QVERIFY(harness.pane->exportCsv(path, &error));
    QVERIFY(error.isEmpty());
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray data = file.readAll();
    QVERIFY(data.startsWith("\xEF\xBB\xBF"));
    QVERIFY(data.contains("btsnoop_1.log"));
    QVERIFY(data.contains("handle 0x0040"));
    QVERIFY(QString::fromUtf8(data).contains(QStringLiteral("文件")));
}

void TestHci::paneSearchDebounce()
{
    PaneHarness harness;
    const QVector<HciRow> rows = {
        makeRow(0, QStringLiteral("command"), QStringLiteral("sent"),
                QStringLiteral("Reset（opcode 0x0c03）")),
        makeRow(1, QStringLiteral("event"), QStringLiteral("received"),
                QStringLiteral("Command Complete（事件 0x0e）")),
        makeRow(2, QStringLiteral("acl"), QStringLiteral("received"),
                QStringLiteral("handle 0x0040 · L2CAP CID 0x0004"), 6),
    };
    harness.api.seedRows(rows);
    harness.pane->searchEdit()->setText(QStringLiteral("Command Complete"));
    QVERIFY(waitUntil([&]() {
        return !harness.api.filters.isEmpty()
            && harness.api.filters.last().text == QStringLiteral("Command Complete");
    }));
    QCOMPARE(harness.pane->table()->rowCount(), 1);
    QCOMPARE(harness.pane->table()->item(0, 3)->text(), QStringLiteral("事件"));
}

void TestHci::paneClearFilter()
{
    PaneHarness harness;
    const QVector<HciRow> rows = {
        makeRow(0, QStringLiteral("command"), QStringLiteral("sent"),
                QStringLiteral("Reset（opcode 0x0c03）")),
        makeRow(1, QStringLiteral("event"), QStringLiteral("received"),
                QStringLiteral("Command Complete（事件 0x0e）")),
        makeRow(2, QStringLiteral("acl"), QStringLiteral("received"),
                QStringLiteral("handle 0x0040 · L2CAP CID 0x0004"), 6),
    };
    harness.api.seedRows(rows);
    harness.pane->kindBox(QStringLiteral("command"))->setChecked(false);
    harness.pane->searchEdit()->setText(QStringLiteral("Reset"));
    QVERIFY(waitUntil([&]() {
        return !harness.api.filters.isEmpty()
            && harness.api.filters.last().text == QStringLiteral("Reset");
    }));
    QTest::mouseClick(harness.pane->clearFilterButton(), Qt::LeftButton);
    QVERIFY(!harness.api.filters.isEmpty());
    QVERIFY(harness.api.filters.last().isEmpty());
    for (const QString &kind : {QStringLiteral("command"), QStringLiteral("event"),
                                QStringLiteral("acl"), QStringLiteral("sco"),
                                QStringLiteral("iso"), QStringLiteral("unknown")}) {
        QVERIFY(harness.pane->kindBox(kind)->isChecked());
    }
    QVERIFY(harness.pane->searchEdit()->text().isEmpty());
    QCOMPARE(harness.pane->table()->rowCount(), 3);
}

void TestHci::paneFilterErrors()
{
    PaneHarness harness;
    harness.api.seedRows({makeRow(0)});
    harness.api.filterError = QStringLiteral("筛选文字太长");
    harness.pane->kindBox(QStringLiteral("event"))->setChecked(false);
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("筛选失败")));

    harness.api.shutdown();
    harness.pane->directionCombo()->setCurrentIndex(1);
    QVERIFY(harness.pane->messageText().contains(QStringLiteral("筛选失败")));
}

void TestHci::paneProgressKeepsRows()
{
    PaneHarness harness;
    harness.api.seedRows({makeRow(0), makeRow(1), makeRow(2)});
    auto loading = makeSnapshot({makeRow(0), makeRow(1), makeRow(2)}, HciState::Loading);
    loading->loading = true;
    loading->progressRecords = 3;
    harness.api.emitProgress(loading);
    QCOMPARE(harness.pane->table()->rowCount(), 3);
}

void TestHci::bridgeFlushesAndOverflows()
{
    HciBridge bridge(nullptr, 2, 20);
    int snapshots = 0;
    int progress = 0;
    int overflow = 0;
    bridge.setSnapshotHandler([&snapshots](const HciSnapshotPtr &) { ++snapshots; });
    bridge.setProgressHandler([&progress](const HciSnapshotPtr &) { ++progress; });
    bridge.setOverflowHandler([&overflow](int dropped) { overflow += dropped; });

    bridge.onSnapshot(makeSnapshot({makeRow(0)}));
    bridge.onProgress(makeSnapshot({makeRow(1)}, HciState::Loading));
    bridge.onSnapshot(makeSnapshot({makeRow(2)}));
    QCOMPARE(bridge.pending(), 2);
    QCOMPARE(bridge.dropped(), 1);

    bridge.start();
    QVERIFY(waitUntil([&]() { return snapshots == 2 && overflow == 1; }));
    QCOMPARE(progress, 0);
    bridge.stop();
}

void TestHci::bridgeStopStopsFlushing()
{
    HciBridge bridge(nullptr, 8, 10);
    int snapshots = 0;
    bridge.setSnapshotHandler([&snapshots](const HciSnapshotPtr &) { ++snapshots; });
    bridge.onSnapshot(makeSnapshot({makeRow(0)}));
    bridge.stop();
    QTest::qWait(80);
    QCOMPARE(snapshots, 0);
    QCOMPARE(bridge.pending(), 1);
}

void TestHci::moduleActivateAddsPane()
{
    std::unique_ptr<egt::IToolModule> module = egt::createHciModule();
    QVERIFY(module != nullptr);
    QCOMPARE(module->id(), QStringLiteral("hci"));
    QCOMPARE(module->title(), QStringLiteral("HCI 日志"));

    FakeHost host;
    module->activate(host);
    QCOMPARE(host.panes.size(), 1);
    QCOMPARE(host.panes.first().id, QStringLiteral("hci.main"));
    QCOMPARE(host.panes.first().title, QStringLiteral("HCI 日志"));
    QWidget *widget = host.panes.first().create(nullptr);
    QVERIFY(widget != nullptr);
    QVERIFY(qobject_cast<HciPane *>(widget) != nullptr);
    module->deactivate();
    module->deactivate();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    module->activate(host);
    QCOMPARE(host.panes.size(), 2);
    module->deactivate();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

QTEST_MAIN(TestHci)
#include "tst_hci.moc"
