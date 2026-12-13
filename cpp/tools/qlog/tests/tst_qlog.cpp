#include "platform/ServiceRegistry.h"
#include "tools/qlog/application/QlogApi.h"
#include "tools/qlog/application/QlogMessages.h"
#include "tools/qlog/application/QlogRuntime.h"
#include "tools/qlog/application/QlogService.h"
#include "tools/qlog/application/QlogTypes.h"
#include "tools/qlog/domain/QlogDictionary.h"
#include "tools/qlog/domain/QlogFieldDecoder.h"
#include "tools/qlog/domain/QlogFormatter.h"
#include "tools/qlog/domain/QlogProtocol.h"
#include "tools/qlog/domain/QlogScanner.h"
#include "tools/qlog/domain/QlogStreamParser.h"
#include "tools/qlog/infrastructure/DictionaryLoader.h"
#include "tools/qlog/infrastructure/ElfDictionary.h"
#include "tools/qlog/infrastructure/FileSource.h"
#include "tools/qlog/module.h"
#include "tools/qlog/presentation/QlogBridge.h"
#include "tools/qlog/presentation/QlogPane.h"

#include <QApplication>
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
#include <QTest>

#include <QtEndian>

#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>

using namespace egt::qlog;

namespace {

constexpr quint32 kQlogAddress = 0x8000;

// ---- little-endian builders ------------------------------------------------------------

void appendU16(QByteArray &out, quint16 value)
{
    out.append(char(value & 0xFF));
    out.append(char((value >> 8) & 0xFF));
}

void appendU32(QByteArray &out, quint32 value)
{
    for (int shift = 0; shift < 32; shift += 8) {
        out.append(char((value >> shift) & 0xFF));
    }
}

void appendU64(QByteArray &out, quint64 value)
{
    for (int shift = 0; shift < 64; shift += 8) {
        out.append(char((value >> shift) & 0xFF));
    }
}

QByteArray argI32(qint32 value)
{
    QByteArray out;
    appendU32(out, quint32(value));
    return out;
}

QByteArray argU32(quint32 value)
{
    QByteArray out;
    appendU32(out, value);
    return out;
}

QByteArray argI64(qint64 value)
{
    QByteArray out;
    appendU64(out, quint64(value));
    return out;
}

QByteArray argU64(quint64 value)
{
    QByteArray out;
    appendU64(out, value);
    return out;
}

QByteArray argF64(double value)
{
    quint64 bits = 0;
    std::memcpy(&bits, &value, sizeof(double));
    QByteArray out;
    appendU64(out, bits);
    return out;
}

QByteArray argStr(const QByteArray &text)
{
    QByteArray out;
    out.append(char(text.size() & 0xFF));
    out.append(text);
    return out;
}

QByteArray concat(std::initializer_list<QByteArray> parts)
{
    QByteArray out;
    for (const QByteArray &part : parts) {
        out.append(part);
    }
    return out;
}

QByteArray frame(Severity severity, quint32 id, const QByteArray &args,
                 std::optional<quint64> timestamp = std::nullopt,
                 const ProtocolConfig &config = ProtocolConfig{})
{
    return encodeFrame(severity, id, args, timestamp, config);
}

QByteArray frames(std::initializer_list<QByteArray> list)
{
    QByteArray out;
    for (const QByteArray &one : list) {
        out.append(one);
    }
    return out;
}

// ---- synthetic ELF with a .qlog_str section ---------------------------------------------

const QByteArray kElfMagic("\x7f" "ELF", 4);

struct ElfSymbolSpec {
    QByteArray name;
    quint64 value = 0;
    quint64 size = 0;
    quint8 info = 0;
    quint16 section = 0;
};

struct QlogElfOptions {
    int bits = 32;
    quint16 type = 2; // ET_EXEC
    bool withSymbols = true;
    bool withQlogSection = true;
    bool bigEndian = false;
    quint64 sectionAddress = kQlogAddress;
    int extraText = 0;
};

/// Section index/offset bookkeeping so the test can assert addresses.
struct QlogElfFixture {
    QByteArray image;
    QList<quint32> textOffsets;
    QList<QByteArray> texts;
};

QByteArray cstringTable(const QStringList &names, QHash<QString, quint32> *offsets = nullptr)
{
    QByteArray table;
    table.append('\0');
    for (const QString &name : names) {
        if (offsets != nullptr) {
            offsets->insert(name, quint32(table.size()));
        }
        table.append(name.toUtf8());
        table.append('\0');
    }
    return table;
}

QlogElfFixture buildQlogElf(const QlogElfOptions &options = QlogElfOptions{})
{
    QlogElfFixture fixture;
    const bool is64 = options.bits == 64;
    const quint64 ehsize = is64 ? 64 : 52;
    const quint64 shentsize = is64 ? 64 : 40;
    const quint64 symsize = is64 ? 24 : 16;

    fixture.texts = {QByteArrayLiteral("count=%d sum=%lld"),
                     QByteArrayLiteral("hello %s"),
                     QByteArrayLiteral("x=%x")};
    for (int index = 0; index < options.extraText; ++index) {
        fixture.texts.append(QStringLiteral("extra-%1").arg(index).toUtf8());
    }
    QByteArray qlogData;
    for (const QByteArray &text : fixture.texts) {
        fixture.textOffsets.append(quint32(qlogData.size()));
        qlogData.append(text);
        qlogData.append('\0');
    }

    // Symbol table: the three qlog strings plus decoys that must be ignored.
    QByteArray strtab;
    strtab.append('\0');
    QHash<QByteArray, quint32> nameOffsets;
    QList<ElfSymbolSpec> symbols;
    symbols.append({QByteArray(), 0, 0, 0, 0});
    for (int index = 0; index < fixture.texts.size(); ++index) {
        const QByteArray name = QStringLiteral("qlog_s%1").arg(index).toUtf8();
        nameOffsets.insert(name, quint32(strtab.size()));
        strtab.append(name);
        strtab.append('\0');
        ElfSymbolSpec symbol;
        symbol.name = name;
        symbol.value = options.type == 1 ? quint64(fixture.textOffsets.at(index))
                                         : options.sectionAddress
                + quint64(fixture.textOffsets.at(index));
        symbol.size = quint64(fixture.texts.at(index).size()) + 1;
        symbol.info = quint8((1 << 4) | 1); // GLOBAL | STT_OBJECT
        symbol.section = 1;
        symbols.append(symbol);
    }
    {
        const QByteArray name = QByteArrayLiteral("not_qlog");
        nameOffsets.insert(name, quint32(strtab.size()));
        strtab.append(name);
        strtab.append('\0');
        ElfSymbolSpec symbol;
        symbol.name = name;
        symbol.value = options.type == 1 ? 0 : options.sectionAddress;
        symbol.size = 4;
        symbol.info = quint8((1 << 4) | 1);
        symbol.section = 1;
        symbols.append(symbol);
    }
    {
        const QByteArray name = QByteArrayLiteral("qlog_function");
        nameOffsets.insert(name, quint32(strtab.size()));
        strtab.append(name);
        strtab.append('\0');
        ElfSymbolSpec symbol;
        symbol.name = name;
        symbol.value = options.type == 1 ? 0 : options.sectionAddress;
        symbol.size = 4;
        symbol.info = quint8((1 << 4) | 2); // STT_FUNC: ignored
        symbol.section = 1;
        symbols.append(symbol);
    }
    {
        const QByteArray name = QByteArrayLiteral("qlog_s_zero");
        nameOffsets.insert(name, quint32(strtab.size()));
        strtab.append(name);
        strtab.append('\0');
        ElfSymbolSpec symbol;
        symbol.name = name;
        symbol.value = options.type == 1 ? 0 : options.sectionAddress;
        symbol.size = 0; // ignored
        symbol.info = quint8((1 << 4) | 1);
        symbol.section = 1;
        symbols.append(symbol);
    }

    QByteArray symtab;
    for (const ElfSymbolSpec &symbol : symbols) {
        const quint32 nameOffset = symbol.name.isEmpty() ? 0 : nameOffsets.value(symbol.name);
        if (is64) {
            appendU32(symtab, nameOffset);
            symtab.append(char(symbol.info));
            symtab.append('\0');
            appendU16(symtab, symbol.section);
            appendU64(symtab, symbol.value);
            appendU64(symtab, symbol.size);
        } else {
            appendU32(symtab, nameOffset);
            appendU32(symtab, quint32(symbol.value));
            appendU32(symtab, quint32(symbol.size));
            symtab.append(char(symbol.info));
            symtab.append('\0');
            appendU16(symtab, symbol.section);
        }
    }

    QStringList shstrNames{QStringLiteral(".qlog_str"), QStringLiteral(".symtab"),
                           QStringLiteral(".strtab"), QStringLiteral(".shstrtab")};
    QHash<QString, quint32> shstrOffsets;
    const QByteArray shstrtab = cstringTable(shstrNames, &shstrOffsets);

    struct SectionSpec {
        QString name;
        quint32 type = 0;
        quint64 flags = 0;
        quint64 address = 0;
        quint64 size = 0;
        quint32 link = 0;
        quint32 info = 0;
        quint64 entrySize = 0;
    };
    QList<SectionSpec> specs;
    const auto shIndex = [&specs](const QString &name) -> quint32 {
        for (int index = 0; index < specs.size(); ++index) {
            if (specs.at(index).name == name) {
                return quint32(index);
            }
        }
        return 0;
    };

    specs.append({QString(), 0, 0, 0, 0, 0, 0, 0}); // mandatory null entry
    if (options.withQlogSection) {
        specs.append({QStringLiteral(".qlog_str"), 1, 0x2, options.sectionAddress,
                      quint64(qlogData.size()), 0, 0, 0});
    }
    if (options.withSymbols) {
        specs.append({QStringLiteral(".symtab"), 2, 0, 0, quint64(symtab.size()), 0, 1,
                      symsize});
        specs.append({QStringLiteral(".strtab"), 3, 0, 0, quint64(strtab.size()), 0, 0, 0});
    }
    specs.append({QStringLiteral(".shstrtab"), 3, 0, 0, quint64(shstrtab.size()), 0, 0, 0});
    if (options.withSymbols) {
        specs[shIndex(QStringLiteral(".symtab"))].link =
            shIndex(QStringLiteral(".strtab"));
    }
    const quint32 shstrIndex = shIndex(QStringLiteral(".shstrtab"));

    QHash<QString, QByteArray> blobs;
    if (options.withQlogSection) {
        blobs.insert(QStringLiteral(".qlog_str"), qlogData);
    }
    if (options.withSymbols) {
        blobs.insert(QStringLiteral(".symtab"), symtab);
        blobs.insert(QStringLiteral(".strtab"), strtab);
    }
    blobs.insert(QStringLiteral(".shstrtab"), shstrtab);

    quint64 cursor = ehsize;
    QHash<QString, quint64> offsets;
    for (const SectionSpec &spec : specs) {
        if (!blobs.contains(spec.name)) {
            continue;
        }
        cursor = (cursor + 3) / 4 * 4;
        offsets.insert(spec.name, cursor);
        cursor += quint64(blobs.value(spec.name).size());
    }
    const quint64 shoff = (cursor + 7) / 8 * 8;
    const quint64 total = shoff + shentsize * quint64(specs.size());
    QByteArray image(qsizetype(total), '\0');

    for (auto it = blobs.constBegin(); it != blobs.constEnd(); ++it) {
        const quint64 offset = offsets.value(it.key());
        std::memcpy(image.data() + offset, it.value().constData(),
                    size_t(it.value().size()));
    }

    // ---- ELF header ----
    std::memcpy(image.data(), kElfMagic.constData(), 4);
    image[4] = char(is64 ? 2 : 1);
    image[5] = char(options.bigEndian ? 2 : 1);
    image[6] = 1;
    const auto put16 = [&image](quint64 offset, quint16 value) {
        image[int(offset)] = char(value & 0xFF);
        image[int(offset) + 1] = char((value >> 8) & 0xFF);
    };
    const auto put32 = [&image](quint64 offset, quint32 value) {
        for (int index = 0; index < 4; ++index) {
            image[int(offset) + index] = char((value >> (8 * index)) & 0xFF);
        }
    };
    const auto put64 = [&image](quint64 offset, quint64 value) {
        for (int index = 0; index < 8; ++index) {
            image[int(offset) + index] = char((value >> (8 * index)) & 0xFF);
        }
    };
    put16(16, options.type);
    put16(18, is64 ? 183 : 40);
    put32(20, 1);
    if (is64) {
        put64(24, options.sectionAddress); // e_entry
        put64(32, 0);                      // e_phoff
        put64(40, shoff);
        put32(48, 0); // e_flags
        put16(52, quint16(ehsize));
        put16(54, 0); // e_phentsize
        put16(56, 0); // e_phnum
        put16(58, quint16(shentsize));
        put16(60, quint16(specs.size()));
        put16(62, quint16(shstrIndex));
    } else {
        put32(24, quint32(options.sectionAddress));
        put32(28, 0);
        put32(32, quint32(shoff));
        put32(36, 0);
        put16(40, quint16(ehsize));
        put16(42, 0);
        put16(44, 0);
        put16(46, quint16(shentsize));
        put16(48, quint16(specs.size()));
        put16(50, quint16(shstrIndex));
    }

    // ---- section headers ----
    for (int index = 0; index < specs.size(); ++index) {
        const SectionSpec &spec = specs.at(index);
        const quint64 base = shoff + quint64(index) * shentsize;
        put32(base, shstrOffsets.value(spec.name, 0));
        put32(base + 4, spec.type);
        const quint64 offset = offsets.value(spec.name, 0);
        if (is64) {
            put64(base + 8, spec.flags);
            put64(base + 16, spec.address);
            put64(base + 24, offset);
            put64(base + 32, spec.size);
            put32(base + 40, spec.link);
            put32(base + 44, spec.info);
            put64(base + 48, 4);
            put64(base + 56, spec.entrySize);
        } else {
            put32(base + 8, quint32(spec.flags));
            put32(base + 12, quint32(spec.address));
            put32(base + 16, quint32(offset));
            put32(base + 20, quint32(spec.size));
            put32(base + 24, spec.link);
            put32(base + 28, spec.info);
            put32(base + 32, 4);
            put32(base + 36, quint32(spec.entrySize));
        }
    }

    fixture.image = image;
    return fixture;
}

QString writeFile(const QTemporaryDir &dir, const QString &name, const QByteArray &data)
{
    const QString path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return {};
    }
    file.write(data);
    file.close();
    return path;
}

// ---- listeners / fakes -----------------------------------------------------------------

class Recorder : public QlogListener {
public:
    void onSnapshot(const QlogSnapshotPtr &snapshot) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshots.append(snapshot);
    }

    void onProgress(const QlogSnapshotPtr &snapshot) override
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

private:
    mutable std::mutex m_mutex;
    QVector<QlogSnapshotPtr> m_snapshots;
    QVector<QlogSnapshotPtr> m_progress;
};

class FakeQlogApi : public QlogApi {
public:
    QlogSnapshotPtr current = std::make_shared<QlogSnapshot>();
    QStringList requests;
    QString errorToReturn;
    bool openResult = true;
    bool filterResult = true;
    bool exportResult = true;
    ProtocolConfig lastConfig;
    QlogFilter lastFilter;
    QString lastExportPath;

    bool open(const QString &elfPath, const QString &dictionaryJsonPath,
              const QString &streamPath, const ProtocolConfig &config,
              QString *error) override
    {
        requests.append(QStringLiteral("open"));
        m_elfPath = elfPath;
        m_jsonPath = dictionaryJsonPath;
        m_streamPath = streamPath;
        lastConfig = config;
        if (!openResult) {
            if (error != nullptr) {
                *error = errorToReturn;
            }
            return false;
        }
        return true;
    }

    bool setFilter(const QlogFilter &filter, QString *error) override
    {
        requests.append(QStringLiteral("filter"));
        lastFilter = filter;
        if (!filterResult) {
            if (error != nullptr) {
                *error = errorToReturn;
            }
            return false;
        }
        return true;
    }

    bool exportDictionary(const QString &path, QString *error) override
    {
        requests.append(QStringLiteral("export"));
        lastExportPath = path;
        if (!exportResult) {
            if (error != nullptr) {
                *error = errorToReturn;
            }
            return false;
        }
        return true;
    }

    QlogSnapshotPtr snapshot() const override { return current; }

    void subscribe(QlogListener *) override { requests.append(QStringLiteral("subscribe")); }
    void unsubscribe(QlogListener *) override
    {
        requests.append(QStringLiteral("unsubscribe"));
    }
    void shutdown(double) override { requests.append(QStringLiteral("shutdown")); }

    QString elfPath() const { return m_elfPath; }
    QString jsonPath() const { return m_jsonPath; }
    QString streamPath() const { return m_streamPath; }

private:
    QString m_elfPath;
    QString m_jsonPath;
    QString m_streamPath;
};

QlogRow makeRow(int index, Severity severity, quint64 timestamp, const QString &message)
{
    QlogRow row;
    row.index = index;
    row.severity = severity;
    row.timestamp = timestamp;
    row.stringId = quint32(0x100 + index);
    row.knownString = true;
    row.message = message;
    return row;
}

std::shared_ptr<QlogSnapshot> makeSnapshot(const QVector<QlogRow> &rows,
                                           QlogState state = QlogState::Ready)
{
    auto snapshot = std::make_shared<QlogSnapshot>();
    snapshot->revision = 3;
    snapshot->state = state;
    snapshot->stats.framesOk = quint64(rows.size());
    snapshot->stats.recordsTotal = int(rows.size());
    snapshot->stats.recordsKept = int(rows.size());
    snapshot->stats.dictionaryCount = 3;
    snapshot->matches = int(rows.size());
    snapshot->rows = rows;
    return snapshot;
}

class FakeHost : public egt::IToolHost {
public:
    QVector<egt::PaneSpec> panes;
    QStringList removedPanes;
    QStringList errors;
    egt::ServiceRegistry registry;

    void addPane(const egt::PaneSpec &pane) override { panes.append(pane); }
    void removePane(const QString &id) override { removedPanes.append(id); }
    void setPaneTitle(const QString &, const QString &) override {}
    void reportError(const QString &message) override { errors.append(message); }
    void log(const QString &) override {}
    QString workspace() const override { return QString(); }
    egt::ServiceRegistry &services() override { return registry; }
};

class PaneWire : public QlogListener {
public:
    QlogPane *pane = nullptr;

    void onSnapshot(const QlogSnapshotPtr &snapshot) override
    {
        if (pane != nullptr) {
            pane->applySnapshot(snapshot);
        }
    }

    void onProgress(const QlogSnapshotPtr &snapshot) override
    {
        if (pane != nullptr) {
            pane->applyProgress(snapshot);
        }
    }
};

const QString kElfPath = QStringLiteral("/tmp/firmware.elf");
const QString kStreamPath = QStringLiteral("/tmp/stream.bin");

QlogSnapshotPtr snapshotOf(const QlogService &service)
{
    return service.snapshot();
}

/// Poll the service's published snapshot without an event loop.
bool waitForState(const QlogService &service, QlogState state, int timeoutMs = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        const QlogSnapshotPtr snapshot = snapshotOf(service);
        if (snapshot != nullptr && snapshot->state == state) {
            return true;
        }
        QTest::qWait(10);
    }
    return false;
}

bool waitForSnapshot(const QlogService &service,
                     const std::function<bool(const QlogSnapshot &)> &predicate,
                     int timeoutMs = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        const QlogSnapshotPtr snapshot = snapshotOf(service);
        if (snapshot != nullptr && predicate(*snapshot)) {
            return true;
        }
        QTest::qWait(10);
    }
    return false;
}

} // namespace

class TestQlog : public QObject {
    Q_OBJECT
private slots:
    // ---- protocol / domain ------------------------------------------------------
    void crcVector();
    void frameLayoutAndRoundtrip();
    void extendedLengthAndLimits();
    void headerRejectsBadSeverity();
    void scannerWidths();
    void fieldWidthsAndDecoding();
    void formatterConversions();
    void formatterTimestampAndMissing();
    void dictionaryBasics();
    void parserResyncAndCrcStats();
    void parserTruncatedTail();
    void parserBoundsResultPerFeed();

    // ---- ELF / JSON dictionary --------------------------------------------------
    void elfDictionary32Exec();
    void elfDictionary64Exec();
    void elfDictionaryRelocatable();
    void elfDictionaryBlindScan();
    void elfDictionaryErrors();
    void dictionaryJsonRoundtrip();
    void dictionaryJsonRejectsBadInput();
    void fileSourceChecks();

    // ---- application service ----------------------------------------------------
    void serviceRejectsBadArguments();
    void serviceDecodesStreamEndToEnd();
    void serviceFiltersAndExports();
    void serviceRecordAndRowCaps();
    void serviceMissingAndOversizedFiles();
    void serviceUnsubscribeAndShutdown();

    // ---- presentation -----------------------------------------------------------
    void paneShowsSnapshotAndFilters();
    void paneOpenAndExportUseTheApi();
    void moduleActivationAndTeardown();
};

// ---- protocol / domain -----------------------------------------------------------------

void TestQlog::crcVector()
{
    QCOMPARE(crc16(QByteArrayLiteral("123456789")), kCrcCheckValue);
    QCOMPARE(crc16(QByteArray()), quint16(0xFFFF));
    // Incremental use has to match the one-shot value.
    const quint16 first = crc16(QByteArrayLiteral("1234"));
    QCOMPARE(crc16(QByteArrayLiteral("56789"), first), kCrcCheckValue);
}

void TestQlog::frameLayoutAndRoundtrip()
{
    Dictionary dictionary;
    dictionary.insert(0x1234, QStringLiteral("count=%d"));
    ProtocolConfig config;
    config.timestamp = true;
    config.tsBytes = 4;
    const QByteArray args = argI32(42);
    const QByteArray encoded = encodeFrame(Severity::Info, 0x1234, args, 0x01020304, config);

    QCOMPARE(int(static_cast<uchar>(encoded.at(0))), int(kSync0));
    QCOMPARE(int(static_cast<uchar>(encoded.at(1))), int(kSync1));
    QCOMPARE(int(static_cast<uchar>(encoded.at(2))), (2 << kSevShift) | (4 + 4 + 4));
    QCOMPARE(quint32(encoded.at(3)) & 0xFF, quint32(0x34));
    QCOMPARE(quint32(encoded.at(4)) & 0xFF, quint32(0x12));
    QCOMPARE(encoded.size(), 2 + 1 + 4 + 4 + 4 + 2);
    QCOMPARE(crc16(encoded.mid(2, encoded.size() - 4)),
             quint16(quint8(encoded.at(encoded.size() - 2))
                     | (quint16(quint8(encoded.at(encoded.size() - 1))) << 8)));

    StreamParser parser(dictionary, config);
    const QVector<Record> records = parser.feed(encoded);
    QCOMPARE(records.size(), 1);
    QCOMPARE(records.at(0).severity, Severity::Info);
    QCOMPARE(records.at(0).stringId, quint32(0x1234));
    QVERIFY(records.at(0).decoded);
    QCOMPARE(records.at(0).values.size(), 1);
    QCOMPARE(records.at(0).values.at(0).signedValue, qint64(42));
    QVERIFY(records.at(0).timestamp.has_value());
    QCOMPARE(*records.at(0).timestamp, quint64(0x01020304));
    QCOMPARE(parser.stats().framesOk, quint64(1));
}

void TestQlog::extendedLengthAndLimits()
{
    // Payload = ID (4) + args; choose args so the payload is exactly 63 and
    // then 255 bytes, i.e. the extended-length forms.
    const QByteArray args63(59, '\x11');
    const QByteArray encoded63 = encodeFrame(Severity::Warn, 0xAABBCCDD, args63, std::nullopt,
                                             ProtocolConfig{});
    QCOMPARE(int(static_cast<uchar>(encoded63.at(2))), (1 << kSevShift) | kLen0Ext);
    QCOMPARE(int(static_cast<uchar>(encoded63.at(3))), 63);
    QCOMPARE(encoded63.size(), 2 + 2 + 63 + 2);

    const QByteArray args251(251, '\x22');
    const QByteArray encoded255 = encodeFrame(Severity::Error, 1, args251, std::nullopt,
                                              ProtocolConfig{});
    QCOMPARE(int(static_cast<uchar>(encoded255.at(3))), 255);
    QCOMPARE(encoded255.size(), kMaxFrameBytes);

    Dictionary empty;
    StreamParser parser(empty, ProtocolConfig{});
    const QVector<Record> records = parser.feed(encoded255);
    QCOMPARE(records.size(), 1);
    QCOMPARE(records.at(0).severity, Severity::Error);
    QCOMPARE(records.at(0).rawArgs, args251);
    QCOMPARE(parser.stats().framesOk, quint64(1));

    bool threw = false;
    try {
        encodeFrame(Severity::Info, 1, QByteArray(252, '\x00'), std::nullopt,
                    ProtocolConfig{});
    } catch (const ProtocolError &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestQlog::headerRejectsBadSeverity()
{
    bool threw = false;
    try {
        encodeHdr(static_cast<Severity>(4), 1);
    } catch (const ProtocolError &) {
        threw = true;
    }
    QVERIFY(threw);
    const QByteArray hdr = encodeHdr(Severity::Debug, 62);
    QCOMPARE(hdr.size(), 1);
    QCOMPARE(int(static_cast<uchar>(hdr.at(0))), (3 << kSevShift) | 62);
    QVERIFY(severityFromInt(2).has_value());
    QVERIFY(!severityFromInt(4).has_value());
    QCOMPARE(severityName(Severity::Error), QStringLiteral("ERROR"));
}

void TestQlog::scannerWidths()
{
    using FT = FieldType;
    const auto types = [](const QString &format, int longBytes = 4) {
        return scanTypes(format, longBytes);
    };
    QCOMPARE(types(QStringLiteral("%d %i %u %x %X %o")),
             (QVector<FT>{FT::I32, FT::I32, FT::U32, FT::U32, FT::U32, FT::U32}));
    QCOMPARE(types(QStringLiteral("%hd %hhd %ld %lld %jd %zu %td"), 4),
             (QVector<FT>{FT::I32, FT::I32, FT::I32, FT::I64, FT::I64, FT::U32,
                          FT::I32}));
    QCOMPARE(types(QStringLiteral("%ld %lu %zx"), 8),
             (QVector<FT>{FT::I64, FT::U64, FT::U64}));
    QCOMPARE(types(QStringLiteral("%f %F %e %E %g %G %lf")),
             (QVector<FT>{FT::F64, FT::F64, FT::F64, FT::F64, FT::F64, FT::F64,
                          FT::F64}));
    QCOMPARE(types(QStringLiteral("%s %c %p")), (QVector<FT>{FT::Str, FT::Char, FT::Ptr}));
    QCOMPARE(types(QStringLiteral("%q %%")), (QVector<FT>{FT::I32}));
    QCOMPARE(types(QStringLiteral("abc%")), QVector<FT>{});
    QCOMPARE(types(QStringLiteral("%08x|%-10s|%.3f|%+d|% d|%#x|%'d")),
             (QVector<FT>{FT::U32, FT::Str, FT::F64, FT::I32, FT::I32, FT::U32,
                          FT::I32}));
    QCOMPARE(types(QStringLiteral("%lld %llu %llx")),
             (QVector<FT>{FT::I64, FT::U64, FT::U64}));
}

void TestQlog::fieldWidthsAndDecoding()
{
    ProtocolConfig config;
    QCOMPARE(fixedFieldWidth(FieldType::I32, config), 4);
    QCOMPARE(fixedFieldWidth(FieldType::U32, config), 4);
    QCOMPARE(fixedFieldWidth(FieldType::I64, config), 8);
    QCOMPARE(fixedFieldWidth(FieldType::U64, config), 8);
    QCOMPARE(fixedFieldWidth(FieldType::F64, config), 8);
    QCOMPARE(fixedFieldWidth(FieldType::Char, config), 4);
    QCOMPARE(fixedFieldWidth(FieldType::Ptr, config), 4);
    QCOMPARE(fixedFieldWidth(FieldType::Str, config), -1);
    config.ptrBytes = 8;
    QCOMPARE(fixedFieldWidth(FieldType::Ptr, config), 8);

    const QByteArray args = concat({argI32(-7), argU32(4000000000u), argI64(-5000000000LL),
                                    argU64(12345678901234567890ULL), argF64(1.5),
                                    argStr(QByteArrayLiteral("hé")), argU32('A'),
                                    argU32(0x12345678)});
    const QString format = QStringLiteral("%d %u %lld %llu %f %s %c %x");
    const QVector<Value> values = decodePayload(format, args, ProtocolConfig{});
    QCOMPARE(values.size(), 8);
    QCOMPARE(values.at(0).signedValue, qint64(-7));
    QCOMPARE(values.at(1).unsignedValue, quint64(4000000000u));
    QCOMPARE(values.at(2).signedValue, qint64(-5000000000LL));
    QCOMPARE(values.at(3).unsignedValue, quint64(12345678901234567890ULL));
    QCOMPARE(values.at(4).realValue, 1.5);
    QCOMPARE(values.at(5).text, QStringLiteral("hé"));
    QCOMPARE(values.at(6).unsignedValue, quint64('A'));
    QCOMPARE(values.at(7).unsignedValue, quint64(0x12345678));

    bool threw = false;
    try {
        decodePayload(QStringLiteral("%d %d"), argI32(1), ProtocolConfig{});
    } catch (const PayloadMismatch &) {
        threw = true;
    }
    QVERIFY(threw);
    threw = false;
    try {
        decodePayload(QStringLiteral("%d"), concat({argI32(1), argI32(2)}),
                      ProtocolConfig{});
    } catch (const PayloadMismatch &) {
        threw = true;
    }
    QVERIFY(threw);
}

void TestQlog::formatterConversions()
{
    ProtocolConfig config;
    QCOMPARE(formatMessage(QStringLiteral("%d"), {Value{FieldType::I32, -5, 0, 0, {}}},
                           config),
             QStringLiteral("-5"));
    QCOMPARE(formatMessage(QStringLiteral("%u"), {Value{FieldType::U32, 0, 4000000000u, 0, {}}},
                           config),
             QStringLiteral("4000000000"));
    QCOMPARE(formatMessage(QStringLiteral("%08x"),
                           {Value{FieldType::U32, 0, 0xAB, 0, {}}}, config),
             QStringLiteral("000000ab"));
    QCOMPARE(formatMessage(QStringLiteral("%X"),
                           {Value{FieldType::U32, 0, 0xAB, 0, {}}}, config),
             QStringLiteral("AB"));
    QCOMPARE(formatMessage(QStringLiteral("%o"),
                           {Value{FieldType::U32, 0, 8, 0, {}}}, config),
             QStringLiteral("10"));
    QCOMPARE(formatMessage(QStringLiteral("%.2f"),
                           {Value{FieldType::F64, 0, 0, 1.5, {}}}, config),
             QStringLiteral("1.50"));
    QCOMPARE(formatMessage(QStringLiteral("%c"),
                           {Value{FieldType::Char, 0, 'Z', 0, {}}}, config),
             QStringLiteral("Z"));
    QCOMPARE(formatMessage(QStringLiteral("%s"),
                           {Value{FieldType::Str, 0, 0, 0, QStringLiteral("hi")}}, config),
             QStringLiteral("hi"));
    QCOMPARE(formatMessage(QStringLiteral("%-4s|"),
                           {Value{FieldType::Str, 0, 0, 0, QStringLiteral("a")}}, config),
             QStringLiteral("a   |"));
    QCOMPARE(formatMessage(QStringLiteral("%p"),
                           {Value{FieldType::Ptr, 0, 0x1234, 0, {}}}, config),
             QStringLiteral("0x00001234"));
    ProtocolConfig wide;
    wide.ptrBytes = 8;
    QCOMPARE(formatMessage(QStringLiteral("%p"),
                           {Value{FieldType::Ptr, 0, 0x1234, 0, {}}}, wide),
             QStringLiteral("0x0000000000001234"));
    QCOMPARE(formatMessage(QStringLiteral("100%%"), {}, config), QStringLiteral("100%"));
    QCOMPARE(formatMessage(QStringLiteral("abc%"), {}, config), QStringLiteral("abc%"));
    QCOMPARE(formatMessage(QStringLiteral("%ld"),
                           {Value{FieldType::I64, 5000000000LL, 0, 0, {}}}, config),
             QStringLiteral("5000000000"));
    QCOMPARE(formatMessage(QStringLiteral("%lld"),
                           {Value{FieldType::I64, 5000000000LL, 0, 0, {}}}, config),
             QStringLiteral("5000000000"));
}

void TestQlog::formatterTimestampAndMissing()
{
    ProtocolConfig config;
    const QVector<Value> values = {Value{FieldType::I32, 3, 0, 0, {}}};
    QCOMPARE(formatRecord(Severity::Warn, QStringLiteral("x=%d"), values, 1234, config),
             QStringLiteral("[00:00:01.234] WARN x=3"));
    QCOMPARE(formatRecord(Severity::Debug, QStringLiteral("x=%d"), values, std::nullopt,
                          config),
             QStringLiteral("DEBUG x=3"));
    QCOMPARE(formatRecord(Severity::Error, QStringLiteral("x=%d"), {}, quint64(90061001),
                          config),
             QStringLiteral("[25:01:01.001] ERROR x=<missing>"));
    QCOMPARE(formatTimestamp(0), QStringLiteral("00:00:00.000"));
    QCOMPARE(formatRecord(Severity::Info, QStringLiteral("no args"), {}, std::nullopt,
                          config),
             QStringLiteral("INFO no args"));
    QCOMPARE(unknownIdText(0xDEADBEEF), QStringLiteral("<unknown id=0xdeadbeef>"));
}

void TestQlog::dictionaryBasics()
{
    Dictionary dictionary;
    QVERIFY(dictionary.isEmpty());
    dictionary.insert(0x20, QStringLiteral("b"));
    dictionary.insert(0x10, QStringLiteral("a"));
    dictionary.insertIfAbsent(0x10, QStringLiteral("shadowed"));
    QCOMPARE(dictionary.size(), 2);
    QVERIFY(dictionary.contains(0x10));
    QVERIFY(!dictionary.contains(0x30));
    QCOMPARE(*dictionary.textFor(0x10), QStringLiteral("a"));
    QVERIFY(!dictionary.textFor(0x99).has_value());
    QCOMPARE(dictionary.ids(), (QList<quint32>{0x10, 0x20}));
    dictionary.clear();
    QCOMPARE(dictionary.size(), 0);
}

void TestQlog::parserResyncAndCrcStats()
{
    Dictionary dictionary;
    dictionary.insert(1, QStringLiteral("a"));
    dictionary.insert(2, QStringLiteral("b"));
    const QByteArray goodA = frame(Severity::Info, 1, {});
    const QByteArray goodB = frame(Severity::Warn, 2, {});
    QByteArray corrupt = frame(Severity::Error, 1, {});
    corrupt[corrupt.size() - 1] = char(static_cast<uchar>(corrupt.at(corrupt.size() - 1)) ^ 0xFF);

    const QByteArray stream = QByteArrayLiteral("junk") + goodA + corrupt + goodB;
    StreamParser parser(dictionary, ProtocolConfig{});
    const QVector<Record> records = parser.feed(stream);
    QCOMPARE(records.size(), 2);
    QCOMPARE(records.at(0).severity, Severity::Info);
    QCOMPARE(records.at(1).severity, Severity::Warn);
    const ParserStats stats = parser.stats();
    QCOMPARE(stats.framesOk, quint64(2));
    QCOMPARE(stats.crcErrors, quint64(1));
    QVERIFY(stats.resyncs >= 1);
    QCOMPARE(stats.bytesDropped, quint64(4 + corrupt.size()));
    QCOMPARE(parser.bufferedBytes(), qsizetype(0));
}

void TestQlog::parserTruncatedTail()
{
    Dictionary dictionary;
    const QByteArray encoded = frame(Severity::Info, 1, {});
    StreamParser parser(dictionary, ProtocolConfig{});

    QVector<Record> records = parser.feed(encoded.left(4));
    QVERIFY(records.isEmpty());
    QCOMPARE(parser.bufferedBytes(), qsizetype(4));
    records = parser.feed(encoded.mid(4));
    QCOMPARE(records.size(), 1);

    const QByteArray partial = QByteArray("\xA5\x55\x0A\x00", 4);
    records = parser.feed(partial);
    QVERIFY(records.isEmpty());
    ParserStats stats;
    const QByteArray tail = parser.finish(&stats);
    QCOMPARE(tail, partial);
    QCOMPARE(stats.truncatedTail, quint64(4));
    QCOMPARE(parser.bufferedBytes(), qsizetype(4));
}

void TestQlog::parserBoundsResultPerFeed()
{
    Dictionary dictionary;
    dictionary.insert(1, QStringLiteral("x"));
    QByteArray stream;
    for (int index = 0; index < 10; ++index) {
        stream.append(frame(Severity::Info, 1, {}));
    }
    StreamParser parser(dictionary, ProtocolConfig{}, 3);
    int total = 0;
    QVector<Record> records = parser.feed(stream);
    total += int(records.size());
    QCOMPARE(records.size(), 3);
    QVERIFY(parser.bufferedBytes() > 0);
    while (parser.bufferedBytes() > 0 || records.size() == parser.maxRecordsPerFeed()) {
        records = parser.feed(QByteArray());
        total += int(records.size());
        if (records.isEmpty()) {
            break;
        }
    }
    QCOMPARE(total, 10);
    QCOMPARE(parser.bufferedBytes(), qsizetype(0));
}

// ---- ELF / JSON dictionary -------------------------------------------------------------

void TestQlog::elfDictionary32Exec()
{
    const QlogElfFixture fixture = buildQlogElf();
    const ElfDictionaryResult result = loadElfDictionary(fixture.image);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(result.elfType, QStringLiteral("ET_EXEC"));
    QCOMPARE(result.source, QStringLiteral("symtab"));
    QCOMPARE(result.symbolCount, 3);
    QCOMPARE(result.blindCount, 0);
    for (int index = 0; index < fixture.texts.size(); ++index) {
        const quint32 address = kQlogAddress + fixture.textOffsets.at(index);
        const std::optional<QString> text = result.dictionary.textFor(address);
        QVERIFY(text.has_value());
        QCOMPARE(text->toUtf8(), fixture.texts.at(index));
    }
    QCOMPARE(result.dictionary.size(), 3);
}

void TestQlog::elfDictionary64Exec()
{
    QlogElfOptions options;
    options.bits = 64;
    const QlogElfFixture fixture = buildQlogElf(options);
    const ElfDictionaryResult result = loadElfDictionary(fixture.image);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(result.source, QStringLiteral("symtab"));
    QCOMPARE(result.symbolCount, 3);
    QCOMPARE(result.dictionary.size(), 3);
    QCOMPARE(*result.dictionary.textFor(kQlogAddress), QStringLiteral("count=%d sum=%lld"));
}

void TestQlog::elfDictionaryRelocatable()
{
    QlogElfOptions options;
    options.type = 1; // ET_REL: st_value is a section offset
    options.sectionAddress = 0x4000;
    options.bits = 64;
    const QlogElfFixture fixture = buildQlogElf(options);
    const ElfDictionaryResult result = loadElfDictionary(fixture.image);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(result.elfType, QStringLiteral("ET_REL"));
    QCOMPARE(result.source, QStringLiteral("symtab"));
    for (int index = 0; index < fixture.texts.size(); ++index) {
        const QByteArray expected = fixture.texts.at(index);
        QCOMPARE(result.dictionary.textFor(fixture.textOffsets.at(index))->toUtf8(),
                 expected);
        QCOMPARE(result.dictionary
                     .textFor(0x4000 + fixture.textOffsets.at(index))
                     ->toUtf8(),
                 expected);
    }
}

void TestQlog::elfDictionaryBlindScan()
{
    QlogElfOptions options;
    options.withSymbols = false;
    const QlogElfFixture fixture = buildQlogElf(options);
    const ElfDictionaryResult result = loadElfDictionary(fixture.image);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(result.source, QStringLiteral("section"));
    QCOMPARE(result.symbolCount, 0);
    QCOMPARE(result.blindCount, 3);
    for (int index = 0; index < fixture.texts.size(); ++index) {
        const quint32 address = kQlogAddress + fixture.textOffsets.at(index);
        QCOMPARE(result.dictionary.textFor(address)->toUtf8(), fixture.texts.at(index));
    }
}

void TestQlog::elfDictionaryErrors()
{
    QVERIFY(!loadElfDictionary(QByteArray()).ok);
    QVERIFY(!loadElfDictionary(QByteArrayLiteral("not an elf at all")).ok);
    QlogElfOptions bigEndian;
    bigEndian.bigEndian = true;
    const ElfDictionaryResult endian = loadElfDictionary(buildQlogElf(bigEndian).image);
    QVERIFY(!endian.ok);
    QVERIFY(endian.error.contains(QStringLiteral("小端")));

    QByteArray truncated = buildQlogElf().image;
    truncated.truncate(30);
    QVERIFY(!loadElfDictionary(truncated).ok);

    QByteArray badSectionTable = buildQlogElf().image;
    // Point e_shoff past the end of the image.
    badSectionTable[32] = '\xF0';
    badSectionTable[33] = '\xFF';
    badSectionTable[34] = '\xFF';
    badSectionTable[35] = '\x7F';
    const ElfDictionaryResult table = loadElfDictionary(badSectionTable);
    QVERIFY(!table.ok);
    QVERIFY(!table.error.isEmpty());
}

void TestQlog::dictionaryJsonRoundtrip()
{
    Dictionary dictionary;
    dictionary.insert(0x00008000, QStringLiteral("count=%d"));
    dictionary.insert(0x10, QStringLiteral("héllo \"quoted\""));
    const QByteArray json = dictionaryToJson(dictionary);
    QVERIFY(json.contains("\"0x00008000\""));
    QVERIFY(json.contains("count=%d"));

    Dictionary parsed;
    QString error;
    QVERIFY2(dictionaryFromJson(json, &parsed, &error), qPrintable(error));
    QCOMPARE(parsed.size(), 2);
    QCOMPARE(*parsed.textFor(0x8000), QStringLiteral("count=%d"));
    QCOMPARE(*parsed.textFor(0x10), QStringLiteral("héllo \"quoted\""));

    Dictionary numeric;
    QVERIFY(dictionaryFromJson(QByteArrayLiteral("{\"16\":\"a\",\"0X20\":\"b\"}"), &numeric,
                               &error));
    QCOMPARE(*numeric.textFor(16), QStringLiteral("a"));
    QCOMPARE(*numeric.textFor(32), QStringLiteral("b"));
}

void TestQlog::dictionaryJsonRejectsBadInput()
{
    Dictionary dictionary;
    QString error;
    QVERIFY(!dictionaryFromJson(QByteArrayLiteral("{"), &dictionary, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!dictionaryFromJson(QByteArrayLiteral("[]"), &dictionary, &error));
    QVERIFY(!dictionaryFromJson(QByteArrayLiteral("{\"zz\":\"a\"}"), &dictionary, &error));
    QVERIFY(error.contains(QStringLiteral("键")));
    QVERIFY(!dictionaryFromJson(QByteArrayLiteral("{\"0x10\":3}"), &dictionary, &error));
}

void TestQlog::fileSourceChecks()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("stream.bin"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(QByteArrayLiteral("abc"));
    file.close();

    FileSource source;
    const QlogFileInfo info = source.size(path);
    QVERIFY(info.ok);
    QCOMPARE(info.size, qint64(3));
    const QlogFileRead read = source.read(path, 8);
    QVERIFY(read.ok);
    QCOMPARE(read.data, QByteArrayLiteral("abc"));

    const QlogFileInfo missing = source.size(dir.filePath(QStringLiteral("nope.bin")));
    QVERIFY(!missing.ok);
    QVERIFY(!missing.error.isEmpty());
    const QlogFileInfo directory = source.size(dir.path());
    QVERIFY(!directory.ok);
    QVERIFY(directory.error.contains(QStringLiteral("不是普通文件")));
    const QlogFileRead tooLarge = source.read(path, 2);
    QVERIFY(!tooLarge.ok);
    QVERIFY(tooLarge.error.contains(QStringLiteral("太大")));
}

// ---- application service ---------------------------------------------------------------

void TestQlog::serviceRejectsBadArguments()
{
    QlogService service(std::make_shared<FileSource>(),
                        std::make_shared<DictionaryLoader>());
    QString error;
    QVERIFY(!service.open(QString(), QString(), QString(), ProtocolConfig{}, &error));
    QVERIFY(error.contains(QStringLiteral("ELF")));
    ProtocolConfig wrong;
    wrong.tsBytes = 3;
    QVERIFY(!service.open(kElfPath, QString(), kStreamPath, wrong, &error));
    QVERIFY(error.contains(QStringLiteral("时间戳")));
    QlogFilter filter;
    filter.text = QString(kMaxFilterText + 1, QLatin1Char('x'));
    QVERIFY(!service.setFilter(filter, &error));
    QVERIFY(error.contains(QStringLiteral("筛选文字太长")));
    filter.text.clear();
    filter.severities.insert(7);
    QVERIFY(!service.setFilter(filter, &error));
    QVERIFY(error.contains(QStringLiteral("严重级别")));
    QVERIFY(!service.exportDictionary(QString(), &error));
    QVERIFY(!error.isEmpty());
}

void TestQlog::serviceDecodesStreamEndToEnd()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QlogElfFixture fixture = buildQlogElf();
    const QString elf = writeFile(dir, QStringLiteral("app.elf"), fixture.image);
    QVERIFY(!elf.isEmpty());

    ProtocolConfig config;
    config.timestamp = true;
    config.tsBytes = 4;
    const QByteArray f1 = frame(Severity::Error, kQlogAddress,
                                concat({argI32(7), argI64(123456789012LL)}), 1234, config);
    const QByteArray f2 = frame(Severity::Warn,
                                kQlogAddress + fixture.textOffsets.at(1),
                                argStr(QByteArrayLiteral("world")), 2234, config);
    const QByteArray f3 = frame(Severity::Info,
                                kQlogAddress + fixture.textOffsets.at(2), argU32(0xABCD),
                                3234, config);
    const QByteArray unknown = frame(Severity::Debug, 0xDEADBEEF,
                                     concat({argU32(1), argU32(2)}), 4234, config);
    QByteArray corrupt = f3;
    corrupt[corrupt.size() - 1] =
        char(static_cast<uchar>(corrupt.at(corrupt.size() - 1)) ^ 0x5A);
    const QByteArray partial("\xA5\x55\x0A\x00", 4);
    const QByteArray stream = QByteArrayLiteral("noise") + f1 + f2 + corrupt + f3 + unknown
        + partial;
    const QString streamPath = writeFile(dir, QStringLiteral("stream.bin"), stream);
    QVERIFY(!streamPath.isEmpty());

    QlogService service(std::make_shared<FileSource>(),
                        std::make_shared<DictionaryLoader>());
    Recorder recorder;
    service.subscribe(&recorder);
    QString error;
    QVERIFY2(service.open(elf, QString(), streamPath, config, &error), qPrintable(error));
    QVERIFY2(waitForState(service, QlogState::Ready), "decode did not finish");

    const QlogSnapshotPtr snapshot = service.snapshot();
    QVERIFY(snapshot != nullptr);
    QCOMPARE(snapshot->stats.framesOk, quint64(4));
    QCOMPARE(snapshot->stats.crcErrors, quint64(1));
    QVERIFY(snapshot->stats.resyncs >= 2);
    QCOMPARE(snapshot->stats.truncatedTail, quint64(4));
    QCOMPARE(snapshot->stats.unknownIds, quint64(1));
    QCOMPARE(snapshot->stats.dictionaryCount, 3);
    QCOMPARE(snapshot->stats.recordsTotal, 4);
    QCOMPARE(snapshot->rows.size(), 4);
    QCOMPARE(snapshot->rows.at(0).severity, Severity::Error);
    QCOMPARE(snapshot->rows.at(0).message, QStringLiteral("count=7 sum=123456789012"));
    QCOMPARE(*snapshot->rows.at(0).timestamp, quint64(1234));
    QCOMPARE(snapshot->rows.at(1).message, QStringLiteral("hello world"));
    QCOMPARE(snapshot->rows.at(2).message, QStringLiteral("x=abcd"));
    QCOMPARE(snapshot->rows.at(3).message,
             QStringLiteral("<unknown id=0xdeadbeef> args=0100000002000000"));
    QCOMPARE(formatTimestamp(*snapshot->rows.at(2).timestamp), QStringLiteral("00:00:03.234"));
    QVERIFY(snapshot->notice.contains(QStringLiteral("字典来源")));
    QVERIFY(snapshot->notice.contains(QStringLiteral("未成帧")));
    QVERIFY(recorder.snapshotCount() > 0);
    service.unsubscribe(&recorder);
}

void TestQlog::serviceFiltersAndExports()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QlogElfFixture fixture = buildQlogElf();
    const QString elf = writeFile(dir, QStringLiteral("app.elf"), fixture.image);
    ProtocolConfig config;
    const QByteArray stream = frames({
        frame(Severity::Error, kQlogAddress, argI32(1), std::nullopt, config),
        frame(Severity::Warn, kQlogAddress + fixture.textOffsets.at(1),
              argStr(QByteArrayLiteral("alpha")), std::nullopt, config),
        frame(Severity::Info, kQlogAddress + fixture.textOffsets.at(2), argU32(9),
              std::nullopt, config),
    });
    const QString streamPath = writeFile(dir, QStringLiteral("stream.bin"), stream);
    QlogService service(std::make_shared<FileSource>(),
                        std::make_shared<DictionaryLoader>());
    QString error;
    QVERIFY(service.open(elf, QString(), streamPath, config, &error));
    QVERIFY(waitForState(service, QlogState::Ready));

    QlogFilter severity;
    severity.severities.insert(int(Severity::Warn));
    const quint64 before = service.snapshot()->revision;
    QVERIFY(service.setFilter(severity, &error));
    QVERIFY(waitForSnapshot(service, [&](const QlogSnapshot &snapshot) {
        return snapshot.revision > before && snapshot.filter == severity
            && snapshot.matches == 1;
    }));
    QCOMPARE(service.snapshot()->rows.size(), 1);
    QCOMPARE(service.snapshot()->rows.at(0).message, QStringLiteral("hello alpha"));

    QlogFilter text;
    text.text = QStringLiteral("ALPHA");
    QVERIFY(service.setFilter(text, &error));
    QVERIFY(waitForSnapshot(service, [&](const QlogSnapshot &snapshot) {
        return snapshot.filter == text && snapshot.matches == 1;
    }));

    QlogFilter none;
    none.text = QStringLiteral("does-not-exist");
    QVERIFY(service.setFilter(none, &error));
    QVERIFY(waitForSnapshot(service, [&](const QlogSnapshot &snapshot) {
        return snapshot.filter == none && snapshot.matches == 0;
    }));

    const QString jsonPath = dir.filePath(QStringLiteral("dict.json"));
    QVERIFY(service.exportDictionary(jsonPath, &error));
    QVERIFY(waitForSnapshot(service, [&](const QlogSnapshot &snapshot) {
        return snapshot.notice.contains(QStringLiteral("已导出"))
            && snapshot.notice.contains(jsonPath);
    }));
    QFile file(jsonPath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray json = file.readAll();
    QVERIFY(json.contains("\"0x00008000\""));
    QVERIFY(json.contains("count=%d sum=%lld"));
}

void TestQlog::serviceRecordAndRowCaps()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString elf = writeFile(dir, QStringLiteral("app.elf"), buildQlogElf().image);
    QByteArray stream;
    for (int index = 0; index < 6; ++index) {
        stream.append(frame(Severity::Info, kQlogAddress, argI32(index), std::nullopt,
                            ProtocolConfig{}));
    }
    const QString streamPath = writeFile(dir, QStringLiteral("stream.bin"), stream);

    QlogRuntimeOptions options;
    options.maxRecords = 3;
    options.maxRows = 2;
    QlogService service(std::make_shared<FileSource>(),
                        std::make_shared<DictionaryLoader>(), options);
    QString error;
    QVERIFY(service.open(elf, QString(), streamPath, ProtocolConfig{}, &error));
    QVERIFY(waitForState(service, QlogState::Ready));
    const QlogSnapshotPtr snapshot = service.snapshot();
    QCOMPARE(snapshot->stats.recordsTotal, 6);
    QCOMPARE(snapshot->stats.recordsKept, 3);
    QCOMPARE(snapshot->stats.framesOk, quint64(6));
    QVERIFY(snapshot->recordsTruncated);
    QCOMPARE(snapshot->matches, 3);
    QCOMPARE(snapshot->rows.size(), 2);
    QVERIFY(snapshot->rowsTruncated);
    QVERIFY(snapshot->notice.contains(QStringLiteral("只保留前 3 条")));
}

void TestQlog::serviceMissingAndOversizedFiles()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString elfPath = writeFile(dir, QStringLiteral("app.elf"),
                                      buildQlogElf().image);
    const QString streamPath = writeFile(dir, QStringLiteral("stream.bin"),
                                         QByteArray(20, '\0'));

    {
        QlogService service(std::make_shared<FileSource>(),
                            std::make_shared<DictionaryLoader>());
        QString error;
        QVERIFY(service.open(dir.filePath(QStringLiteral("missing.elf")), QString(),
                             streamPath, ProtocolConfig{}, &error));
        QVERIFY(waitForState(service, QlogState::Error));
        QVERIFY(service.snapshot()->error.contains(QStringLiteral("找不到文件")));
    }
    {
        QlogService service(std::make_shared<FileSource>(),
                            std::make_shared<DictionaryLoader>());
        QString error;
        QVERIFY(service.open(elfPath, QString(),
                             dir.filePath(QStringLiteral("missing.bin")), ProtocolConfig{},
                             &error));
        QVERIFY(waitForState(service, QlogState::Error));
        QVERIFY(service.snapshot()->error.contains(QStringLiteral("找不到文件")));
    }
    {
        QlogRuntimeOptions options;
        options.maxStreamBytes = 8;
        QlogService service(std::make_shared<FileSource>(),
                            std::make_shared<DictionaryLoader>(), options);
        QString error;
        QVERIFY(service.open(elfPath, QString(), streamPath, ProtocolConfig{}, &error));
        QVERIFY(waitForState(service, QlogState::Error));
        QVERIFY(service.snapshot()->error.contains(QStringLiteral("太大")));
    }
    {
        // Dictionary-only open: no stream path, Ready with zero records.
        QlogService service(std::make_shared<FileSource>(),
                            std::make_shared<DictionaryLoader>());
        QString error;
        QVERIFY(service.open(elfPath, QString(), QString(), ProtocolConfig{}, &error));
        QVERIFY(waitForState(service, QlogState::Ready));
        QCOMPARE(service.snapshot()->stats.dictionaryCount, 3);
        QCOMPARE(service.snapshot()->stats.recordsTotal, 0);
        QVERIFY(service.snapshot()->notice.contains(QStringLiteral("只加载字典")));
    }
}

void TestQlog::serviceUnsubscribeAndShutdown()
{
    QlogService service(std::make_shared<FileSource>(),
                        std::make_shared<DictionaryLoader>());
    Recorder recorder;
    service.subscribe(&recorder);
    service.unsubscribe(&recorder);
    QCOMPARE(recorder.snapshotCount(), 0);

    service.shutdown();
    service.shutdown(); // idempotent
    QString error;
    QVERIFY(!service.open(kElfPath, QString(), kStreamPath, ProtocolConfig{}, &error));
    QVERIFY(error.contains(QStringLiteral("已关闭")));
    QVERIFY(service.snapshot() != nullptr);
    QCOMPARE(service.snapshot()->state, QlogState::Idle);
}

// ---- presentation ----------------------------------------------------------------------

void TestQlog::paneShowsSnapshotAndFilters()
{
    FakeQlogApi api;
    QlogPane pane(&api);
    pane.applySnapshot(makeSnapshot({makeRow(0, Severity::Error, 1234,
                                             QStringLiteral("count=7")),
                                     makeRow(1, Severity::Warn, 2234,
                                             QStringLiteral("hello world"))}));
    QCOMPARE(pane.table()->rowCount(), 2);
    QCOMPARE(pane.table()->item(0, 0)->text(), QStringLiteral("00:00:01.234"));
    QCOMPARE(pane.table()->item(0, 1)->text(), QStringLiteral("ERROR"));
    QCOMPARE(pane.table()->item(0, 2)->text(), QStringLiteral("count=7"));
    QCOMPARE(pane.table()->item(1, 1)->text(), QStringLiteral("WARN"));
    QVERIFY(pane.statsLabel()->text().contains(QStringLiteral("帧 ok 2")));
    QVERIFY(pane.shownRows().size() == 2);

    // Severity checkboxes: unchecking ERROR leaves {1,2,3}.
    pane.severityBox(int(Severity::Error))->setChecked(false);
    QVERIFY(api.requests.contains(QStringLiteral("filter")));
    QVERIFY(api.lastFilter.severities == QSet<int>({1, 2, 3}));

    pane.searchEdit()->setText(QStringLiteral("WORLD"));
    QCOMPARE(pane.filterFromBar().text, QStringLiteral("WORLD"));

    pane.clearFilterButton()->click();
    QVERIFY(pane.filterFromBar().isEmpty());
    QVERIFY(pane.severityBox(int(Severity::Error))->isChecked());

    pane.applySnapshot(makeSnapshot({}, QlogState::Error));
    QVERIFY(pane.messageText().contains(QStringLiteral("解码失败")));
}

void TestQlog::paneOpenAndExportUseTheApi()
{
    FakeQlogApi api;
    QlogPickers pickers;
    pickers.open = [](QWidget *, const QString &, const QString &) {
        return QStringLiteral("/tmp/picked.bin");
    };
    pickers.saveJson = [](QWidget *, const QString &) {
        return QStringLiteral("/tmp/picked.json");
    };
    QlogPane pane(&api, nullptr, pickers);
    pane.elfEdit()->setText(kElfPath);
    pane.streamEdit()->setText(kStreamPath);
    pane.openButton()->click();
    QVERIFY(api.requests.contains(QStringLiteral("open")));
    QCOMPARE(api.elfPath(), kElfPath);
    QCOMPARE(api.streamPath(), kStreamPath);
    QCOMPARE(api.lastConfig.tsBytes, 4);
    QCOMPARE(api.lastConfig.longBytes, 4);
    QCOMPARE(api.lastConfig.ptrBytes, 4);
    QVERIFY(!api.lastConfig.timestamp);

    pane.exportDictionaryButton()->click();
    QVERIFY(api.requests.contains(QStringLiteral("export")));
    QCOMPARE(api.lastExportPath, QStringLiteral("/tmp/picked.json"));

    api.openResult = false;
    api.errorToReturn = QStringLiteral("boom");
    pane.openButton()->click();
    QVERIFY(pane.messageText().contains(QStringLiteral("boom")));

    api.exportResult = false;
    api.errorToReturn = QStringLiteral("export-boom");
    pane.exportDictionaryButton()->click();
    QVERIFY(pane.messageText().contains(QStringLiteral("export-boom")));
}

void TestQlog::moduleActivationAndTeardown()
{
    FakeHost host;
    auto module = egt::createQlogModule();
    QCOMPARE(module->id(), QStringLiteral("qlog"));
    QCOMPARE(module->title(), QStringLiteral("QuickLog"));
    module->activate(host);
    QCOMPARE(host.panes.size(), 1);
    QCOMPARE(host.panes.at(0).id, QStringLiteral("qlog.main"));
    QCOMPARE(host.panes.at(0).title, QStringLiteral("QuickLog"));
    QWidget parent;
    QWidget *widget = host.panes.at(0).create(&parent);
    QVERIFY(widget != nullptr);
    QVERIFY(dynamic_cast<QlogPane *>(widget) != nullptr);
    module->deactivate();
    QCOMPARE(host.removedPanes, QStringList{QStringLiteral("qlog.main")});
    QVERIFY(host.panes.at(0).create(&parent) == nullptr);
    QVERIFY(host.errors.isEmpty());

    // A second activation has to rebuild the shut-down service.
    module->activate(host);
    QCOMPARE(host.panes.size(), 2);
    module->deactivate();
    QVERIFY(host.errors.isEmpty());
}

QTEST_MAIN(TestQlog)
#include "tst_qlog.moc"
