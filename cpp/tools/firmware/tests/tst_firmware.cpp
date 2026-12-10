#include "platform/ServiceRegistry.h"
#include "tools/firmware/application/facade.h"
#include "tools/firmware/application/ports.h"
#include "tools/firmware/application/service.h"
#include "tools/firmware/composition.h"
#include "tools/firmware/domain/diff.h"
#include "tools/firmware/domain/elf.h"
#include "tools/firmware/domain/errors.h"
#include "tools/firmware/domain/map.h"
#include "tools/firmware/domain/report.h"
#include "tools/firmware/infrastructure/file_reader.h"
#include "tools/firmware/infrastructure/format_sniffer.h"
#include "tools/firmware/module.h"
#include "tools/firmware/presentation/pane.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>

namespace {

using egt::firmware::DeltaStatus;
using egt::firmware::ElfError;
using egt::firmware::ElfReport;
using egt::firmware::ElfSection;
using egt::firmware::ElfSegment;
using egt::firmware::ElfSymbol;
using egt::firmware::FirmwareDiff;
using egt::firmware::FirmwareFormat;
using egt::firmware::FirmwareSnapshot;
using egt::firmware::MapReport;
using egt::firmware::MapSymbol;
using egt::firmware::SectionDelta;
using egt::firmware::parseElf;
using egt::firmware::parseMap;

const QByteArray kElfMagic = QByteArray("\x7f" "ELF", 4);

// ---- synthetic ELF builder -------------------------------------------------------------

struct SymbolSpec {
    QString name;
    quint64 value = 0;
    quint64 size = 0;
    quint8 bind = 0;
    quint8 type = 0;
    quint16 section = 0;
};

struct ElfOptions {
    int bits = 32;
    bool little = true;
    int machine = -1;
    bool buildId = true;
    bool withSegments = true;
    std::optional<QList<SymbolSpec>> symbols;
    int textSize = 0x20;
    int dataSize = 0x10;
    int bssSize = 0x40;
};

QList<SymbolSpec> defaultSymbols()
{
    return {
        {QString(), 0, 0, 0, 0, 0}, // the mandatory empty first entry
        {QStringLiteral("main"), 0x1000, 0x18, 1, 2, 1},
        {QStringLiteral("helper"), 0x1018, 0x08, 0, 2, 1},
        {QStringLiteral("counter"), 0x2000, 0x04, 1, 1, 2},
        {QStringLiteral("bss_buf"), 0x2010, 0x40, 1, 1, 3},
        {QStringLiteral("external"), 0, 0, 1, 2, 0},
    };
}

void put8(QByteArray &image, qsizetype offset, quint8 value)
{
    image[offset] = static_cast<char>(value);
}

void put16(QByteArray &image, qsizetype offset, quint16 value, bool little)
{
    const auto *bytes = reinterpret_cast<const uchar *>(&value);
    if (little) {
        image[offset] = static_cast<char>(bytes[0]);
        image[offset + 1] = static_cast<char>(bytes[1]);
    } else {
        image[offset] = static_cast<char>(bytes[1]);
        image[offset + 1] = static_cast<char>(bytes[0]);
    }
}

void put32(QByteArray &image, qsizetype offset, quint32 value, bool little)
{
    const auto *bytes = reinterpret_cast<const uchar *>(&value);
    for (int i = 0; i < 4; ++i) {
        image[offset + i] = static_cast<char>(bytes[little ? i : 3 - i]);
    }
}

void put64(QByteArray &image, qsizetype offset, quint64 value, bool little)
{
    const auto *bytes = reinterpret_cast<const uchar *>(&value);
    for (int i = 0; i < 8; ++i) {
        image[offset + i] = static_cast<char>(bytes[little ? i : 7 - i]);
    }
}

void append8(QByteArray &out, quint8 value)
{
    out.append(static_cast<char>(value));
}

void append16(QByteArray &out, quint16 value, bool little)
{
    const auto *bytes = reinterpret_cast<const uchar *>(&value);
    out.append(static_cast<char>(bytes[little ? 0 : 1]));
    out.append(static_cast<char>(bytes[little ? 1 : 0]));
}

void append32(QByteArray &out, quint32 value, bool little)
{
    const auto *bytes = reinterpret_cast<const uchar *>(&value);
    for (int i = 0; i < 4; ++i) {
        out.append(static_cast<char>(bytes[little ? i : 3 - i]));
    }
}

void append64(QByteArray &out, quint64 value, bool little)
{
    const auto *bytes = reinterpret_cast<const uchar *>(&value);
    for (int i = 0; i < 8; ++i) {
        out.append(static_cast<char>(bytes[little ? i : 7 - i]));
    }
}

void pad4(QByteArray &out)
{
    while (out.size() % 4 != 0) {
        out.append('\0');
    }
}

quint64 alignUp(quint64 value, quint64 alignment)
{
    return (value + alignment - 1) / alignment * alignment;
}

/// A small, real ELF image with sections, symbols, two LOAD segments and a
/// GNU build-id note. It is only meant to exercise the reader, not to run.
QByteArray buildElf(const ElfOptions &options = ElfOptions{})
{
    const bool is64 = options.bits == 64;
    const bool little = options.little;
    const quint64 ehsize = is64 ? 64 : 52;
    const quint64 phentsize = is64 ? 56 : 32;
    const quint64 shentsize = is64 ? 64 : 40;
    const quint64 symsize = is64 ? 24 : 16;
    const quint64 phnum = options.withSegments ? 2 : 0;
    const int machine = options.machine >= 0 ? options.machine : (is64 ? 183 : 40);

    QStringList sectionNames{QStringLiteral(".text"),
                             QStringLiteral(".data"),
                             QStringLiteral(".bss"),
                             QStringLiteral(".symtab"),
                             QStringLiteral(".strtab"),
                             QStringLiteral(".shstrtab")};
    if (options.buildId) {
        sectionNames.append(QStringLiteral(".note.gnu.build-id"));
    }
    QByteArray shstrtab("\0", 1);
    QHash<QString, quint64> nameOffsets;
    for (const QString &name : sectionNames) {
        nameOffsets.insert(name, static_cast<quint64>(shstrtab.size()));
        shstrtab.append(name.toUtf8());
        shstrtab.append('\0');
    }

    const QList<SymbolSpec> symbols =
        options.symbols.has_value() ? *options.symbols : defaultSymbols();
    QByteArray strtab("\0", 1);
    QHash<QString, quint64> stringOffsets;
    for (const SymbolSpec &symbol : symbols) {
        if (symbol.name.isEmpty()) {
            continue;
        }
        stringOffsets.insert(symbol.name, static_cast<quint64>(strtab.size()));
        strtab.append(symbol.name.toUtf8());
        strtab.append('\0');
    }

    QByteArray symtab;
    for (const SymbolSpec &symbol : symbols) {
        const quint8 info = static_cast<quint8>((symbol.bind << 4) | symbol.type);
        const quint32 nameOffset = static_cast<quint32>(stringOffsets.value(symbol.name, 0));
        if (is64) {
            append32(symtab, nameOffset, little);
            append8(symtab, info);
            append8(symtab, 0);
            append16(symtab, symbol.section, little);
            append64(symtab, symbol.value, little);
            append64(symtab, symbol.size, little);
        } else {
            append32(symtab, nameOffset, little);
            append32(symtab, static_cast<quint32>(symbol.value), little);
            append32(symtab, static_cast<quint32>(symbol.size), little);
            append8(symtab, info);
            append8(symtab, 0);
            append16(symtab, symbol.section, little);
        }
    }

    QByteArray note;
    if (options.buildId) {
        const QByteArray buildId = QByteArray::fromHex("deadbeef01020304");
        append32(note, 4, little);
        append32(note, static_cast<quint32>(buildId.size()), little);
        append32(note, 3, little);
        note.append("GNU", 3);
        note.append('\0');
        note.append(buildId);
        pad4(note);
    }

    QHash<QString, QByteArray> blobs;
    blobs.insert(QStringLiteral(".text"), QByteArray(options.textSize, '\x11'));
    blobs.insert(QStringLiteral(".data"), QByteArray(options.dataSize, '\x22'));
    blobs.insert(QStringLiteral(".symtab"), symtab);
    blobs.insert(QStringLiteral(".strtab"), strtab);
    blobs.insert(QStringLiteral(".shstrtab"), shstrtab);
    if (options.buildId) {
        blobs.insert(QStringLiteral(".note.gnu.build-id"), note);
    }

    struct SectionSpec {
        QString name;
        quint32 type = 0;
        quint64 flags = 0;
        quint64 addr = 0;
        quint64 size = 0;
        quint32 link = 0;
        quint32 info = 0;
        quint64 alignment = 0;
        quint64 entsize = 0;
    };
    QList<SectionSpec> specs{
        {QStringLiteral(".text"), 1, 0x6, 0x1000, static_cast<quint64>(options.textSize), 0, 0, 4, 0},
        {QStringLiteral(".data"), 1, 0x3, 0x2000, static_cast<quint64>(options.dataSize), 0, 0, 4, 0},
        {QStringLiteral(".bss"), 8, 0x3, 0x2010, static_cast<quint64>(options.bssSize), 0, 0, 4, 0},
        {QStringLiteral(".symtab"),
         2,
         0,
         0,
         static_cast<quint64>(symtab.size()),
         5,
         3,
         4,
         symsize},
        {QStringLiteral(".strtab"), 3, 0, 0, static_cast<quint64>(strtab.size()), 0, 0, 1, 0},
        {QStringLiteral(".shstrtab"), 3, 0, 0, static_cast<quint64>(shstrtab.size()), 0, 0, 1, 0},
    };
    if (options.buildId) {
        specs.append({QStringLiteral(".note.gnu.build-id"),
                      7,
                      0x2,
                      0x3000,
                      static_cast<quint64>(note.size()),
                      0,
                      0,
                      4,
                      0});
    }

    quint64 cursor = alignUp(ehsize + phnum * phentsize, 8);
    QHash<QString, quint64> offsets;
    for (const SectionSpec &spec : specs) {
        if (!blobs.contains(spec.name)) {
            continue;
        }
        cursor = alignUp(cursor, 4);
        offsets.insert(spec.name, cursor);
        cursor += static_cast<quint64>(blobs.value(spec.name).size());
    }
    const quint64 shoff = alignUp(cursor, 8);
    const quint64 total = shoff + shentsize * static_cast<quint64>(specs.size() + 1);
    QByteArray image(static_cast<qsizetype>(total), '\0');

    for (auto it = blobs.constBegin(); it != blobs.constEnd(); ++it) {
        const quint64 offset = offsets.value(it.key());
        const QByteArray &data = it.value();
        std::memcpy(image.data() + offset, data.constData(), static_cast<size_t>(data.size()));
    }

    if (options.withSegments) {
        const quint64 textOffset = offsets.value(QStringLiteral(".text"));
        const quint64 dataOffset = offsets.value(QStringLiteral(".data"));
        QByteArray loadText;
        QByteArray loadData;
        if (is64) {
            append32(loadText, 1, little);
            append32(loadText, 5, little);
            append64(loadText, textOffset, little);
            append64(loadText, 0x1000, little);
            append64(loadText, 0x1000, little);
            append64(loadText, static_cast<quint64>(options.textSize), little);
            append64(loadText, static_cast<quint64>(options.textSize), little);
            append64(loadText, 4, little);

            append32(loadData, 1, little);
            append32(loadData, 6, little);
            append64(loadData, dataOffset, little);
            append64(loadData, 0x2000, little);
            append64(loadData, 0x2000, little);
            append64(loadData, static_cast<quint64>(options.dataSize), little);
            append64(loadData, static_cast<quint64>(options.dataSize), little);
            append64(loadData, 8, little);
        } else {
            append32(loadText, 1, little);
            append32(loadText, static_cast<quint32>(textOffset), little);
            append32(loadText, 0x1000, little);
            append32(loadText, 0x1000, little);
            append32(loadText, static_cast<quint32>(options.textSize), little);
            append32(loadText, static_cast<quint32>(options.textSize), little);
            append32(loadText, 5, little);
            append32(loadText, 4, little);

            append32(loadData, 1, little);
            append32(loadData, static_cast<quint32>(dataOffset), little);
            append32(loadData, 0x2000, little);
            append32(loadData, 0x2000, little);
            append32(loadData, static_cast<quint32>(options.dataSize), little);
            append32(loadData, static_cast<quint32>(options.dataSize), little);
            append32(loadData, 6, little);
            append32(loadData, 8, little);
        }
        std::memcpy(image.data() + ehsize, loadText.constData(),
                    static_cast<size_t>(loadText.size()));
        std::memcpy(image.data() + ehsize + phentsize, loadData.constData(),
                    static_cast<size_t>(loadData.size()));
    }

    image[0] = '\x7f';
    image[1] = 'E';
    image[2] = 'L';
    image[3] = 'F';
    put8(image, 4, static_cast<quint8>(is64 ? 2 : 1));
    put8(image, 5, static_cast<quint8>(little ? 1 : 2));
    put8(image, 6, 1);
    put8(image, 7, 0);
    put8(image, 8, 0);

    put16(image, 16, 2, little); // ET_EXEC
    put16(image, 18, static_cast<quint16>(machine), little);
    put32(image, 20, 1, little);
    if (is64) {
        put64(image, 24, 0x1000, little);
        put64(image, 32, ehsize, little);
        put64(image, 40, shoff, little);
        put32(image, 48, 0x5000000, little);
        put16(image, 52, static_cast<quint16>(ehsize), little);
        put16(image, 54, static_cast<quint16>(phentsize), little);
        put16(image, 56, static_cast<quint16>(phnum), little);
        put16(image, 58, static_cast<quint16>(shentsize), little);
        put16(image, 60, static_cast<quint16>(specs.size() + 1), little);
        put16(image, 62, 6, little);
    } else {
        put32(image, 24, 0x1000, little);
        put32(image, 28, static_cast<quint32>(ehsize), little);
        put32(image, 32, static_cast<quint32>(shoff), little);
        put32(image, 36, 0x5000000, little);
        put16(image, 40, static_cast<quint16>(ehsize), little);
        put16(image, 42, static_cast<quint16>(phentsize), little);
        put16(image, 44, static_cast<quint16>(phnum), little);
        put16(image, 46, static_cast<quint16>(shentsize), little);
        put16(image, 48, static_cast<quint16>(specs.size() + 1), little);
        put16(image, 50, 6, little);
    }

    for (int index = 0; index < specs.size(); ++index) {
        const SectionSpec &spec = specs.at(index);
        const quint64 base = shoff + static_cast<quint64>(index + 1) * shentsize;
        const quint64 offset = offsets.value(spec.name, 0);
        if (is64) {
            put32(image, base + 0, static_cast<quint32>(nameOffsets.value(spec.name)), little);
            put32(image, base + 4, spec.type, little);
            put64(image, base + 8, spec.flags, little);
            put64(image, base + 16, spec.addr, little);
            put64(image, base + 24, offset, little);
            put64(image, base + 32, spec.size, little);
            put32(image, base + 40, spec.link, little);
            put32(image, base + 44, spec.info, little);
            put64(image, base + 48, spec.alignment, little);
            put64(image, base + 56, spec.entsize, little);
        } else {
            put32(image, base + 0, static_cast<quint32>(nameOffsets.value(spec.name)), little);
            put32(image, base + 4, spec.type, little);
            put32(image, base + 8, static_cast<quint32>(spec.flags), little);
            put32(image, base + 12, static_cast<quint32>(spec.addr), little);
            put32(image, base + 16, static_cast<quint32>(offset), little);
            put32(image, base + 20, static_cast<quint32>(spec.size), little);
            put32(image, base + 24, spec.link, little);
            put32(image, base + 28, spec.info, little);
            put32(image, base + 32, static_cast<quint32>(spec.alignment), little);
            put32(image, base + 36, static_cast<quint32>(spec.entsize), little);
        }
    }
    return image;
}

QByteArray corruptMagic(QByteArray data)
{
    data.replace(0, 6, "NOTELF");
    return data;
}

// ---- map fixture -----------------------------------------------------------------------

const char *kMapText = R"(Memory Configuration

Name             Origin             Length             Attributes
*default*        0x0000000000000000 0xffffffffffffffff
FLASH            0x08000000         0x00080000         xr
RAM              0x20000000         0x00020000         rw

Linker script and memory map

LOAD build/startup.o

.text           0x08000000      0x1234
 *(.text*)
 .text.main      0x08000000       0x100 build/main.o
                0x08000000                _stext = .
                0x08000020                main
                0x08000030                PROVIDE (__etext, .)
                0x08000040                PROVIDE_HIDDEN (hidden_alias = main)

.data           0x20000000      0x100
                0x20000000                _sdata = .
                0x20000000                counter = 0x10
                0x20000000                . = ALIGN (4);
                0x20000004                data_end

.bss            0x20000100      0x200
                0x20000100                __bss_start = .
this line is not a map line at all
                0x20000108                __bss_end

/* discarded input sections */
)";

// ---- fakes and helpers ----------------------------------------------------------------

class FakeReader final : public egt::firmware::IFileReader {
public:
    QHash<QString, QByteArray> files;
    QHash<QString, QString> failures;
    QList<QString> reads;

    QByteArray read(const QString &path) override
    {
        reads.append(path);
        if (failures.contains(path)) {
            throw egt::firmware::FileReadError(failures.value(path));
        }
        return files.value(path);
    }
};

/// Blocks inside read() until released, so the bounded request queue can be
/// observed deterministically.
class BlockingReader final : public egt::firmware::IFileReader {
public:
    std::atomic<int> reads{0};

    QByteArray read(const QString &) override
    {
        reads.fetch_add(1);
        std::unique_lock<std::mutex> lock(m_mutex);
        m_cv.wait(lock, [this] { return m_released; });
        return buildElf();
    }

    void release()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_released = true;
        }
        m_cv.notify_all();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_released = false;
};

class RecordingListener final : public egt::firmware::IFirmwareListener {
public:
    void onSnapshot(const FirmwareSnapshot &snapshot) override
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        m_snapshots.append(snapshot);
    }

    int count() const
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        return static_cast<int>(m_snapshots.size());
    }

    FirmwareSnapshot last() const
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        return m_snapshots.last();
    }

    QList<FirmwareSnapshot> all() const
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        return m_snapshots;
    }

private:
    mutable QMutex m_mutex;
    QList<FirmwareSnapshot> m_snapshots;
};

bool waitFor(const std::function<bool()> &predicate, int timeoutMs = 3000)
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

struct FakeApiState {
    FirmwareSnapshot snapshot;
    QList<egt::firmware::IFirmwareListener *> listeners;
    QList<QPair<QString, QString>> loaded;
    QStringList compared;
    int clearCalls = 0;
    int shutdownCalls = 0;
    std::optional<QString> loadError;
    std::optional<QString> compareError;
    bool closed = false;
};

class FakeApi final : public egt::firmware::IFirmwareApi {
public:
    explicit FakeApi(std::shared_ptr<FakeApiState> state = std::make_shared<FakeApiState>())
        : m_state(std::move(state))
    {
    }

    const std::shared_ptr<FakeApiState> &state() const { return m_state; }

    bool loadElf(const QString &path, QString *error) override
    {
        return record(QStringLiteral("elf"), path, error);
    }

    bool loadMap(const QString &path, QString *error) override
    {
        return record(QStringLiteral("map"), path, error);
    }

    bool compare(const QString &path, QString *error) override
    {
        if (m_state->closed) {
            setError(error, QStringLiteral("固件分析服务已关闭"));
            return false;
        }
        if (path.trimmed().isEmpty()) {
            setError(error, QStringLiteral("请选择基线文件"));
            return false;
        }
        if (!m_state->snapshot.elf && !m_state->snapshot.map) {
            setError(error, QStringLiteral("请先加载当前固件，再选择基线"));
            return false;
        }
        m_state->compared.append(path);
        if (m_state->compareError) {
            setError(error, *m_state->compareError);
            return false;
        }
        return true;
    }

    bool clearBaseline(QString *error) override
    {
        if (m_state->closed) {
            setError(error, QStringLiteral("固件分析服务已关闭"));
            return false;
        }
        m_state->clearCalls += 1;
        return true;
    }

    FirmwareSnapshot snapshot() const override { return m_state->snapshot; }

    void subscribe(egt::firmware::IFirmwareListener *listener) override
    {
        if (listener == nullptr) {
            throw std::invalid_argument("listener must not be null");
        }
        if (m_state->closed) {
            return;
        }
        m_state->listeners.append(listener);
    }

    void unsubscribe(egt::firmware::IFirmwareListener *listener) override
    {
        m_state->listeners.removeAll(listener);
    }

    void shutdown(double) override
    {
        m_state->closed = true;
        m_state->shutdownCalls += 1;
        m_state->listeners.clear();
    }

    void publishSnapshot(const FirmwareSnapshot &snapshot)
    {
        m_state->snapshot = snapshot;
        const auto listeners = m_state->listeners;
        for (egt::firmware::IFirmwareListener *listener : listeners) {
            listener->onSnapshot(snapshot);
        }
    }

private:
    static void setError(QString *error, const QString &message)
    {
        if (error != nullptr) {
            *error = message;
        }
    }

    bool record(const QString &kind, const QString &path, QString *error)
    {
        if (m_state->closed) {
            setError(error, QStringLiteral("固件分析服务已关闭"));
            return false;
        }
        if (path.trimmed().isEmpty()) {
            setError(error, QStringLiteral("请先选择要分析的文件"));
            return false;
        }
        m_state->loaded.append({kind, path});
        if (m_state->loadError) {
            setError(error, *m_state->loadError);
            return false;
        }
        return true;
    }

    std::shared_ptr<FakeApiState> m_state;
};

class FakeHost final : public egt::IToolHost {
public:
    QList<egt::PaneSpec> added;
    QHash<QString, QWidget *> panes;
    QStringList errors;
    QStringList logs;

    void addPane(const egt::PaneSpec &pane) override
    {
        added.append(pane);
        panes.insert(pane.id, pane.create(nullptr));
    }

    void removePane(const QString &id) override { panes.remove(id); }
    void setPaneTitle(const QString &, const QString &) override {}
    void reportError(const QString &message) override { errors.append(message); }
    void log(const QString &message) override { logs.append(message); }
    QString workspace() const override { return QString(); }
    egt::ServiceRegistry &services() override { return m_services; }

    bool hasPane(const QString &id) const { return panes.contains(id); }

private:
    egt::ServiceRegistry m_services;
};

egt::firmware::FirmwarePane::Pickers pickers(const QString &elf,
                                             const QString &map,
                                             const QString &baseline,
                                             const QString &pickerError = QString())
{
    auto make = [pickerError](const QString &path) {
        return [path, pickerError](QWidget *) -> QString {
            if (!pickerError.isEmpty()) {
                throw std::runtime_error(pickerError.toStdString());
            }
            return path;
        };
    };
    return {make(elf), make(map), make(baseline)};
}

// ---- snapshots -------------------------------------------------------------------------

FirmwareSnapshot elfSnapshot(const QString &path = QStringLiteral("/tmp/fw.elf"), int textSize = 0x20)
{
    ElfOptions options;
    options.textSize = textSize;
    FirmwareSnapshot snapshot;
    snapshot.revision = 1;
    snapshot.sourcePath = path;
    snapshot.sourceKind = QStringLiteral("elf");
    snapshot.elf = std::make_shared<ElfReport>(parseElf(buildElf(options), path));
    return snapshot;
}

FirmwareSnapshot mapSnapshot(const QString &path = QStringLiteral("/tmp/fw.map"))
{
    FirmwareSnapshot snapshot;
    snapshot.revision = 1;
    snapshot.sourcePath = path;
    snapshot.sourceKind = QStringLiteral("map");
    snapshot.map = std::make_shared<MapReport>(parseMap(QByteArray(kMapText), path));
    return snapshot;
}

QList<SymbolSpec> diffBaselineSymbols()
{
    return {
        {QString(), 0, 0, 0, 0, 0},
        {QStringLiteral("main"), 0x1000, 0x18, 1, 2, 1},
        {QStringLiteral("helper"), 0x1018, 0x08, 0, 2, 1},
        {QStringLiteral("counter"), 0x2000, 0x04, 1, 1, 2},
        {QStringLiteral("external"), 0, 0, 1, 2, 0},
    };
}

QList<SymbolSpec> diffCurrentSymbols()
{
    return {
        {QString(), 0, 0, 0, 0, 0},
        {QStringLiteral("main"), 0x1000, 0x20, 1, 2, 1},
        {QStringLiteral("helper"), 0x1018, 0x04, 0, 2, 1},
        {QStringLiteral("new_func"), 0x1020, 0x10, 1, 2, 1},
        {QStringLiteral("external"), 0, 0, 1, 2, 0},
    };
}

FirmwareSnapshot diffSnapshot(const QString &path = QStringLiteral("/tmp/fw.elf"),
                              const QString &baselinePath = QStringLiteral("/tmp/old.elf"))
{
    ElfOptions baselineOptions;
    baselineOptions.symbols = diffBaselineSymbols();
    baselineOptions.textSize = 0x10;
    ElfOptions currentOptions;
    currentOptions.symbols = diffCurrentSymbols();
    currentOptions.textSize = 0x30;
    const ElfReport baseline = parseElf(buildElf(baselineOptions), baselinePath);
    const ElfReport current = parseElf(buildElf(currentOptions), path);

    FirmwareSnapshot snapshot;
    snapshot.revision = 2;
    snapshot.sourcePath = path;
    snapshot.sourceKind = QStringLiteral("elf");
    snapshot.elf = std::make_shared<ElfReport>(current);
    snapshot.baselinePath = baselinePath;
    snapshot.baselineKind = QStringLiteral("elf");
    snapshot.baselineElf = std::make_shared<ElfReport>(baseline);
    snapshot.diff = std::make_shared<FirmwareDiff>(compareElf(baseline, current));
    return snapshot;
}

QString writeTempFile(QTemporaryDir &dir, const QString &name, const QByteArray &bytes)
{
    const QString path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return QString();
    }
    file.write(bytes);
    file.close();
    return path;
}

quint16 readU16(const QByteArray &data, qsizetype offset)
{
    quint16 value = 0;
    std::memcpy(&value, data.constData() + offset, sizeof(value));
    return qFromLittleEndian(value);
}

quint32 readU32(const QByteArray &data, qsizetype offset)
{
    quint32 value = 0;
    std::memcpy(&value, data.constData() + offset, sizeof(value));
    return qFromLittleEndian(value);
}

int rowOf(QTableWidget *table, const QString &name)
{
    for (int row = 0; row < table->rowCount(); ++row) {
        if (table->item(row, 0) != nullptr && table->item(row, 0)->text() == name) {
            return row;
        }
    }
    return -1;
}

} // namespace

class TestFirmware : public QObject {
    Q_OBJECT

private slots:
    // ELF
    void elf32LittleEndian();
    void elf64BigEndian();
    void elfOptionalParts();
    void elfRejections();

    // map
    void mapParsesRegionsSectionsSymbols();
    void mapSymbolSizesAndNoise();
    void mapRejectionsAndFormats();

    // infrastructure
    void fileReaderReadsAndRefuses();
    void formatSnifferClassifies();

    // service / worker
    void serviceLoadsElf();
    void serviceLoadsMap();
    void serviceBadFileKeepsOldReport();
    void serviceReadFailureIsVerbatim();
    void serviceRefusesEmptyPaths();
    void serviceRefusesAnOversizedFile();
    void serviceShutdownIsIdempotent();
    void serviceCompareAndClear();
    void serviceCompareMismatchAndFailures();
    void serviceListenerFailureDoesNotStarveOthers();
    void serviceBoundedQueueRefusesExtraRequests();
    void compositionReadsARealTempFile();

    // pane
    void paneEmptyState();
    void paneElfSnapshot();
    void paneMapSnapshot();
    void paneOpeningAndErrors();
    void paneLoadingAndErrors();
    void paneTruncatesAndFilters();
    void paneCompareActions();
    void paneDiffTab();

    // module
    void moduleActivatesAndDeactivates();
    void moduleReactivatesAfterDeactivate();
    void moduleFactoryIdentity();
};

// ---------------------------------------------------------------------------------------
// ELF
// ---------------------------------------------------------------------------------------

void TestFirmware::elf32LittleEndian()
{
    const ElfReport report = parseElf(buildElf(), QStringLiteral("/tmp/fw.elf"));
    QCOMPARE(report.path, QStringLiteral("/tmp/fw.elf"));
    QCOMPARE(report.classBits, 32);
    QCOMPARE(report.endian, QStringLiteral("little"));
    QCOMPARE(report.fileType, QStringLiteral("EXEC"));
    QCOMPARE(report.machine, QStringLiteral("ARM"));
    QVERIFY(report.machineDetail.contains(QStringLiteral("Cortex-M")));
    QCOMPARE(report.entry, quint64(0x1000));
    QCOMPARE(report.flags, quint64(0x5000000));
    QCOMPARE(report.osabi, QStringLiteral("SYSV"));

    QCOMPARE(static_cast<int>(report.sections.size()), 8); // seven named + the null section

    const auto sectionByName = [&report](const QString &name) -> const ElfSection * {
        for (const ElfSection &section : report.sections) {
            if (section.name == name) {
                return &section;
            }
        }
        return nullptr;
    };
    const ElfSection *text = sectionByName(QStringLiteral(".text"));
    QVERIFY(text != nullptr);
    QCOMPARE(text->typeName, QStringLiteral("PROGBITS"));
    QCOMPARE(text->flagsNames, QStringList({QStringLiteral("ALLOC"), QStringLiteral("EXEC")}));
    QCOMPARE(text->flagsText(), QStringLiteral("ALLOC|EXEC"));
    QCOMPARE(text->addr, quint64(0x1000));
    QCOMPARE(text->size, quint64(0x20));
    QCOMPARE(text->entsize, quint64(0));
    const ElfSection *bss = sectionByName(QStringLiteral(".bss"));
    QVERIFY(bss != nullptr);
    QCOMPARE(bss->typeName, QStringLiteral("NOBITS"));
    const ElfSection *symtab = sectionByName(QStringLiteral(".symtab"));
    QVERIFY(symtab != nullptr);
    QCOMPARE(symtab->typeName, QStringLiteral("SYMTAB"));
    QCOMPARE(symtab->entsize, quint64(16));
    QCOMPARE(sectionByName(QStringLiteral(".shstrtab"))->typeName, QStringLiteral("STRTAB"));

    QCOMPARE(static_cast<int>(report.segments.size()), 2);
    QCOMPARE(report.segments.at(0).typeName, QStringLiteral("LOAD"));
    QCOMPARE(report.segments.at(0).vaddr, quint64(0x1000));
    QCOMPARE(report.segments.at(0).filesz, quint64(0x20));
    QCOMPARE(report.segments.at(0).flagsNames,
             QStringList({QStringLiteral("READ"), QStringLiteral("EXEC")}));
    QCOMPARE(report.segments.at(1).vaddr, quint64(0x2000));
    QCOMPARE(report.segments.at(1).flagsNames,
             QStringList({QStringLiteral("READ"), QStringLiteral("WRITE")}));

    QCOMPARE(static_cast<int>(report.symbols.size()), 5);
    const auto symbolByName = [&report](const QString &name) -> const ElfSymbol * {
        for (const ElfSymbol &symbol : report.symbols) {
            if (symbol.name == name) {
                return &symbol;
            }
        }
        return nullptr;
    };
    const ElfSymbol *main = symbolByName(QStringLiteral("main"));
    QVERIFY(main != nullptr);
    QCOMPARE(main->value, quint64(0x1000));
    QCOMPARE(main->size, quint64(0x18));
    QCOMPARE(main->typeName, QStringLiteral("FUNC"));
    QCOMPARE(main->bindName, QStringLiteral("GLOBAL"));
    QCOMPARE(main->sectionIndex, quint32(1));
    QCOMPARE(main->sectionName, QStringLiteral(".text"));
    QCOMPARE(main->table, QStringLiteral("symtab"));
    QCOMPARE(symbolByName(QStringLiteral("helper"))->bindName, QStringLiteral("LOCAL"));
    QCOMPARE(symbolByName(QStringLiteral("counter"))->typeName, QStringLiteral("OBJECT"));
    QCOMPARE(symbolByName(QStringLiteral("counter"))->sectionName, QStringLiteral(".data"));
    QCOMPARE(symbolByName(QStringLiteral("external"))->sectionName, QStringLiteral("UNDEF"));

    QCOMPARE(report.functionCount, 3); // main, helper, external
    QCOMPARE(report.objectCount, 2);   // counter, bss_buf
    QVERIFY(report.buildId.has_value());
    QCOMPARE(*report.buildId, QStringLiteral("deadbeef01020304"));

    // .text 0x20 + .data 0x10 + .bss 0x40 + note (12 + 4 + 8)
    QCOMPARE(report.allocBytes, quint64(136));
    QCOMPARE(static_cast<int>(report.topSymbols.size()), 4);
    QCOMPARE(report.topSymbols.at(0).name, QStringLiteral("bss_buf"));
    QCOMPARE(report.topSymbols.at(1).name, QStringLiteral("main"));
    QCOMPARE(report.topSymbols.at(2).name, QStringLiteral("helper"));
    QCOMPARE(report.topSymbols.at(3).name, QStringLiteral("counter"));
    QCOMPARE(static_cast<int>(report.sectionSizes.size()), 7);
    QCOMPARE(static_cast<int>(report.symbolSections.size()), 3);
    QCOMPARE(report.symbolSections.at(0).name, QStringLiteral(".bss"));
    QCOMPARE(report.symbolSections.at(0).symbolBytes, quint64(0x40));
    QCOMPARE(report.symbolSections.at(0).symbolCount, 1);
    QCOMPARE(report.symbolSections.at(1).name, QStringLiteral(".text"));
    QCOMPARE(report.symbolSections.at(1).symbolBytes, quint64(0x20));
    QCOMPARE(report.symbolSections.at(1).symbolCount, 2);
    QCOMPARE(report.symbolSections.at(2).name, QStringLiteral(".data"));
}

void TestFirmware::elf64BigEndian()
{
    ElfOptions options;
    options.bits = 64;
    options.little = false;
    const ElfReport report = parseElf(buildElf(options), QStringLiteral("/tmp/big.elf"));
    QCOMPARE(report.classBits, 64);
    QCOMPARE(report.endian, QStringLiteral("big"));
    QCOMPARE(report.machine, QStringLiteral("AArch64"));
    QCOMPARE(report.entry, quint64(0x1000));
    QCOMPARE(static_cast<int>(report.segments.size()), 2);
    QCOMPARE(report.segments.at(0).typeName, QStringLiteral("LOAD"));
    QCOMPARE(report.segments.at(0).vaddr, quint64(0x1000));
    QCOMPARE(report.segments.at(0).filesz, quint64(0x20));
    QCOMPARE(report.symbols.at(0).name, QStringLiteral("main"));
    QCOMPARE(report.symbols.at(0).value, quint64(0x1000));
    QVERIFY(report.buildId.has_value());
    QCOMPARE(*report.buildId, QStringLiteral("deadbeef01020304"));

    qint64 symtabEntsize = 0;
    for (const ElfSection &section : report.sections) {
        if (section.name == QLatin1String(".symtab")) {
            symtabEntsize = static_cast<qint64>(section.entsize);
        }
    }
    QCOMPARE(symtabEntsize, qint64(24));

    ElfOptions big32;
    big32.bits = 32;
    big32.little = false;
    const ElfReport report32 = parseElf(buildElf(big32));
    QCOMPARE(report32.classBits, 32);
    QCOMPARE(report32.endian, QStringLiteral("big"));
    QCOMPARE(report32.symbols.at(0).name, QStringLiteral("main"));
    QCOMPARE(report32.symbols.at(0).value, quint64(0x1000));
}

void TestFirmware::elfOptionalParts()
{
    ElfOptions noBuildId;
    noBuildId.buildId = false;
    const ElfReport report = parseElf(buildElf(noBuildId));
    QVERIFY(!report.buildId.has_value());
    for (const ElfSection &section : report.sections) {
        QVERIFY(section.name != QLatin1String(".note.gnu.build-id"));
    }

    ElfOptions noSegments;
    noSegments.withSegments = false;
    const ElfReport noSeg = parseElf(buildElf(noSegments));
    QCOMPARE(static_cast<int>(noSeg.segments.size()), 0);
    QVERIFY(!noSeg.symbols.isEmpty());

    // Relabel .symtab as .dynsym: the symbols must be read and tagged.
    ElfReport original = parseElf(buildElf());
    int symtabIndex = -1;
    for (const ElfSection &section : original.sections) {
        if (section.name == QLatin1String(".symtab")) {
            symtabIndex = section.index;
        }
    }
    QVERIFY(symtabIndex > 0);
    QByteArray data = buildElf();
    const quint32 shoff = readU32(data, 32);
    const quint16 shentsize = readU16(data, 46);
    const qsizetype entry = static_cast<qsizetype>(shoff + symtabIndex * shentsize);
    put32(data, entry + 4, 11, true); // SHT_DYNSYM
    const ElfReport changed = parseElf(data);
    QVERIFY(!changed.symbols.isEmpty());
    for (const ElfSymbol &symbol : changed.symbols) {
        QCOMPARE(symbol.table, QStringLiteral("dynsym"));
    }
}

void TestFirmware::elfRejections()
{
    try {
        parseElf(QByteArray("\x7f" "EL", 3));
    } catch (const ElfError &error) {
        QVERIFY(error.message().contains(QStringLiteral("太短")));
    }

    try {
        parseElf(corruptMagic(buildElf()));
        QFAIL("corrupt magic must be refused");
    } catch (const ElfError &error) {
        QVERIFY(error.message().contains(QStringLiteral("魔数")));
    }

    QByteArray badClass = buildElf();
    badClass[4] = 3;
    try {
        parseElf(badClass);
        QFAIL("unknown class must be refused");
    } catch (const ElfError &error) {
        QVERIFY(error.message().contains(QStringLiteral("位宽")));
    }

    QByteArray badData = buildElf();
    badData[5] = 7;
    try {
        parseElf(badData);
        QFAIL("unknown data encoding must be refused");
    } catch (const ElfError &error) {
        QVERIFY(error.message().contains(QStringLiteral("编码")));
    }

    try {
        parseElf(buildElf().left(40));
        QFAIL("truncated header must be refused");
    } catch (const ElfError &error) {
        QVERIFY(error.message().contains(QStringLiteral("截断"))
                || error.message().contains(QStringLiteral("文件头")));
    }

    try {
        parseElf(buildElf().left(buildElf().size() - 8));
        QFAIL("truncated section table must be refused");
    } catch (const ElfError &error) {
        QVERIFY(error.message().contains(QStringLiteral("截断")));
    }

    QByteArray badEntrySize = buildElf();
    put16(badEntrySize, 16 + 30, 0, true);
    try {
        parseElf(badEntrySize);
        QFAIL("a zero section entry size must be refused");
    } catch (const ElfError &error) {
        QVERIFY(error.message().contains(QStringLiteral("节头表项大小")));
    }

    const ElfReport report = parseElf(buildElf());
    int symtabIndex = -1;
    for (const ElfSection &section : report.sections) {
        if (section.name == QLatin1String(".symtab")) {
            symtabIndex = section.index;
        }
    }
    QVERIFY(symtabIndex > 0);
    QByteArray truncatedSymbols = buildElf();
    const quint32 shoff = readU32(truncatedSymbols, 32);
    const quint16 shentsize = readU16(truncatedSymbols, 46);
    const qsizetype entry = static_cast<qsizetype>(shoff + symtabIndex * shentsize);
    put32(truncatedSymbols, entry + 16, static_cast<quint32>(truncatedSymbols.size() + 64), true);
    try {
        parseElf(truncatedSymbols);
        QFAIL("a symbol table past the end must be refused");
    } catch (const ElfError &error) {
        QVERIFY(error.message().contains(QStringLiteral("截断")));
    }
}

// ---------------------------------------------------------------------------------------
// map
// ---------------------------------------------------------------------------------------

void TestFirmware::mapParsesRegionsSectionsSymbols()
{
    const MapReport report = parseMap(QByteArray(kMapText), QStringLiteral("firmware.map"));
    QCOMPARE(report.path, QStringLiteral("firmware.map"));
    QCOMPARE(static_cast<int>(report.regions.size()), 3);
    QCOMPARE(report.regions.at(0).name, QStringLiteral("*default*"));
    QCOMPARE(report.regions.at(0).length, quint64(0xFFFFFFFFFFFFFFFFULL));
    QCOMPARE(report.regions.at(1).name, QStringLiteral("FLASH"));
    QCOMPARE(report.regions.at(1).origin, quint64(0x08000000));
    QCOMPARE(report.regions.at(1).length, quint64(0x00080000));
    QCOMPARE(report.regions.at(1).attributes, QStringLiteral("xr"));
    QCOMPARE(report.regions.at(2).attributes, QStringLiteral("rw"));

    QCOMPARE(static_cast<int>(report.sections.size()), 3);
    QCOMPARE(report.sections.at(0).name, QStringLiteral(".text"));
    QCOMPARE(report.sections.at(0).address, quint64(0x08000000));
    QCOMPARE(report.sections.at(0).size, quint64(0x1234));
    QCOMPARE(report.sections.at(0).line, 12);
    QCOMPARE(report.sections.at(1).name, QStringLiteral(".data"));
    QCOMPARE(report.sections.at(2).name, QStringLiteral(".bss"));
    QCOMPARE(report.totalSectionSize, quint64(0x1234 + 0x100 + 0x200));

    QCOMPARE(static_cast<int>(report.symbols.size()), 9);
    const auto symbolByName = [&report](const QString &name) -> const MapSymbol * {
        for (const MapSymbol &symbol : report.symbols) {
            if (symbol.name == name) {
                return &symbol;
            }
        }
        return nullptr;
    };
    const MapSymbol *stext = symbolByName(QStringLiteral("_stext"));
    QVERIFY(stext != nullptr);
    QCOMPARE(stext->address, quint64(0x08000000));
    QVERIFY(stext->expression.has_value());
    QCOMPARE(*stext->expression, QStringLiteral("."));
    QVERIFY(stext->section.has_value());
    QCOMPARE(*stext->section, QStringLiteral(".text"));
    QCOMPARE(symbolByName(QStringLiteral("main"))->section.value(), QStringLiteral(".text"));
    QCOMPARE(symbolByName(QStringLiteral("__etext"))->provides, true);
    QCOMPARE(symbolByName(QStringLiteral("hidden_alias"))->provides, true);
    QCOMPARE(symbolByName(QStringLiteral("counter"))->expression.value(), QStringLiteral("0x10"));
    QCOMPARE(symbolByName(QStringLiteral("counter"))->section.value(), QStringLiteral(".data"));
    QCOMPARE(symbolByName(QStringLiteral("__bss_end"))->section.value(), QStringLiteral(".bss"));

    QCOMPARE(static_cast<int>(report.topSymbols.size()), 9);
    QCOMPARE(report.topSymbols.at(0).name, QStringLiteral("_stext"));
    QCOMPARE(report.topSymbols.at(1).name, QStringLiteral("main"));
}

void TestFirmware::mapSymbolSizesAndNoise()
{
    const MapReport report = parseMap(QByteArray("Linker script and memory map\n"
                                                 ".text 0x08000000 0x100\n"
                                                 "                0x08000000                0x8 sized_symbol\n"
                                                 "                0x08000008                plain_symbol\n"));
    QCOMPARE(static_cast<int>(report.symbols.size()), 2);
    QCOMPARE(report.symbols.at(0).name, QStringLiteral("sized_symbol"));
    QVERIFY(report.symbols.at(0).size.has_value());
    QCOMPARE(*report.symbols.at(0).size, quint64(8));
    QCOMPARE(report.symbols.at(0).section.value(), QStringLiteral(".text"));
    QCOMPARE(report.topSymbols.at(0).name, QStringLiteral("sized_symbol"));

    const MapReport objectOnly = parseMap(QByteArray("Linker script and memory map\n"
                                                     ".text 0x08000000 0x100\n"
                                                     "                0x08000000                0x8 build/main.o\n"));
    QCOMPARE(static_cast<int>(objectOnly.symbols.size()), 0);
    QCOMPARE(static_cast<int>(objectOnly.sections.size()), 1);
}

void TestFirmware::mapRejectionsAndFormats()
{
    try {
        parseMap(QByteArray("hello\nworld\n"));
        QFAIL("unrecognised text must be refused");
    } catch (const egt::firmware::MapError &error) {
        QVERIFY(error.message().contains(QStringLiteral("第 1 行")));
        QVERIFY(error.message().contains(QStringLiteral("无法识别")));
        QVERIFY(error.line().has_value());
        QCOMPARE(*error.line(), 1);
    }

    try {
        parseMap(QByteArray("\n\n"));
        QFAIL("an empty map must be refused");
    } catch (const egt::firmware::MapError &error) {
        QVERIFY(error.message().contains(QStringLiteral("空")));
    }

    try {
        parseMap(QByteArray("\x7f" "ELF" "\0\1\2", 8));
        QFAIL("binary input must be refused");
    } catch (const egt::firmware::MapError &error) {
        QVERIFY(error.message().contains(QStringLiteral("NUL")));
    }

    const MapReport memoryOnly = parseMap(QByteArray("Memory Configuration\n\n"
                                                     "Name Origin Length Attributes\n"
                                                     "FLASH 0x08000000 0x1000 xr\n"));
    QCOMPARE(static_cast<int>(memoryOnly.regions.size()), 1);
    QCOMPARE(static_cast<int>(memoryOnly.sections.size()), 0);
    QCOMPARE(static_cast<int>(memoryOnly.symbols.size()), 0);

    const MapReport bytes = parseMap(QByteArray(kMapText));
    QCOMPARE(static_cast<int>(bytes.sections.size()), 3);
    const MapReport bom = parseMap(QString(QChar(0xFEFF)) + QString::fromUtf8(kMapText));
    QCOMPARE(static_cast<int>(bom.regions.size()), 3);

    const MapReport ramfunc = parseMap(QByteArray("Linker script and memory map\n"
                                                  ".ramfunc 0x20000000 0x20 load address 0x08005000\n"
                                                  "                0x20000000                _ramfunc_start = .\n"));
    QCOMPARE(static_cast<int>(ramfunc.sections.size()), 1);
    QCOMPARE(ramfunc.sections.at(0).name, QStringLiteral(".ramfunc"));
    QCOMPARE(ramfunc.sections.at(0).address, quint64(0x20000000));
    QCOMPARE(ramfunc.sections.at(0).size, quint64(0x20));
    QCOMPARE(ramfunc.symbols.at(0).section.value(), QStringLiteral(".ramfunc"));

    const MapReport decimal = parseMap(QByteArray("Memory Configuration\n\n"
                                                  "Name Origin Length Attributes\n"
                                                  "RAM 2048 4096 rw\n"));
    QCOMPARE(decimal.regions.at(0).origin, quint64(2048));
    QCOMPARE(decimal.regions.at(0).length, quint64(4096));

    // A number that does not fit the C++ 64-bit model is skipped rather than
    // wrapped; the neighbouring region still parses. (Python's ints are
    // unbounded, so this is a documented C++ limit, not a Python behaviour.)
    const MapReport overflow = parseMap(QByteArray("Memory Configuration\n\n"
                                                   "Name Origin Length Attributes\n"
                                                   "BIG 0x1 0x10000000000000000 xr\n"
                                                   "FLASH 0x2 0x10 xr\n"));
    QCOMPARE(static_cast<int>(overflow.regions.size()), 1);
    QCOMPARE(overflow.regions.at(0).name, QStringLiteral("FLASH"));
}

// ---------------------------------------------------------------------------------------
// infrastructure
// ---------------------------------------------------------------------------------------

void TestFirmware::fileReaderReadsAndRefuses()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray elf = buildElf();
    const QString path = writeTempFile(dir, QStringLiteral("fw.elf"), elf);
    QVERIFY(!path.isEmpty());

    egt::firmware::FirmwareFileReader reader;
    QCOMPARE(reader.maxBytes(), egt::firmware::kMaxFileBytes);
    QCOMPARE(reader.read(path), elf);

    const QString emptyPath = writeTempFile(dir, QStringLiteral("empty.map"), QByteArray());
    QCOMPARE(reader.read(emptyPath), QByteArray());

    const QString exactPath = writeTempFile(dir, QStringLiteral("exact.bin"), QByteArray(16, 'x'));
    egt::firmware::FirmwareFileReader exact(16);
    QCOMPARE(exact.read(exactPath), QByteArray(16, 'x'));

    const QString bigPath = writeTempFile(dir, QStringLiteral("big.bin"), QByteArray(32, 'x'));
    try {
        exact.read(bigPath);
        QFAIL("a file over the limit must be refused");
    } catch (const egt::firmware::FileReadError &error) {
        QVERIFY(error.message().contains(QStringLiteral("文件过大")));
        QVERIFY(error.message().contains(bigPath));
        QVERIFY(error.message().contains(QStringLiteral("16")));
    }

    try {
        reader.read(dir.filePath(QStringLiteral("missing.elf")));
        QFAIL("a missing file must be refused");
    } catch (const egt::firmware::FileReadError &error) {
        QVERIFY(error.message().contains(QStringLiteral("文件不存在")));
    }

    try {
        reader.read(dir.path());
        QFAIL("a directory must be refused");
    } catch (const egt::firmware::FileReadError &error) {
        QVERIFY(error.message().contains(QStringLiteral("目录")));
    }

    try {
        reader.read(QStringLiteral("   "));
        QFAIL("an empty path must be refused");
    } catch (const egt::firmware::FileReadError &error) {
        QVERIFY(error.message().contains(QStringLiteral("为空")));
    }

    try {
        reader.read(QString(5, QChar(u'\0')));
        QFAIL("a path with an embedded NUL must be refused");
    } catch (const egt::firmware::FileReadError &error) {
        QVERIFY(error.message().contains(QStringLiteral("路径无效")));
    }

    bool rejected = false;
    try {
        egt::firmware::FirmwareFileReader invalid(0);
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    QVERIFY(rejected);
}

void TestFirmware::formatSnifferClassifies()
{
    QCOMPARE(egt::firmware::sniffFormat(buildElf()), FirmwareFormat::Elf);
    QCOMPARE(egt::firmware::sniffFormat(QByteArray(kMapText)), FirmwareFormat::Map);
    QCOMPARE(egt::firmware::sniffFormat(QByteArray("just some text\n")), FirmwareFormat::Unknown);
    QCOMPARE(egt::firmware::sniffFormat(QByteArray("\x01\0binary", 8)), FirmwareFormat::Unknown);
}

// ---------------------------------------------------------------------------------------
// service / worker
// ---------------------------------------------------------------------------------------

void TestFirmware::serviceLoadsElf()
{
    auto reader = std::make_shared<FakeReader>();
    reader->files.insert(QStringLiteral("/tmp/fw.elf"), buildElf());
    egt::firmware::FirmwareService service(reader);
    RecordingListener listener;
    service.subscribe(&listener);

    QVERIFY(service.loadElf(QStringLiteral("/tmp/fw.elf")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    const FirmwareSnapshot snapshot = service.snapshot();
    QCOMPARE(snapshot.sourceKind.value(), QStringLiteral("elf"));
    QCOMPARE(snapshot.sourcePath.value(), QStringLiteral("/tmp/fw.elf"));
    QVERIFY(snapshot.elf != nullptr);
    QVERIFY(snapshot.map == nullptr);
    QVERIFY(!snapshot.error.has_value());
    QVERIFY(snapshot.revision >= 2);

    const QList<FirmwareSnapshot> snapshots = listener.all();
    QVERIFY(!snapshots.isEmpty());
    QVERIFY(snapshots.first().loading);
    QVERIFY(!snapshots.last().loading);
    quint64 previous = 0;
    for (const FirmwareSnapshot &item : snapshots) {
        QVERIFY(item.revision >= previous);
        previous = item.revision;
    }
    service.shutdown(2.0);
}

void TestFirmware::serviceLoadsMap()
{
    auto reader = std::make_shared<FakeReader>();
    reader->files.insert(QStringLiteral("/tmp/fw.map"), QByteArray(kMapText));
    egt::firmware::FirmwareService service(reader);
    QVERIFY(service.loadMap(QStringLiteral("/tmp/fw.map")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    const FirmwareSnapshot snapshot = service.snapshot();
    QCOMPARE(snapshot.sourceKind.value(), QStringLiteral("map"));
    QVERIFY(snapshot.map != nullptr);
    QVERIFY(snapshot.elf == nullptr);
    QCOMPARE(snapshot.map->regions.at(0).name, QStringLiteral("*default*"));
    service.shutdown(2.0);
}

void TestFirmware::serviceBadFileKeepsOldReport()
{
    auto reader = std::make_shared<FakeReader>();
    reader->files.insert(QStringLiteral("good.elf"), buildElf());
    egt::firmware::FirmwareService service(reader);
    QVERIFY(service.loadElf(QStringLiteral("good.elf")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    const std::shared_ptr<const ElfReport> old = service.snapshot().elf;
    QVERIFY(old != nullptr);

    reader->files.insert(QStringLiteral("bad.elf"), QByteArray("not an elf"));
    QVERIFY(service.loadElf(QStringLiteral("bad.elf")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    const FirmwareSnapshot snapshot = service.snapshot();
    QVERIFY(snapshot.error.has_value());
    QVERIFY(snapshot.error->contains(QStringLiteral("bad.elf")));
    QVERIFY(snapshot.error->contains(QStringLiteral("ELF")));
    QVERIFY(snapshot.elf == old);
    QCOMPARE(snapshot.sourcePath.value(), QStringLiteral("good.elf"));
    QVERIFY(!snapshot.pendingPath.has_value());
    service.shutdown(2.0);
}

void TestFirmware::serviceReadFailureIsVerbatim()
{
    auto reader = std::make_shared<FakeReader>();
    reader->failures.insert(QStringLiteral("missing.elf"),
                            QStringLiteral("文件不存在：missing.elf"));
    egt::firmware::FirmwareService service(reader);
    QVERIFY(service.loadElf(QStringLiteral("missing.elf")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    const FirmwareSnapshot snapshot = service.snapshot();
    QVERIFY(snapshot.error.has_value());
    QCOMPARE(*snapshot.error, QStringLiteral("文件不存在：missing.elf"));
    QVERIFY(snapshot.elf == nullptr);
    service.shutdown(2.0);
}

void TestFirmware::serviceRefusesEmptyPaths()
{
    auto reader = std::make_shared<FakeReader>();
    egt::firmware::FirmwareService service(reader);
    QString error;
    QVERIFY(!service.loadElf(QStringLiteral("   "), &error));
    QVERIFY(error.contains(QStringLiteral("选择")));
    QVERIFY(!service.loadMap(QString(), &error));
    QVERIFY(error.contains(QStringLiteral("选择")));
    QVERIFY(!service.compare(QStringLiteral("   "), &error));
    QVERIFY(error.contains(QStringLiteral("基线")));
    QVERIFY(!service.compare(QStringLiteral("/tmp/old.elf"), &error));
    QVERIFY(error.contains(QStringLiteral("先加载当前固件")));
    QCOMPARE(static_cast<int>(reader->reads.size()), 0);
    service.shutdown(2.0);
}

void TestFirmware::serviceRefusesAnOversizedFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeTempFile(dir, QStringLiteral("big.elf"), QByteArray(32, 'x'));
    QVERIFY(!path.isEmpty());
    auto reader = std::make_shared<egt::firmware::FirmwareFileReader>(16);
    egt::firmware::FirmwareService service(reader);
    QString error;
    QVERIFY(service.loadElf(path, &error));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    const FirmwareSnapshot snapshot = service.snapshot();
    QVERIFY(snapshot.error.has_value());
    QVERIFY(snapshot.error->contains(QStringLiteral("文件过大")));
    QVERIFY(snapshot.elf == nullptr);
    service.shutdown(2.0);
}

void TestFirmware::serviceShutdownIsIdempotent()
{
    auto reader = std::make_shared<FakeReader>();
    egt::firmware::FirmwareService service(reader);
    service.shutdown(2.0);
    service.shutdown(2.0);
    QString error;
    QVERIFY(!service.loadElf(QStringLiteral("anything.elf"), &error));
    QVERIFY(error.contains(QStringLiteral("已关闭")));
    QVERIFY(!service.compare(QStringLiteral("old.elf"), &error));
    QVERIFY(error.contains(QStringLiteral("已关闭")));
    QVERIFY(!service.clearBaseline(&error));
    QVERIFY(error.contains(QStringLiteral("已关闭")));
    QVERIFY(service.snapshot().revision >= 0);
}

void TestFirmware::serviceCompareAndClear()
{
    auto reader = std::make_shared<FakeReader>();
    ElfOptions currentOptions;
    currentOptions.textSize = 0x40;
    reader->files.insert(QStringLiteral("new.elf"), buildElf(currentOptions));
    egt::firmware::FirmwareService service(reader);
    QVERIFY(service.loadElf(QStringLiteral("new.elf")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    QVERIFY(service.snapshot().elf != nullptr);

    ElfOptions baselineOptions;
    baselineOptions.textSize = 0x20;
    reader->files.insert(QStringLiteral("old.elf"), buildElf(baselineOptions));
    RecordingListener listener;
    service.subscribe(&listener);
    QVERIFY(service.compare(QStringLiteral("old.elf")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    FirmwareSnapshot snapshot = service.snapshot();
    QVERIFY(!snapshot.error.has_value());
    QCOMPARE(snapshot.baselinePath.value(), QStringLiteral("old.elf"));
    QCOMPARE(snapshot.baselineKind.value(), QStringLiteral("elf"));
    QVERIFY(snapshot.baselineElf != nullptr);
    QVERIFY(snapshot.baselineMap == nullptr);
    QVERIFY(snapshot.diff != nullptr);
    QCOMPARE(snapshot.diff->kind, QStringLiteral("elf"));
    QCOMPARE(snapshot.diff->summary.currentPath, QStringLiteral("new.elf"));
    QCOMPARE(snapshot.diff->summary.baselinePath, QStringLiteral("old.elf"));
    QVERIFY(!snapshot.diff->summary.totals.isEmpty());
    QVERIFY(!snapshot.pendingBaseline);

    const QList<FirmwareSnapshot> snapshots = listener.all();
    bool sawPendingBaseline = false;
    for (const FirmwareSnapshot &item : snapshots) {
        sawPendingBaseline = sawPendingBaseline || (item.loading && item.pendingBaseline);
    }
    QVERIFY(sawPendingBaseline);
    QVERIFY(listener.last().diff != nullptr);
    QCOMPARE(reader->reads, QList<QString>({QStringLiteral("new.elf"), QStringLiteral("old.elf")}));

    QVERIFY(service.clearBaseline());
    QVERIFY(waitFor([&service] { return !service.snapshot().baselinePath.has_value(); }));
    snapshot = service.snapshot();
    QVERIFY(snapshot.baselineElf == nullptr);
    QVERIFY(snapshot.baselineMap == nullptr);
    QVERIFY(snapshot.diff == nullptr);
    QVERIFY(snapshot.elf != nullptr);
    QVERIFY(!snapshot.loading);
    service.shutdown(2.0);
}

void TestFirmware::serviceCompareMismatchAndFailures()
{
    auto reader = std::make_shared<FakeReader>();
    ElfOptions currentOptions;
    currentOptions.textSize = 0x40;
    reader->files.insert(QStringLiteral("new.elf"), buildElf(currentOptions));
    egt::firmware::FirmwareService service(reader);
    QVERIFY(service.loadElf(QStringLiteral("new.elf")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));

    reader->files.insert(QStringLiteral("old.map"), QByteArray(kMapText));
    QVERIFY(service.compare(QStringLiteral("old.map")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    FirmwareSnapshot snapshot = service.snapshot();
    QVERIFY(snapshot.error.has_value());
    QVERIFY(snapshot.error->contains(QStringLiteral("不一致")));
    QVERIFY(snapshot.error->contains(QStringLiteral("MAP")));
    QVERIFY(!snapshot.baselinePath.has_value());
    QVERIFY(snapshot.diff == nullptr);
    QVERIFY(snapshot.elf != nullptr);

    ElfOptions baselineOptions;
    baselineOptions.textSize = 0x20;
    reader->files.insert(QStringLiteral("old.elf"), buildElf(baselineOptions));
    QVERIFY(service.compare(QStringLiteral("old.elf")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    QVERIFY(service.snapshot().diff != nullptr);
    const std::shared_ptr<const FirmwareDiff> previousDiff = service.snapshot().diff;

    reader->failures.insert(QStringLiteral("broken.elf"),
                            QStringLiteral("文件不存在：broken.elf"));
    QVERIFY(service.compare(QStringLiteral("broken.elf")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    snapshot = service.snapshot();
    QCOMPARE(snapshot.error.value(), QStringLiteral("文件不存在：broken.elf"));
    QCOMPARE(snapshot.baselinePath.value(), QStringLiteral("old.elf"));
    QVERIFY(snapshot.diff == previousDiff);

    reader->files.insert(QStringLiteral("truncated.elf"), buildElf().left(40));
    QVERIFY(service.compare(QStringLiteral("truncated.elf")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    snapshot = service.snapshot();
    QVERIFY(snapshot.error.has_value());
    QVERIFY(snapshot.error->contains(QStringLiteral("截断")));

    // A new current report drops the old comparison.
    ElfOptions newerOptions;
    newerOptions.textSize = 0x80;
    reader->files.insert(QStringLiteral("newer.elf"), buildElf(newerOptions));
    QVERIFY(service.loadElf(QStringLiteral("newer.elf")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    snapshot = service.snapshot();
    QCOMPARE(snapshot.sourcePath.value(), QStringLiteral("newer.elf"));
    QVERIFY(!snapshot.baselinePath.has_value());
    QVERIFY(snapshot.baselineElf == nullptr);
    QVERIFY(snapshot.diff == nullptr);

    // A current map refuses an ELF baseline.
    reader->files.insert(QStringLiteral("new.map"), QByteArray(kMapText));
    QVERIFY(service.loadMap(QStringLiteral("new.map")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    QVERIFY(service.snapshot().map != nullptr);
    QVERIFY(service.compare(QStringLiteral("old.elf")));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    snapshot = service.snapshot();
    QVERIFY(snapshot.error.has_value());
    QVERIFY(snapshot.error->contains(QStringLiteral("不一致")));
    QVERIFY(snapshot.error->contains(QStringLiteral("ELF")));
    service.shutdown(2.0);
}

void TestFirmware::serviceListenerFailureDoesNotStarveOthers()
{
    auto reader = std::make_shared<FakeReader>();
    reader->files.insert(QStringLiteral("fw.elf"), buildElf());
    egt::firmware::FirmwareService service(reader);

    struct Exploding final : egt::firmware::IFirmwareListener {
        void onSnapshot(const FirmwareSnapshot &) override { throw std::runtime_error("broken"); }
    } exploding;
    RecordingListener recorder;
    service.subscribe(&exploding);
    service.subscribe(&recorder);
    QVERIFY(service.loadElf(QStringLiteral("fw.elf")));
    QVERIFY(waitFor([&recorder] { return recorder.count() > 0; }));
    QVERIFY(waitFor([&service] { return !service.snapshot().loading; }));
    QVERIFY(recorder.last().elf != nullptr);
    service.shutdown(2.0);
}

void TestFirmware::serviceBoundedQueueRefusesExtraRequests()
{
    auto reader = std::make_shared<BlockingReader>();
    egt::firmware::FirmwareService service(reader, {}, 1);
    QVERIFY(service.loadElf(QStringLiteral("first.elf")));
    QVERIFY(waitFor([&reader] { return reader->reads.load() >= 1; }));
    QVERIFY(service.loadElf(QStringLiteral("second.elf")));
    QString error;
    QVERIFY(!service.loadElf(QStringLiteral("third.elf"), &error));
    QVERIFY(error.contains(QStringLiteral("队列已满")));
    reader->release();
    service.shutdown(2.0);
}

void TestFirmware::compositionReadsARealTempFile()
{
    auto api = egt::firmware::createDefaultApi();
    QVERIFY(api != nullptr);
    QVERIFY(!api->snapshot().loading);
    QVERIFY(api->snapshot().elf == nullptr);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeTempFile(dir, QStringLiteral("fw.elf"), buildElf());
    QVERIFY(!path.isEmpty());
    QVERIFY(api->loadElf(path));
    QVERIFY(waitFor([&api] { return !api->snapshot().loading; }));
    const FirmwareSnapshot snapshot = api->snapshot();
    QVERIFY(!snapshot.error.has_value());
    QCOMPARE(snapshot.sourcePath.value(), path);
    QVERIFY(snapshot.elf != nullptr);
    QVERIFY(!snapshot.elf->symbols.isEmpty());
    api->shutdown(2.0);

    const QString bigPath = writeTempFile(dir, QStringLiteral("big.elf"), QByteArray(32, 'x'));
    QVERIFY(!bigPath.isEmpty());
    auto limited = egt::firmware::createDefaultApi(16);
    QVERIFY(limited->loadElf(bigPath));
    QVERIFY(waitFor([&limited] { return !limited->snapshot().loading; }));
    QVERIFY(limited->snapshot().error.has_value());
    QVERIFY(limited->snapshot().error->contains(QStringLiteral("文件过大")));
    QVERIFY(limited->snapshot().elf == nullptr);
    limited->shutdown(2.0);
}

// ---------------------------------------------------------------------------------------
// pane
// ---------------------------------------------------------------------------------------

void TestFirmware::paneEmptyState()
{
    FakeApi api;
    egt::firmware::FirmwarePane pane(api);
    QCOMPARE(pane.m_sourceLabel->text(), QStringLiteral("未加载文件"));
    QCOMPARE(pane.m_errorLabel->text(), QString());
    QVERIFY(!pane.m_overviewEmpty->isHidden());
    QVERIFY(pane.m_overviewContent->isHidden());
    QVERIFY(!pane.m_memoryEmpty->isHidden());
    QVERIFY(pane.m_memoryContent->isHidden());
    QVERIFY(!pane.m_symbolsEmpty->isHidden());
    QVERIFY(pane.m_symbolsContent->isHidden());
    QCOMPARE(pane.m_symbolCountLabel->text(), QStringLiteral("共 0 个符号"));

    QCOMPARE(pane.m_openElfButton->text(), QStringLiteral("打开 ELF…"));
    QCOMPARE(pane.m_openMapButton->text(), QStringLiteral("打开 MAP…"));
    QCOMPARE(pane.m_compareButton->text(), QStringLiteral("对比基线…"));
    QCOMPARE(pane.m_clearBaselineButton->text(), QStringLiteral("清除基线"));
    QStringList tabTitles;
    for (int index = 0; index < pane.m_tabs->count(); ++index) {
        tabTitles.append(pane.m_tabs->tabText(index));
    }
    QCOMPARE(tabTitles,
             QStringList({QStringLiteral("概览"),
                          QStringLiteral("内存"),
                          QStringLiteral("符号"),
                          QStringLiteral("对比")}));
}

void TestFirmware::paneElfSnapshot()
{
    FakeApi api;
    egt::firmware::FirmwarePane pane(api);
    const FirmwareSnapshot snapshot = elfSnapshot();
    pane.applySnapshot(snapshot);

    QCOMPARE(pane.m_sourceLabel->text(), QStringLiteral("ELF：/tmp/fw.elf"));
    QCOMPARE(pane.m_kindValue->text(), QStringLiteral("ELF"));
    QVERIFY(pane.m_machineValue->text().contains(QStringLiteral("ARM")));
    QVERIFY(pane.m_machineValue->text().contains(QStringLiteral("Cortex-M")));
    QCOMPARE(pane.m_typeValue->text(), QStringLiteral("EXEC"));
    QCOMPARE(pane.m_entryValue->text(), QStringLiteral("0x00001000"));
    QCOMPARE(pane.m_classValue->text(), QStringLiteral("32 位 / 小端"));
    QCOMPARE(pane.m_flagsValue->text(), QStringLiteral("0x5000000"));
    QCOMPARE(pane.m_buildIdValue->text(), QStringLiteral("deadbeef01020304"));
    QCOMPARE(pane.m_pathValue->text(), QStringLiteral("/tmp/fw.elf"));
    QVERIFY(pane.m_countsValue->text().contains(QStringLiteral("节 8")));
    QVERIFY(pane.m_countsValue->text().contains(QStringLiteral("段 2")));
    QVERIFY(pane.m_countsValue->text().contains(QStringLiteral("符号 5")));
    QVERIFY(pane.m_countsValue->text().contains(QStringLiteral("函数 3")));
    QVERIFY(pane.m_countsValue->text().contains(QStringLiteral("对象 2")));
    QVERIFY(pane.m_allocValue->text().startsWith(QStringLiteral("136 B")));
    QVERIFY(pane.m_symbolSectionsValue->text().contains(QStringLiteral(".bss")));
    QVERIFY(pane.m_symbolSectionsValue->text().contains(QStringLiteral(".text")));

    QCOMPARE(pane.m_topTable->rowCount(), 4);
    QCOMPARE(pane.m_topTable->item(0, 0)->text(), QStringLiteral("bss_buf"));
    QCOMPARE(pane.m_topTable->item(0, 1)->text(), QStringLiteral("64 B"));
    QCOMPARE(pane.m_topTable->item(0, 2)->text(), QStringLiteral(".bss"));

    QVERIFY(!pane.m_memoryContent->isHidden());
    QVERIFY(pane.m_memoryEmpty->isHidden());
    QCOMPARE(pane.m_memoryTable->rowCount(), 7); // eight sections minus the null one
    QCOMPARE(pane.m_memoryTable->item(0, 0)->text(), QStringLiteral(".text"));
    QCOMPARE(pane.m_memoryTable->item(0, 1)->text(), QStringLiteral("PROGBITS"));
    QCOMPARE(pane.m_memoryTable->item(0, 4)->text(), QStringLiteral("ALLOC|EXEC"));
    QCOMPARE(pane.m_segmentTable->rowCount(), 2);
    QVERIFY(!pane.m_segmentTable->isHidden());
    QVERIFY(pane.m_segmentLabel->text().contains(QStringLiteral("2 项")));
    QCOMPARE(pane.m_segmentTable->item(0, 1)->text(), QStringLiteral("LOAD"));
    QCOMPARE(pane.m_segmentTable->item(0, 7)->text(), QStringLiteral("READ|EXEC"));

    QVERIFY(!pane.m_symbolsContent->isHidden());
    QVERIFY(pane.m_symbolsEmpty->isHidden());
    QCOMPARE(pane.m_symbolTable->rowCount(), 5);
    QStringList names;
    for (int row = 0; row < pane.m_symbolTable->rowCount(); ++row) {
        names.append(pane.m_symbolTable->item(row, 0)->text());
    }
    names.sort();
    QCOMPARE(names,
             QStringList({QStringLiteral("bss_buf"),
                          QStringLiteral("counter"),
                          QStringLiteral("external"),
                          QStringLiteral("helper"),
                          QStringLiteral("main")}));
    QCOMPARE(pane.m_symbolCountLabel->text(), QStringLiteral("共 5 个符号"));
    QCOMPARE(pane.m_symbolNoteLabel->text(), QString());

    pane.m_filterEdit->setText(QStringLiteral("MAI"));
    QCOMPARE(pane.m_symbolTable->rowCount(), 1);
    QCOMPARE(pane.m_symbolTable->item(0, 0)->text(), QStringLiteral("main"));
    QVERIFY(pane.m_symbolCountLabel->text().contains(QStringLiteral("显示 1 / 1")));
    pane.m_filterEdit->clear();
    QCOMPARE(pane.m_symbolTable->rowCount(), 5);

    pane.m_filterEdit->setText(QStringLiteral("zzz"));
    QCOMPARE(pane.m_symbolTable->rowCount(), 0);
    QVERIFY(pane.m_symbolNoteLabel->text().contains(QStringLiteral("没有名称匹配")));

    pane.m_filterEdit->clear();
    pane.m_symbolTable->sortItems(2, Qt::DescendingOrder);
    QCOMPARE(pane.m_symbolTable->item(0, 0)->text(), QStringLiteral("bss_buf"));
    pane.m_symbolTable->sortItems(2, Qt::AscendingOrder);
    QCOMPARE(pane.m_symbolTable->item(0, 0)->text(), QStringLiteral("external"));
}

void TestFirmware::paneMapSnapshot()
{
    FakeApi api;
    egt::firmware::FirmwarePane pane(api);
    pane.applySnapshot(mapSnapshot());

    QCOMPARE(pane.m_sourceLabel->text(), QStringLiteral("MAP：/tmp/fw.map"));
    QCOMPARE(pane.m_kindValue->text(), QStringLiteral("MAP（GNU ld）"));
    QCOMPARE(pane.m_typeValue->text(), QStringLiteral("GNU ld map"));
    QCOMPARE(pane.m_machineValue->text(), QStringLiteral("—"));
    QCOMPARE(pane.m_buildIdValue->text(), QStringLiteral("—"));
    QVERIFY(pane.m_countsValue->text().contains(QStringLiteral("内存区域 3")));
    QVERIFY(pane.m_countsValue->text().contains(QStringLiteral("段 3")));
    QVERIFY(pane.m_countsValue->text().contains(QStringLiteral("符号 9")));
    QVERIFY(pane.m_allocValue->text().startsWith(QStringLiteral("段合计")));

    QCOMPARE(pane.m_memoryTable->rowCount(), 6);
    QCOMPARE(pane.m_memoryTable->item(0, 0)->text(), QStringLiteral("*default*"));
    QCOMPARE(pane.m_memoryTable->item(0, 1)->text(), QStringLiteral("内存区域"));
    QCOMPARE(pane.m_memoryTable->item(0, 4)->text(), QStringLiteral("—"));
    QCOMPARE(pane.m_memoryTable->item(1, 0)->text(), QStringLiteral("FLASH"));
    QCOMPARE(pane.m_memoryTable->item(3, 0)->text(), QStringLiteral(".text"));
    QCOMPARE(pane.m_memoryTable->item(3, 1)->text(), QStringLiteral("段"));
    QVERIFY(pane.m_segmentTable->isHidden());

    QCOMPARE(pane.m_symbolTable->rowCount(), 9);
    const int mainRow = rowOf(pane.m_symbolTable, QStringLiteral("main"));
    QVERIFY(mainRow >= 0);
    QCOMPARE(pane.m_symbolTable->item(mainRow, 3)->text(), QStringLiteral("—"));
    QCOMPARE(pane.m_symbolTable->item(mainRow, 4)->text(), QStringLiteral("—"));
    QCOMPARE(pane.m_symbolTable->item(mainRow, 5)->text(), QStringLiteral(".text"));
}

void TestFirmware::paneOpeningAndErrors()
{
    FakeApi api;
    egt::firmware::FirmwarePane pane(api,
                                     pickers(QStringLiteral("/tmp/fw.elf"),
                                             QStringLiteral("/tmp/fw.map"),
                                             QString()));
    pane.m_openElfButton->click();
    const QList<QPair<QString, QString>> expectedLoaded{
        {QStringLiteral("elf"), QStringLiteral("/tmp/fw.elf")}};
    QCOMPARE(api.state()->loaded, expectedLoaded);
    QCOMPARE(pane.m_statusLabel->text(), QStringLiteral("正在读取…"));

    pane.m_openMapButton->click();
    QCOMPARE(static_cast<int>(api.state()->loaded.size()), 2);
    QCOMPARE(api.state()->loaded.last().first, QStringLiteral("map"));
    QCOMPARE(api.state()->loaded.last().second, QStringLiteral("/tmp/fw.map"));

    FakeApi cancelled;
    egt::firmware::FirmwarePane cancelledPane(cancelled, pickers(QString(), QString(), QString()));
    cancelledPane.m_openElfButton->click();
    cancelledPane.m_openMapButton->click();
    QCOMPARE(static_cast<int>(cancelled.state()->loaded.size()), 0);

    FakeApi failing;
    failing.state()->loadError = QStringLiteral("设备忙");
    egt::firmware::FirmwarePane failingPane(
        failing, pickers(QStringLiteral("/tmp/fw.elf"), QString(), QString()));
    failingPane.m_openElfButton->click();
    QCOMPARE(failingPane.m_errorLabel->text(), QStringLiteral("设备忙"));
    QCOMPARE(failingPane.m_statusLabel->text(), QString());

    FakeApi broken;
    egt::firmware::FirmwarePane brokenPane(
        broken, pickers(QString(), QString(), QString(), QStringLiteral("no dialog")));
    brokenPane.m_openElfButton->click();
    QVERIFY(brokenPane.m_errorLabel->text().contains(QStringLiteral("打开文件失败")));
    QVERIFY(brokenPane.m_errorLabel->text().contains(QStringLiteral("no dialog")));
}

void TestFirmware::paneLoadingAndErrors()
{
    FakeApi api;
    egt::firmware::FirmwarePane pane(api);
    FirmwareSnapshot loading;
    loading.revision = 1;
    loading.loading = true;
    loading.pendingPath = QStringLiteral("/tmp/x.elf");
    loading.pendingKind = QStringLiteral("elf");
    pane.applySnapshot(loading);
    QCOMPARE(pane.m_sourceLabel->text(), QStringLiteral("正在读取：/tmp/x.elf"));
    QCOMPARE(pane.m_statusLabel->text(), QStringLiteral("正在读取…"));

    FirmwareSnapshot error;
    error.revision = 1;
    error.error = QStringLiteral("文件不存在：/tmp/x.elf");
    pane.applySnapshot(error);
    QCOMPARE(pane.m_errorLabel->text(), QStringLiteral("文件不存在：/tmp/x.elf"));
    QVERIFY(!pane.m_overviewEmpty->isHidden());
    const QColor colour = pane.m_errorLabel->palette().color(QPalette::WindowText);
    QCOMPARE(colour.name().toLower(), QStringLiteral("#cf222e"));

    pane.applySnapshot(elfSnapshot());
    QCOMPARE(pane.m_errorLabel->text(), QString());
    QVERIFY(!pane.m_overviewContent->isHidden());

    // A stale snapshot must not overwrite a newer one.
    FirmwareSnapshot stale;
    stale.error = QStringLiteral("旧错误");
    pane.applySnapshot(stale);
    QCOMPARE(pane.m_errorLabel->text(), QString());
    QVERIFY(!pane.m_overviewContent->isHidden());

    // A report without symbols says so instead of looking broken.
    FirmwareSnapshot noSymbols = elfSnapshot();
    auto report = std::make_shared<ElfReport>(*noSymbols.elf);
    report->symbols.clear();
    report->topSymbols.clear();
    report->functionCount = 0;
    report->objectCount = 0;
    noSymbols.elf = report;
    pane.applySnapshot(noSymbols);
    QCOMPARE(pane.m_symbolTable->rowCount(), 0);
    QVERIFY(pane.m_symbolNoteLabel->text().contains(QStringLiteral("没有可显示的符号")));
}

void TestFirmware::paneTruncatesAndFilters()
{
    FakeApi api;
    egt::firmware::FirmwarePane pane(api);

    FirmwareSnapshot snapshot = elfSnapshot();
    auto report = std::make_shared<ElfReport>(*snapshot.elf);
    report->symbols.clear();
    report->topSymbols.clear();
    for (int index = 0; index < 5001; ++index) {
        ElfSymbol symbol;
        symbol.name = QStringLiteral("sym%1").arg(index);
        symbol.value = 0x1000;
        symbol.size = 1;
        symbol.type = 2;
        symbol.typeName = QStringLiteral("FUNC");
        symbol.bind = 1;
        symbol.bindName = QStringLiteral("GLOBAL");
        symbol.visibility = 0;
        symbol.visibilityName = QStringLiteral("DEFAULT");
        symbol.sectionIndex = 1;
        symbol.sectionName = QStringLiteral(".text");
        symbol.table = QStringLiteral("symtab");
        report->symbols.append(symbol);
    }
    report->topSymbols = report->symbols.mid(0, 20);
    report->functionCount = report->symbols.size();
    report->objectCount = 0;
    snapshot.elf = report;
    pane.applySnapshot(snapshot);
    QCOMPARE(egt::firmware::FirmwarePane::kSymbolRowLimit, 5000);
    QCOMPARE(pane.m_symbolTable->rowCount(), 5000);
    QVERIFY(pane.m_symbolCountLabel->text().contains(QStringLiteral("共 5001 个符号")));
    QVERIFY(pane.m_symbolNoteLabel->text().contains(QStringLiteral("超过 5000")));

    pane.applySnapshot(elfSnapshot());
    pane.m_filterEdit->setText(QStringLiteral("CoUnTeR"));
    QCOMPARE(pane.m_symbolTable->rowCount(), 1);
    QCOMPARE(pane.m_symbolTable->item(0, 0)->text(), QStringLiteral("counter"));
}

void TestFirmware::paneCompareActions()
{
    FakeApi api;
    egt::firmware::FirmwarePane pane(api);
    QVERIFY(!pane.m_compareButton->isEnabled());
    QVERIFY(!pane.m_clearBaselineButton->isEnabled());
    QVERIFY(pane.m_compareEmpty->text().contains(QStringLiteral("先加载当前固件")));
    QVERIFY(!pane.m_compareEmpty->isHidden());
    QVERIFY(pane.m_compareContent->isHidden());

    pane.applySnapshot(elfSnapshot());
    QVERIFY(pane.m_compareButton->isEnabled());
    QVERIFY(!pane.m_clearBaselineButton->isEnabled());
    QVERIFY(pane.m_compareEmpty->text().contains(QStringLiteral("已加载当前固件")));

    FirmwareSnapshot baselineLoading = diffSnapshot();
    baselineLoading.loading = true;
    baselineLoading.pendingBaseline = true;
    baselineLoading.pendingPath = QStringLiteral("/tmp/old.elf");
    pane.applySnapshot(baselineLoading);
    QVERIFY(!pane.m_compareButton->isEnabled());
    QCOMPARE(pane.m_statusLabel->text(), QStringLiteral("正在读取基线…"));
    QCOMPARE(pane.m_sourceLabel->text(), QStringLiteral("ELF：/tmp/fw.elf"));

    auto comparingState = std::make_shared<FakeApiState>();
    comparingState->snapshot = elfSnapshot();
    FakeApi comparing(comparingState);
    egt::firmware::FirmwarePane comparingPane(
        comparing,
        pickers(QString(), QString(), QStringLiteral("/tmp/old.elf")));
    comparingPane.applySnapshot(elfSnapshot());
    comparingPane.m_compareButton->click();
    QCOMPARE(comparing.state()->compared, QStringList({QStringLiteral("/tmp/old.elf")}));
    QCOMPARE(comparingPane.m_statusLabel->text(), QStringLiteral("正在读取基线…"));

    FakeApi cancelled;
    egt::firmware::FirmwarePane cancelledPane(cancelled, pickers(QString(), QString(), QString()));
    cancelledPane.applySnapshot(elfSnapshot());
    cancelledPane.m_compareButton->click();
    QCOMPARE(static_cast<int>(cancelled.state()->compared.size()), 0);

    auto refusingState = std::make_shared<FakeApiState>();
    refusingState->snapshot = elfSnapshot();
    refusingState->compareError = QStringLiteral("基线服务忙");
    FakeApi refusing(refusingState);
    egt::firmware::FirmwarePane refusingPane(
        refusing,
        pickers(QString(), QString(), QStringLiteral("/tmp/old.elf")));
    refusingPane.applySnapshot(elfSnapshot());
    refusingPane.m_compareButton->click();
    QVERIFY(refusingPane.m_errorLabel->text().contains(QStringLiteral("读取基线失败")));
    QVERIFY(refusingPane.m_errorLabel->text().contains(QStringLiteral("基线服务忙")));
    QCOMPARE(refusingPane.m_statusLabel->text(), QString());

    FakeApi broken;
    egt::firmware::FirmwarePane brokenPane(
        broken, pickers(QString(), QString(), QString(), QStringLiteral("no dialog")));
    brokenPane.applySnapshot(elfSnapshot());
    brokenPane.m_compareButton->click();
    QVERIFY(brokenPane.m_errorLabel->text().contains(QStringLiteral("读取基线失败")));
    QVERIFY(brokenPane.m_errorLabel->text().contains(QStringLiteral("no dialog")));

    FakeApi clearing;
    egt::firmware::FirmwarePane clearingPane(clearing);
    clearingPane.applySnapshot(diffSnapshot());
    QVERIFY(clearingPane.m_clearBaselineButton->isEnabled());
    clearingPane.m_clearBaselineButton->click();
    QCOMPARE(clearing.state()->clearCalls, 1);
}

void TestFirmware::paneDiffTab()
{
    FakeApi api;
    egt::firmware::FirmwarePane pane(api);
    pane.applySnapshot(diffSnapshot());

    QVERIFY(pane.m_compareEmpty->isHidden());
    QVERIFY(!pane.m_compareContent->isHidden());
    QCOMPARE(pane.m_diffCurrentValue->text(), QStringLiteral("/tmp/fw.elf"));
    QCOMPARE(pane.m_diffBaselineValue->text(), QStringLiteral("/tmp/old.elf"));
    const QString counts = pane.m_diffCountsLabel->text();
    QVERIFY(counts.contains(QStringLiteral("新增 1")));
    QVERIFY(counts.contains(QStringLiteral("删除 1")));
    QVERIFY(counts.contains(QStringLiteral("增长 1")));
    QVERIFY(counts.contains(QStringLiteral("缩小 1")));

    QCOMPARE(pane.m_diffTotalsTable->rowCount(), 4);
    QCOMPARE(pane.m_diffTotalsTable->item(0, 0)->text(), QStringLiteral("ALLOC 合计"));
    QCOMPARE(pane.m_diffTotalsTable->item(0, 3)->text(), QStringLiteral("+32 B"));

    QCOMPARE(pane.m_diffTopTable->item(0, 0)->text(), QStringLiteral("new_func"));
    QCOMPARE(pane.m_diffTopTable->item(1, 0)->text(), QStringLiteral("main"));
    QCOMPARE(pane.m_diffTopTable->item(0, 1)->text(), QStringLiteral("+16 B"));

    const int textRow = rowOf(pane.m_diffSectionTable, QStringLiteral(".text"));
    QVERIFY(textRow >= 0);
    QCOMPARE(pane.m_diffSectionTable->item(textRow, 1)->text(), QStringLiteral("16 B"));
    QCOMPARE(pane.m_diffSectionTable->item(textRow, 2)->text(), QStringLiteral("48 B"));
    QCOMPARE(pane.m_diffSectionTable->item(textRow, 3)->text(), QStringLiteral("+32 B"));
    QVERIFY(pane.m_diffSectionTable->item(textRow, 4)->text().contains(QStringLiteral("增长")));

    QCOMPARE(pane.m_diffSymbolTable->rowCount(), 4);
    const int mainRow = rowOf(pane.m_diffSymbolTable, QStringLiteral("main"));
    QVERIFY(mainRow >= 0);
    QCOMPARE(pane.m_diffSymbolTable->item(mainRow, 1)->text(), QStringLiteral("24 B"));
    QCOMPARE(pane.m_diffSymbolTable->item(mainRow, 2)->text(), QStringLiteral("32 B"));
    QCOMPARE(pane.m_diffSymbolTable->item(mainRow, 3)->text(), QStringLiteral("+8 B"));
    QVERIFY(pane.m_diffSymbolTable->item(mainRow, 4)->text().contains(QStringLiteral("↑")));
    QCOMPARE(pane.m_diffSymbolTable->item(mainRow, 3)->foreground().color().name().toLower(),
             QStringLiteral("#cf222e"));
    const int counterRow = rowOf(pane.m_diffSymbolTable, QStringLiteral("counter"));
    QVERIFY(counterRow >= 0);
    QVERIFY(pane.m_diffSymbolTable->item(counterRow, 4)->text().contains(QStringLiteral("－")));
    QCOMPARE(pane.m_diffSymbolTable->item(counterRow, 3)->text(), QStringLiteral("-4 B"));
    const int helperRow = rowOf(pane.m_diffSymbolTable, QStringLiteral("helper"));
    QVERIFY(helperRow >= 0);
    QVERIFY(pane.m_diffSymbolTable->item(helperRow, 4)->text().contains(QStringLiteral("↓")));

    pane.m_diffSymbolTable->sortItems(3, Qt::DescendingOrder);
    QCOMPARE(pane.m_diffSymbolTable->item(0, 0)->text(), QStringLiteral("new_func"));
    pane.m_diffSymbolTable->sortItems(3, Qt::AscendingOrder);
    const QString firstAscending = pane.m_diffSymbolTable->item(0, 0)->text();
    QVERIFY(firstAscending == QLatin1String("counter") || firstAscending == QLatin1String("helper"));

    pane.m_diffFilterEdit->setText(QStringLiteral("NEW"));
    QCOMPARE(pane.m_diffSymbolTable->rowCount(), 1);
    QCOMPARE(pane.m_diffSymbolTable->item(0, 0)->text(), QStringLiteral("new_func"));
    QVERIFY(pane.m_diffSymbolCountLabel->text().contains(QStringLiteral("显示 1 / 1")));
    pane.m_diffFilterEdit->setText(QStringLiteral("zzz"));
    QCOMPARE(pane.m_diffSymbolTable->rowCount(), 0);
    QVERIFY(pane.m_diffSymbolNoteLabel->text().contains(QStringLiteral("没有名称匹配")));

    // A diff without symbols says so.
    FakeApi emptyApi;
    egt::firmware::FirmwarePane emptyPane(emptyApi);
    FirmwareSnapshot emptySnapshot = diffSnapshot();
    auto emptyDiff = std::make_shared<FirmwareDiff>(*emptySnapshot.diff);
    emptyDiff->symbols.clear();
    emptySnapshot.diff = emptyDiff;
    emptyPane.applySnapshot(emptySnapshot);
    QCOMPARE(emptyPane.m_diffSymbolTable->rowCount(), 0);
    QVERIFY(emptyPane.m_diffSymbolNoteLabel->text().contains(QStringLiteral("没有可比较的符号")));

    // Loading a new current clears the compare tab (the service publishes a
    // higher revision than the diff it supersedes).
    FirmwareSnapshot newer = elfSnapshot();
    newer.revision = 3;
    pane.applySnapshot(newer);
    QVERIFY(pane.m_compareContent->isHidden());
    QVERIFY(pane.m_compareEmpty->text().contains(QStringLiteral("已加载当前固件")));

    // Formatters.
    QCOMPARE(egt::firmware::formatHex(0x1000), QStringLiteral("0x00001000"));
    QCOMPARE(egt::firmware::formatHex(0x100000000ULL), QStringLiteral("0x0000000100000000"));
    QCOMPARE(egt::firmware::formatSize(std::nullopt), QStringLiteral("—"));
    QCOMPARE(egt::firmware::formatSize(1024), QStringLiteral("1,024 B"));
    QCOMPARE(egt::firmware::formatDelta(16), QStringLiteral("+16 B"));
    QCOMPARE(egt::firmware::formatDelta(-8), QStringLiteral("-8 B"));
    QCOMPARE(egt::firmware::formatDelta(0), QStringLiteral("0 B"));
    QCOMPARE(egt::firmware::formatDelta(std::nullopt), QStringLiteral("—"));
}

// ---------------------------------------------------------------------------------------
// module
// ---------------------------------------------------------------------------------------

void TestFirmware::moduleActivatesAndDeactivates()
{
    auto state = std::make_shared<FakeApiState>();
    state->snapshot = elfSnapshot();
    auto api = std::make_unique<FakeApi>(state);
    egt::firmware::FirmwareModule module(std::move(api));
    FakeHost host;
    module.activate(host);

    QVERIFY(host.hasPane(egt::firmware::FirmwareModule::paneId()));
    QCOMPARE(host.added.first().title, QStringLiteral("固件分析"));
    QVERIFY(module.pane() != nullptr);
    QVERIFY(module.bridge() != nullptr);
    QCOMPARE(static_cast<int>(state->listeners.size()), 1);
    QCOMPARE(static_cast<int>(state->loaded.size()), 0); // activation reads no file
    QCOMPARE(module.pane()->m_sourceLabel->text(), QStringLiteral("ELF：/tmp/fw.elf"));
    QCOMPARE(module.pane()->m_symbolTable->rowCount(), 5);

    // A snapshot emitted from another thread reaches the pane through the
    // bounded bridge on the GUI thread's timer.
    const FirmwareSnapshot other = elfSnapshot(QStringLiteral("/tmp/other.elf"));
    std::thread worker([&state, other] { FakeApi api(state); api.publishSnapshot(other); });
    worker.join();
    QVERIFY(waitFor([&module] {
        return module.pane() != nullptr
            && module.pane()->m_sourceLabel->text() == QStringLiteral("ELF：/tmp/other.elf");
    }));
    QCOMPARE(module.pane()->m_symbolTable->rowCount(), 5);

    module.deactivate();
    QCOMPARE(state->shutdownCalls, 1);
    QCOMPARE(static_cast<int>(state->listeners.size()), 0);
    QVERIFY(module.pane() == nullptr);
    QVERIFY(module.bridge() == nullptr);
    QVERIFY(!host.hasPane(egt::firmware::FirmwareModule::paneId()));
    module.deactivate();
    QCOMPARE(state->shutdownCalls, 1);
}

void TestFirmware::moduleReactivatesAfterDeactivate()
{
    auto state = std::make_shared<FakeApiState>();
    auto api = std::make_unique<FakeApi>(state);
    egt::firmware::FirmwareModule module(std::move(api));
    FakeHost host;
    module.activate(host);
    module.deactivate();
    QCOMPARE(state->shutdownCalls, 1);

    // The injected api is gone; a second activation builds the tool's own
    // service (no file is read until the user picks one).
    module.activate(host);
    QVERIFY(host.hasPane(egt::firmware::FirmwareModule::paneId()));
    QVERIFY(module.pane() != nullptr);
    QVERIFY(module.bridge() != nullptr);
    QCOMPARE(module.pane()->m_sourceLabel->text(), QStringLiteral("未加载文件"));
    module.deactivate();
    QVERIFY(module.pane() == nullptr);
}

void TestFirmware::moduleFactoryIdentity()
{
    auto module = egt::createFirmwareModule();
    QVERIFY(module != nullptr);
    QCOMPARE(module->id(), QStringLiteral("firmware"));
    QCOMPARE(module->title(), QStringLiteral("固件分析"));
}

QTEST_MAIN(TestFirmware)
#include "tst_firmware.moc"
