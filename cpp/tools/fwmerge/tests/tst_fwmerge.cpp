#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "tools/fwmerge/application/dtos.h"
#include "tools/fwmerge/application/facade.h"
#include "tools/fwmerge/application/service.h"
#include "tools/fwmerge/domain/binary.h"
#include "tools/fwmerge/domain/errors.h"
#include "tools/fwmerge/domain/image.h"
#include "tools/fwmerge/domain/intel_hex.h"
#include "tools/fwmerge/infrastructure/file_store.h"
#include "tools/fwmerge/module.h"
#include "tools/fwmerge/presentation/pane.h"

#include <QApplication>
#include <QComboBox>
#include <QFile>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStringList>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QVector>

#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>

using namespace egt::fwmerge;

namespace {

// ---- Intel HEX builders ---------------------------------------------------------------

QByteArray hexPair(quint8 value)
{
    static const char digits[] = "0123456789ABCDEF";
    QByteArray out;
    out.append(digits[value >> 4]);
    out.append(digits[value & 0x0F]);
    return out;
}

QByteArray hexLine(quint8 type, quint16 address, const QByteArray &data)
{
    QByteArray body;
    body.append(char(quint8(data.size())));
    body.append(char(quint8(address >> 8)));
    body.append(char(quint8(address & 0xFF)));
    body.append(char(type));
    body += data;
    quint8 sum = 0;
    for (const char byte : body) {
        sum = quint8(sum + quint8(uchar(byte)));
    }
    QByteArray line(":");
    for (const char byte : body) {
        line += hexPair(quint8(uchar(byte)));
    }
    line += hexPair(quint8(quint16(0x100) - quint16(sum)));
    return line;
}

QByteArray hexDocument(const std::initializer_list<QByteArray> &records)
{
    QByteArray text;
    for (const QByteArray &record : records) {
        text += record;
        text += "\r\n";
    }
    return text;
}

QByteArray eofRecord()
{
    return hexLine(0x01, 0, QByteArray());
}

struct CaughtHex {
    QString message;
    std::optional<int> line;
    bool wasHexError = false;
};

CaughtHex catchHex(const std::function<void()> &action)
{
    try {
        action();
    } catch (const HexError &error) {
        return CaughtHex{error.message(), error.line(), true};
    } catch (const std::exception &error) {
        return CaughtHex{QString::fromUtf8(error.what()), std::nullopt, false};
    }
    return CaughtHex{QStringLiteral("no error"), std::nullopt, false};
}

QString catchMessage(const std::function<void()> &action)
{
    try {
        action();
    } catch (const std::exception &error) {
        return QString::fromUtf8(error.what());
    }
    return QString();
}

// ---- shared fakes ---------------------------------------------------------------------

LoadedImage makeLoaded(const SparseImage &image, ImageFormat format, const QString &path,
                       int recordCount = 0)
{
    LoadedImage loaded;
    loaded.image = image;
    loaded.info.path = path;
    loaded.info.format = format;
    loaded.info.byteCount = image.byteCount();
    loaded.info.chunkCount = image.chunkCount();
    loaded.info.firstAddress = image.firstAddress();
    loaded.info.lastAddress = image.lastAddress();
    loaded.info.recordCount = recordCount;
    return loaded;
}

class FakeStore final : public IImageStore {
public:
    QHash<QString, QByteArray> files;
    QStringList reads;
    QStringList writes;
    QString readError = QStringLiteral("读取失败");
    QString writeError = QStringLiteral("写入失败");
    bool failRead = false;
    bool failWrite = false;

    QByteArray read(const QString &path) override
    {
        reads.append(path);
        if (failRead) {
            throw FileStoreError(readError);
        }
        const auto it = files.constFind(path);
        if (it == files.constEnd()) {
            throw FileStoreError(QStringLiteral("文件不存在：%1").arg(path));
        }
        return it.value();
    }

    void write(const QString &path, const QByteArray &bytes) override
    {
        writes.append(path);
        if (failWrite) {
            throw FileStoreError(writeError);
        }
        files.insert(path, bytes);
    }
};

class FakeApi final : public IFwmergeApi {
public:
    QHash<QString, LoadedImage> loads;
    QVector<ImageLoadRequest> loadRequests;
    QVector<MergePolicy> mergePolicies;
    QVector<ExportRequest> exportRequests;
    QHash<QString, QByteArray> exported;
    QString loadError = QStringLiteral("加载失败");
    QString mergeError = QStringLiteral("合并失败");
    QString compareError = QStringLiteral("对比失败");
    QString exportError = QStringLiteral("导出失败");
    bool loadOk = true;
    bool mergeOk = true;
    bool compareOk = true;
    bool exportOk = true;
    int mergeCalls = 0;
    int compareCalls = 0;

    bool load(const ImageLoadRequest &request, LoadedImage *out, QString *error) override
    {
        loadRequests.append(request);
        if (!loadOk) {
            if (error != nullptr) {
                *error = loadError;
            }
            return false;
        }
        const auto it = loads.constFind(request.path);
        if (it == loads.constEnd()) {
            if (error != nullptr) {
                *error = QStringLiteral("没有这个假文件：%1").arg(request.path);
            }
            return false;
        }
        *out = it.value();
        return true;
    }

    bool merge(const SparseImage &left, const SparseImage &right, MergePolicy policy,
               MergeResult *out, QString *error) override
    {
        ++mergeCalls;
        mergePolicies.append(policy);
        if (!mergeOk) {
            if (error != nullptr) {
                *error = mergeError;
            }
            return false;
        }
        try {
            *out = mergeImages(left, right, policy);
            return true;
        } catch (const std::exception &exception) {
            if (error != nullptr) {
                *error = QString::fromUtf8(exception.what());
            }
            return false;
        }
    }

    bool compare(const SparseImage &left, const SparseImage &right, ImageComparison *out,
                 QString *error) override
    {
        ++compareCalls;
        if (!compareOk) {
            if (error != nullptr) {
                *error = compareError;
            }
            return false;
        }
        *out = compareImages(left, right);
        return true;
    }

    bool exportImage(const SparseImage &image, const ExportRequest &request, ExportResult *out,
                     QString *error) override
    {
        exportRequests.append(request);
        if (!exportOk) {
            if (error != nullptr) {
                *error = exportError;
            }
            return false;
        }
        try {
            const QByteArray bytes = request.format == ImageFormat::IntelHex
                ? toIntelHex(image)
                : toBinary(image, request.binary);
            exported.insert(request.path, bytes);
            out->path = request.path;
            out->format = request.format;
            out->bytesWritten = bytes.size();
            return true;
        } catch (const std::exception &exception) {
            if (error != nullptr) {
                *error = QString::fromUtf8(exception.what());
            }
            return false;
        }
    }
};

class FakeHost final : public egt::IToolHost {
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

SparseImage imageFrom(std::initializer_list<std::pair<quint32, const char *>> parts)
{
    SparseImage image;
    for (const auto &part : parts) {
        image.insert(part.first, QByteArray::fromHex(part.second));
    }
    return image;
}

} // namespace

class TestFwmerge : public QObject {
    Q_OBJECT

private slots:
    // domain
    void hexParsesDataAndEof();
    void hexExtendedAddresses();
    void hexChecksumAndMalformed();
    void hexBoundsAndMissingEof();
    void hexWriterRoundtrip();
    void binaryLoadsAndWrites();
    void imageInsertAndAppend();
    void mergePoliciesAndStats();
    void mergeIdenticalAndDisjoint();
    void compareRangesAndStats();
    void compareTruncatesRanges();

    // application / infrastructure
    void serviceLoadsAutoHexAndBin();
    void serviceErrorsAreChinese();
    void serviceExportsHexAndBin();
    void fileStoreReadsAndWrites();

    // presentation
    void paneEmptyStateAndNoWrites();
    void paneLoadsSlotsAndSettings();
    void paneMergeCompareAndTables();
    void paneExport();
    void paneErrorsAndCancellation();

    // module
    void moduleActivatesAndOpensNothing();
    void moduleReactivatesAndFactoryIdentity();
};

// ---------------------------------------------------------------------------------------
// Intel HEX
// ---------------------------------------------------------------------------------------

void TestFwmerge::hexParsesDataAndEof()
{
    QByteArray text;
    text += "\xEF\xBB\xBF";
    text += "\r\n";
    text += hexLine(0x00, 0x0010, QByteArray::fromHex("01020304"));
    text += "\r\n";
    text += hexLine(0x00, 0x0000, QByteArray::fromHex("AABB"));
    text += "\r\n";
    text += eofRecord();
    text += "\r\n";

    const HexParseResult parsed = parseIntelHex(text);
    QCOMPARE(parsed.records, 3);
    QCOMPARE(parsed.dataRecords, 2);
    QCOMPARE(parsed.image.byteCount(), quint64(6));
    QCOMPARE(parsed.image.chunkCount(), 2);
    QVERIFY(parsed.image.firstAddress().has_value());
    QCOMPARE(*parsed.image.firstAddress(), quint32(0));
    QVERIFY(parsed.image.lastAddress().has_value());
    QCOMPARE(*parsed.image.lastAddress(), quint32(0x13));
    QVERIFY(parsed.image.byteAt(0x0000).has_value());
    QCOMPARE(int(*parsed.image.byteAt(0x0000)), 0xAA);
    QCOMPARE(int(*parsed.image.byteAt(0x0001)), 0xBB);
    QCOMPARE(int(*parsed.image.byteAt(0x0010)), 0x01);
    QCOMPARE(int(*parsed.image.byteAt(0x0013)), 0x04);
    QVERIFY(!parsed.image.byteAt(0x0002).has_value());

    // Lower-case hex is legal Intel HEX too.
    const HexParseResult lower = parseIntelHex(hexDocument(
        {hexLine(0x00, 0x0100, QByteArray::fromHex("0A0B")), eofRecord()}).toLower());
    QCOMPARE(lower.image.byteCount(), quint64(2));
    QCOMPARE(int(*lower.image.byteAt(0x0100)), 0x0A);
}

void TestFwmerge::hexExtendedAddresses()
{
    const QByteArray text = hexDocument({
        hexLine(0x04, 0, QByteArray::fromHex("0800")),
        hexLine(0x00, 0x0010, QByteArray::fromHex("11")),
        hexLine(0x02, 0, QByteArray::fromHex("1000")),
        hexLine(0x00, 0xFFFF, QByteArray::fromHex("22")),
        hexLine(0x04, 0, QByteArray::fromHex("0000")),
        hexLine(0x00, 0x0020, QByteArray::fromHex("33")),
        eofRecord(),
    });

    const HexParseResult parsed = parseIntelHex(text);
    QCOMPARE(parsed.dataRecords, 3);
    QCOMPARE(parsed.image.byteCount(), quint64(3));
    QCOMPARE(int(*parsed.image.byteAt(0x08000010)), 0x11);
    QCOMPARE(int(*parsed.image.byteAt(0x0001FFFF)), 0x22);
    QCOMPARE(int(*parsed.image.byteAt(0x00000020)), 0x33);
}

void TestFwmerge::hexChecksumAndMalformed()
{
    const QByteArray good = hexLine(0x00, 0x0000, QByteArray::fromHex("0102"));
    QByteArray badChecksum = good;
    const char last = badChecksum.at(badChecksum.size() - 1);
    badChecksum[badChecksum.size() - 1] = last == '0' ? '1' : '0';
    CaughtHex caught = catchHex([&] {
        parseIntelHex(hexDocument({badChecksum, eofRecord()}));
    });
    QVERIFY(caught.wasHexError);
    QVERIFY2(caught.message.contains(QStringLiteral("校验和")), qPrintable(caught.message));
    QVERIFY(caught.line.has_value());
    QCOMPARE(*caught.line, 1);

    caught = catchHex([&] { parseIntelHex(QByteArray("data without a colon\r\n")); });
    QVERIFY2(caught.message.contains(QStringLiteral("':'")), qPrintable(caught.message));
    QCOMPARE(*caught.line, 1);

    caught = catchHex([&] { parseIntelHex(hexDocument({QByteArray(":123"), eofRecord()})); });
    QVERIFY2(caught.message.contains(QStringLiteral("偶数")), qPrintable(caught.message));

    QByteArray wrongCount = good;
    wrongCount[1] = '0';
    wrongCount[2] = '3';
    caught = catchHex([&] { parseIntelHex(hexDocument({wrongCount, eofRecord()})); });
    QVERIFY2(caught.message.contains(QStringLiteral("长度不匹配")), qPrintable(caught.message));

    caught = catchHex([&] {
        parseIntelHex(hexDocument({hexLine(0x03, 0, QByteArray::fromHex("00000000")),
                                  eofRecord()}));
    });
    QVERIFY2(caught.message.contains(QStringLiteral("不支持的记录类型")),
             qPrintable(caught.message));

    caught = catchHex([&] {
        parseIntelHex(hexDocument({hexLine(0x01, 0x0001, QByteArray())}));
    });
    QVERIFY2(caught.message.contains(QStringLiteral("EOF")), qPrintable(caught.message));

    caught = catchHex([&] {
        parseIntelHex(hexDocument(
            {good, eofRecord(), hexLine(0x00, 0x0010, QByteArray::fromHex("03"))}));
    });
    QVERIFY2(caught.message.contains(QStringLiteral("EOF 记录之后")),
             qPrintable(caught.message));
    QVERIFY(caught.line.has_value());
    QCOMPARE(*caught.line, 3);

    caught = catchHex([&] { parseIntelHex(hexDocument({good})); });
    QVERIFY2(caught.message.contains(QStringLiteral("缺少 EOF")), qPrintable(caught.message));

    caught = catchHex([&] { parseIntelHex(QByteArray("\r\n   \r\n")); });
    QVERIFY2(caught.message.contains(QStringLiteral("文件为空")), qPrintable(caught.message));
}

void TestFwmerge::hexBoundsAndMissingEof()
{
    const QByteArray text = hexDocument({
        hexLine(0x00, 0x0000, QByteArray::fromHex("0102")),
        hexLine(0x00, 0x0002, QByteArray::fromHex("0304")),
        hexLine(0x00, 0x0004, QByteArray::fromHex("0506")),
        eofRecord(),
    });

    HexParseOptions options;
    options.maxRecords = 2;
    CaughtHex caught = catchHex([&] { parseIntelHex(text, options); });
    QVERIFY2(caught.message.contains(QStringLiteral("记录过多")), qPrintable(caught.message));
    QVERIFY(caught.line.has_value());
    QCOMPARE(*caught.line, 3);

    options = HexParseOptions{};
    options.maxImageBytes = 4;
    caught = catchHex([&] { parseIntelHex(text, options); });
    QVERIFY2(caught.message.contains(QStringLiteral("镜像超过")), qPrintable(caught.message));

    const QByteArray overflow = hexDocument({
        hexLine(0x04, 0, QByteArray::fromHex("FFFF")),
        hexLine(0x00, 0xFFFF, QByteArray::fromHex("0102")),
        eofRecord(),
    });
    caught = catchHex([&] { parseIntelHex(overflow); });
    QVERIFY2(caught.message.contains(QStringLiteral("32 位")), qPrintable(caught.message));
}

void TestFwmerge::hexWriterRoundtrip()
{
    SparseImage image;
    image.insert(0x0000, QByteArray::fromHex("01"));
    image.insert(0x0002, QByteArray::fromHex("0203"));
    image.insert(0xFFFF, QByteArray::fromHex("FF"));
    image.insert(0x10000, QByteArray::fromHex("000102030405060708090A0B0C0D0E0F1011"));
    image.insert(0x08000000, QByteArray::fromHex("DEADBEEF"));

    const QByteArray text = toIntelHex(image);
    QVERIFY(text.endsWith(":00000001FF\r\n"));
    QVERIFY(text.contains(":02000004"));
    QVERIFY(text.contains(":020000040800"));

    const QList<QByteArray> lines = text.split('\n');
    int dataRecords = 0;
    for (QByteArray line : lines) {
        line = line.trimmed();
        if (line.isEmpty()) {
            continue;
        }
        QVERIFY(line.startsWith(':'));
        if (line.mid(7, 2) == "00") {
            ++dataRecords;
            bool ok = false;
            const int count = line.mid(1, 2).toInt(&ok, 16);
            QVERIFY(ok);
            QVERIFY(count > 0);
            QVERIFY(count <= 16);
        }
    }
    QVERIFY(dataRecords >= 6);

    const HexParseResult parsed = parseIntelHex(text);
    QVERIFY(parsed.image == image);
    QCOMPARE(parsed.image.chunkCount(), image.chunkCount());

    // The writer crosses the 64 KiB page in separate records; the parser
    // coalesces the adjacent ranges back together.
    QCOMPARE(parsed.image.chunkCount(), 4);

    const QByteArray emptyText = toIntelHex(SparseImage());
    QCOMPARE(emptyText, QByteArray(":00000001FF\r\n"));
    const HexParseResult empty = parseIntelHex(emptyText);
    QVERIFY(empty.image.isEmpty());
    QCOMPARE(empty.records, 1);
}

// ---------------------------------------------------------------------------------------
// BIN and sparse image
// ---------------------------------------------------------------------------------------

void TestFwmerge::binaryLoadsAndWrites()
{
    const SparseImage image = loadBinary(QByteArray::fromHex("010203"), 0x1000);
    QCOMPARE(image.byteCount(), quint64(3));
    QCOMPARE(image.chunkCount(), 1);
    QVERIFY(image.firstAddress().has_value());
    QCOMPARE(*image.firstAddress(), quint32(0x1000));
    QCOMPARE(int(*image.byteAt(0x1002)), 0x03);

    QVERIFY(catchMessage([] {
        loadBinary(QByteArray(), 0);
    }).contains(QStringLiteral("为空")));
    QVERIFY(catchMessage([] {
        loadBinary(QByteArray(4, char(0)), 0xFFFFFFFE);
    }).contains(QStringLiteral("32 位")));

    SparseImage sparse = imageFrom({{0x1000, "0102"}, {0x1004, "05"}});
    BinWriteOptions options;
    options.baseAddress = 0x1000;
    options.gapPolicy = BinGapPolicy::FillZero;
    QCOMPARE(toBinary(sparse, options), QByteArray::fromHex("0102000005"));

    options.gapPolicy = BinGapPolicy::FillErase;
    QCOMPARE(toBinary(sparse, options), QByteArray::fromHex("0102FFFF05"));

    options.gapPolicy = BinGapPolicy::Reject;
    QVERIFY(catchMessage([&] {
        toBinary(sparse, options);
    }).contains(QStringLiteral("空洞")));

    options.baseAddress = 0x0FFE;
    options.gapPolicy = BinGapPolicy::FillZero;
    QCOMPARE(toBinary(sparse, options), QByteArray::fromHex("00000102000005"));

    options.baseAddress = 0x1001;
    QVERIFY(catchMessage([&] {
        toBinary(sparse, options);
    }).contains(QStringLiteral("高于")));

    const SparseImage dense = loadBinary(QByteArray::fromHex("0102"), 0x1000);
    options.baseAddress = 0x1000;
    options.gapPolicy = BinGapPolicy::Reject;
    QCOMPARE(toBinary(dense, options), QByteArray::fromHex("0102"));

    QVERIFY(catchMessage([] {
        toBinary(SparseImage(), BinWriteOptions{});
    }).contains(QStringLiteral("为空")));
}

void TestFwmerge::imageInsertAndAppend()
{
    SparseImage image;
    image.insert(0x10, QByteArray::fromHex("0102"));
    image.insert(0x12, QByteArray::fromHex("0304"));
    QCOMPARE(image.byteCount(), quint64(4));
    QCOMPARE(image.chunkCount(), 1);
    QCOMPARE(image.span(), quint64(4));

    image.insert(0x11, QByteArray::fromHex("09"));
    QCOMPARE(image.byteCount(), quint64(4));
    QCOMPARE(image.chunkCount(), 1);
    QCOMPARE(int(*image.byteAt(0x11)), 0x09);

    image.insert(0x20, QByteArray::fromHex("05"));
    QCOMPARE(image.chunkCount(), 2);
    QCOMPARE(image.span(), quint64(0x11));

    SparseImage tail = imageFrom({{0x1000, "0607"}});
    image.append(tail);
    QCOMPARE(int(*image.byteAt(0x21)), 0x06);
    QCOMPARE(int(*image.byteAt(0x22)), 0x07);
    QCOMPARE(image.chunkCount(), 2);
    QCOMPARE(int(*tail.byteAt(0x1000)), 0x06);

    SparseImage adopted;
    adopted.append(tail);
    QVERIFY(adopted == tail);

    QVERIFY(catchMessage([&] {
        image.insert(0xFFFFFFFF, QByteArray::fromHex("0102"));
    }).contains(QStringLiteral("32 位")));

    QVERIFY(image.ranges().first().address < image.ranges().last().address);
}

// ---------------------------------------------------------------------------------------
// Merge and compare
// ---------------------------------------------------------------------------------------

void TestFwmerge::mergePoliciesAndStats()
{
    const SparseImage left = imageFrom({{0x100, "01020304"}});
    const SparseImage right = imageFrom({{0x102, "030905"}});

    const MergeResult rightWins = mergeImages(left, right, MergePolicy::KeepRight);
    QCOMPARE(rightWins.stats.leftBytes, quint64(4));
    QCOMPARE(rightWins.stats.rightBytes, quint64(3));
    QCOMPARE(rightWins.stats.overlapBytes, quint64(2));
    QCOMPARE(rightWins.stats.identicalBytes, quint64(1));
    QCOMPARE(rightWins.stats.conflictBytes, quint64(1));
    QCOMPARE(rightWins.stats.leftOnlyBytes, quint64(2));
    QCOMPARE(rightWins.stats.rightOnlyBytes, quint64(1));
    QCOMPARE(rightWins.stats.mergedBytes, quint64(5));
    QCOMPARE(rightWins.stats.conflictRangeCount, quint64(1));
    QVERIFY(!rightWins.stats.conflictsTruncated);
    QCOMPARE(rightWins.conflicts.size(), 1);
    QCOMPARE(rightWins.conflicts.at(0).address, quint32(0x103));
    QCOMPARE(rightWins.conflicts.at(0).length, quint64(1));
    QCOMPARE(rightWins.conflicts.at(0).leftPreview, QByteArray::fromHex("04"));
    QCOMPARE(rightWins.conflicts.at(0).rightPreview, QByteArray::fromHex("09"));
    QCOMPARE(int(*rightWins.merged.byteAt(0x103)), 0x09);
    QCOMPARE(int(*rightWins.merged.byteAt(0x104)), 0x05);

    const MergeResult leftWins = mergeImages(left, right, MergePolicy::KeepLeft);
    QCOMPARE(int(*leftWins.merged.byteAt(0x103)), 0x04);
    QCOMPARE(int(*leftWins.merged.byteAt(0x104)), 0x05);
    QCOMPARE(leftWins.stats.mergedBytes, quint64(5));
    QCOMPARE(leftWins.stats.conflictBytes, quint64(1));

    const QString rejected = catchMessage([&] {
        mergeImages(left, right, MergePolicy::RejectOnConflict);
    });
    QVERIFY2(rejected.contains(QStringLiteral("冲突")), qPrintable(rejected));
}

void TestFwmerge::mergeIdenticalAndDisjoint()
{
    const SparseImage image = imageFrom({{0x100, "010203"}});
    const MergeResult same = mergeImages(image, image, MergePolicy::KeepRight);
    QCOMPARE(same.stats.overlapBytes, quint64(3));
    QCOMPARE(same.stats.identicalBytes, quint64(3));
    QCOMPARE(same.stats.conflictBytes, quint64(0));
    QCOMPARE(same.stats.leftOnlyBytes, quint64(0));
    QCOMPARE(same.stats.rightOnlyBytes, quint64(0));
    QCOMPARE(same.stats.mergedBytes, quint64(3));
    QVERIFY(same.conflicts.isEmpty());
    QVERIFY(same.merged == image);

    const SparseImage left = imageFrom({{0x100, "01"}});
    const SparseImage right = imageFrom({{0x200, "02"}});
    const MergeResult disjoint = mergeImages(left, right, MergePolicy::KeepRight);
    QCOMPARE(disjoint.stats.overlapBytes, quint64(0));
    QCOMPARE(disjoint.stats.conflictBytes, quint64(0));
    QCOMPARE(disjoint.stats.mergedBytes, quint64(2));
    QCOMPARE(disjoint.merged.chunkCount(), 2);
    QCOMPARE(int(*disjoint.merged.byteAt(0x100)), 0x01);
    QCOMPARE(int(*disjoint.merged.byteAt(0x200)), 0x02);
}

void TestFwmerge::compareRangesAndStats()
{
    const SparseImage left = imageFrom({{0x10, "010203"}, {0x20, "09"}});
    const SparseImage right = imageFrom({{0x10, "010703"}, {0x22, "08"}});

    const ImageComparison comparison = compareImages(left, right);
    QCOMPARE(comparison.stats.leftBytes, quint64(4));
    QCOMPARE(comparison.stats.rightBytes, quint64(4));
    QCOMPARE(comparison.stats.sameBytes, quint64(2));
    QCOMPARE(comparison.stats.changedBytes, quint64(1));
    QCOMPARE(comparison.stats.removedBytes, quint64(1));
    QCOMPARE(comparison.stats.addedBytes, quint64(1));
    QCOMPARE(comparison.stats.rangeCount, quint64(3));
    QVERIFY(!comparison.stats.rangesTruncated);
    QCOMPARE(comparison.ranges.size(), 3);

    const DiffRange &changed = comparison.ranges.at(0);
    QVERIFY(changed.kind == DiffKind::Changed);
    QCOMPARE(changed.address, quint32(0x11));
    QCOMPARE(changed.length, quint64(1));
    QCOMPARE(changed.leftPreview, QByteArray::fromHex("02"));
    QCOMPARE(changed.rightPreview, QByteArray::fromHex("07"));

    const DiffRange &removed = comparison.ranges.at(1);
    QVERIFY(removed.kind == DiffKind::Removed);
    QCOMPARE(removed.address, quint32(0x20));
    QCOMPARE(removed.length, quint64(1));
    QCOMPARE(removed.leftPreview, QByteArray::fromHex("09"));
    QVERIFY(removed.rightPreview.isEmpty());

    const DiffRange &added = comparison.ranges.at(2);
    QVERIFY(added.kind == DiffKind::Added);
    QCOMPARE(added.address, quint32(0x22));
    QCOMPARE(added.length, quint64(1));
    QVERIFY(added.leftPreview.isEmpty());
    QCOMPARE(added.rightPreview, QByteArray::fromHex("08"));

    const ImageComparison identical = compareImages(left, left);
    QCOMPARE(identical.stats.rangeCount, quint64(0));
    QVERIFY(identical.ranges.isEmpty());
    QCOMPARE(identical.stats.sameBytes, quint64(4));

    const SparseImage runsLeft = imageFrom({{0x10, "000102"}});
    const SparseImage runsRight = imageFrom({{0x10, "00FFFF"}});
    const ImageComparison runs = compareImages(runsLeft, runsRight);
    QCOMPARE(runs.stats.rangeCount, quint64(1));
    QCOMPARE(runs.ranges.at(0).address, quint32(0x11));
    QCOMPARE(runs.ranges.at(0).length, quint64(2));
    QCOMPARE(runs.ranges.at(0).leftPreview, QByteArray::fromHex("0102"));
    QCOMPARE(runs.ranges.at(0).rightPreview, QByteArray::fromHex("FFFF"));

    // Partially overlapping ranges: the leading/trailing one-sided bytes must
    // be reported, not silently folded into the overlap.
    const SparseImage overlapLeft = imageFrom({{0x100, "01020304"}});
    const SparseImage overlapRight = imageFrom({{0x102, "030905"}});
    const ImageComparison partial = compareImages(overlapLeft, overlapRight);
    QCOMPARE(partial.stats.removedBytes, quint64(2));
    QCOMPARE(partial.stats.changedBytes, quint64(1));
    QCOMPARE(partial.stats.addedBytes, quint64(1));
    QCOMPARE(partial.ranges.size(), 3);
    QVERIFY(partial.ranges.at(0).kind == DiffKind::Removed);
    QCOMPARE(partial.ranges.at(0).address, quint32(0x100));
    QCOMPARE(partial.ranges.at(0).length, quint64(2));
    QVERIFY(partial.ranges.at(1).kind == DiffKind::Changed);
    QCOMPARE(partial.ranges.at(1).address, quint32(0x103));
    QVERIFY(partial.ranges.at(2).kind == DiffKind::Added);
    QCOMPARE(partial.ranges.at(2).address, quint32(0x104));

    const SparseImage laterLeft = imageFrom({{0x102, "0304"}});
    const SparseImage earlierRight = imageFrom({{0x100, "01020304"}});
    const ImageComparison rightPrefix = compareImages(laterLeft, earlierRight);
    QCOMPARE(rightPrefix.stats.addedBytes, quint64(2));
    QCOMPARE(rightPrefix.stats.removedBytes, quint64(0));
    QCOMPARE(rightPrefix.ranges.size(), 1);
    QVERIFY(rightPrefix.ranges.at(0).kind == DiffKind::Added);
    QCOMPARE(rightPrefix.ranges.at(0).address, quint32(0x100));
    QCOMPARE(rightPrefix.ranges.at(0).length, quint64(2));
}

void TestFwmerge::compareTruncatesRanges()
{
    QByteArray leftBytes(100002, char(0));
    QByteArray rightBytes(100002, char(0));
    for (int index = 1; index < rightBytes.size(); index += 2) {
        rightBytes[index] = char(0x7F);
    }
    SparseImage left;
    SparseImage right;
    left.insert(0, leftBytes);
    right.insert(0, rightBytes);

    const ImageComparison comparison = compareImages(left, right);
    QCOMPARE(comparison.stats.rangeCount, quint64(50001));
    QVERIFY(comparison.stats.rangesTruncated);
    QCOMPARE(comparison.ranges.size(), kMaxRangeRows);
    QCOMPARE(comparison.stats.changedBytes, quint64(50001));
}

// ---------------------------------------------------------------------------------------
// Application and infrastructure
// ---------------------------------------------------------------------------------------

void TestFwmerge::serviceLoadsAutoHexAndBin()
{
    auto store = std::make_shared<FakeStore>();
    store->files.insert(
        QStringLiteral("/tmp/a.hex"),
        hexDocument({hexLine(0x00, 0x0010, QByteArray::fromHex("0102")), eofRecord()}));
    store->files.insert(QStringLiteral("/tmp/a.bin"), QByteArray::fromHex("010203"));
    FwmergeService service(store);

    ImageLoadRequest request;
    request.path = QStringLiteral("/tmp/a.hex");
    LoadedImage loaded;
    QString error;
    QVERIFY(service.load(request, &loaded, &error));
    QVERIFY(error.isEmpty());
    QVERIFY(loaded.info.format == ImageFormat::IntelHex);
    QCOMPARE(loaded.info.byteCount, quint64(2));
    QCOMPARE(loaded.info.chunkCount, 1);
    QVERIFY(loaded.info.firstAddress.has_value());
    QCOMPARE(*loaded.info.firstAddress, quint32(0x10));
    QCOMPARE(*loaded.info.lastAddress, quint32(0x11));
    QCOMPARE(loaded.info.recordCount, 2);

    request.path = QStringLiteral("/tmp/a.bin");
    request.baseAddress = 0x1000;
    QVERIFY(service.load(request, &loaded, &error));
    QVERIFY(loaded.info.format == ImageFormat::Binary);
    QCOMPARE(loaded.info.byteCount, quint64(3));
    QCOMPARE(loaded.info.chunkCount, 1);
    QCOMPARE(*loaded.info.firstAddress, quint32(0x1000));
    QCOMPARE(*loaded.info.lastAddress, quint32(0x1002));
    QCOMPARE(loaded.info.recordCount, 0);
    QCOMPARE(int(*loaded.image.byteAt(0x1001)), 0x02);
}

void TestFwmerge::serviceErrorsAreChinese()
{
    auto store = std::make_shared<FakeStore>();
    store->files.insert(QStringLiteral("/tmp/bad.hex"), QByteArray("not intel hex"));
    FwmergeService service(store);

    ImageLoadRequest request;
    request.path = QStringLiteral("/tmp/bad.hex");
    request.format = ImageFormat::IntelHex;
    LoadedImage loaded;
    QString error;
    QVERIFY(!service.load(request, &loaded, &error));
    QVERIFY2(error.contains(QStringLiteral("加载")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("/tmp/bad.hex")), qPrintable(error));

    request.path.clear();
    QVERIFY(!service.load(request, &loaded, &error));
    QVERIFY2(error.contains(QStringLiteral("请先选择")), qPrintable(error));

    request.path = QStringLiteral("/tmp/missing.bin");
    request.format = ImageFormat::Auto;
    QVERIFY(!service.load(request, &loaded, &error));
    QVERIFY2(error.contains(QStringLiteral("文件不存在")), qPrintable(error));

    QVERIFY(!service.load(ImageLoadRequest{}, nullptr, &error));
    QVERIFY2(error.contains(QStringLiteral("内部错误")), qPrintable(error));

    const SparseImage left = imageFrom({{0x100, "0102"}});
    const SparseImage right = imageFrom({{0x101, "09"}});
    MergeResult merged;
    QVERIFY(!service.merge(left, right, MergePolicy::RejectOnConflict, &merged, &error));
    QVERIFY2(error.contains(QStringLiteral("合并失败")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("冲突")), qPrintable(error));

    QVERIFY(!service.merge(left, right, MergePolicy::KeepRight, nullptr, &error));
    QVERIFY2(error.contains(QStringLiteral("内部错误")), qPrintable(error));
}

void TestFwmerge::serviceExportsHexAndBin()
{
    auto store = std::make_shared<FakeStore>();
    FwmergeService service(store);
    const SparseImage image = imageFrom({{0x100, "0102"}, {0x104, "05"}});

    ExportRequest request;
    request.path = QStringLiteral("/out/merged.hex");
    request.format = ImageFormat::IntelHex;
    ExportResult result;
    QString error;
    QVERIFY(service.exportImage(image, request, &result, &error));
    QVERIFY(error.isEmpty());
    QCOMPARE(result.path, QStringLiteral("/out/merged.hex"));
    QVERIFY(result.format == ImageFormat::IntelHex);
    QVERIFY(result.bytesWritten > 0);
    QCOMPARE(result.bytesWritten, qint64(store->files.value(request.path).size()));
    QVERIFY(parseIntelHex(store->files.value(request.path)).image == image);

    request.path = QStringLiteral("/out/merged.bin");
    request.format = ImageFormat::Binary;
    request.binary.baseAddress = 0x100;
    request.binary.gapPolicy = BinGapPolicy::FillErase;
    QVERIFY(service.exportImage(image, request, &result, &error));
    QCOMPARE(store->files.value(request.path), QByteArray::fromHex("0102FFFF05"));
    QVERIFY(result.format == ImageFormat::Binary);

    request.format = ImageFormat::Auto;
    QVERIFY(!service.exportImage(image, request, &result, &error));
    QVERIFY2(error.contains(QStringLiteral("导出格式")), qPrintable(error));

    request.path = QStringLiteral("/out/empty.hex");
    request.format = ImageFormat::IntelHex;
    QVERIFY(!service.exportImage(SparseImage(), request, &result, &error));
    QVERIFY2(error.contains(QStringLiteral("镜像为空")), qPrintable(error));

    request.path.clear();
    QVERIFY(!service.exportImage(image, request, &result, &error));
    QVERIFY2(error.contains(QStringLiteral("请选择导出文件")), qPrintable(error));

    request.path = QStringLiteral("/out/fail.bin");
    request.format = ImageFormat::Binary;
    request.binary.baseAddress = 0x100;
    request.binary.gapPolicy = BinGapPolicy::FillZero;
    store->failWrite = true;
    store->writeError = QStringLiteral("磁盘已满");
    QVERIFY(!service.exportImage(image, request, &result, &error));
    QVERIFY2(error.contains(QStringLiteral("磁盘已满")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("/out/fail.bin")), qPrintable(error));

    QVERIFY(!service.exportImage(image, request, nullptr, &error));
    QVERIFY2(error.contains(QStringLiteral("内部错误")), qPrintable(error));
}

void TestFwmerge::fileStoreReadsAndWrites()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("data.bin"));
    FileImageStore store;
    const QByteArray data = QByteArray::fromHex("010203");
    store.write(path, data);
    QCOMPARE(store.read(path), data);

    QString message = catchMessage([&] {
        store.read(dir.filePath(QStringLiteral("missing.bin")));
    });
    QVERIFY2(message.contains(QStringLiteral("不存在")), qPrintable(message));

    message = catchMessage([&] { store.read(dir.path()); });
    QVERIFY2(message.contains(QStringLiteral("目录")), qPrintable(message));

    FileImageStore small(2);
    message = catchMessage([&] { small.write(dir.filePath(QStringLiteral("big.bin")), data); });
    QVERIFY2(message.contains(QStringLiteral("过大")), qPrintable(message));

    message = catchMessage([&] { small.read(path); });
    QVERIFY2(message.contains(QStringLiteral("过大")), qPrintable(message));
}

// ---------------------------------------------------------------------------------------
// Pane
// ---------------------------------------------------------------------------------------

void TestFwmerge::paneEmptyStateAndNoWrites()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString iniPath = dir.filePath(QStringLiteral("egt.ini"));
    auto settings = std::make_shared<Settings>(iniPath);
    FakeApi api;
    FwmergePane pane(api, FwmergePickers{}, settings);

    QCOMPARE(api.loadRequests.size(), 0);
    QCOMPARE(api.mergeCalls, 0);
    QCOMPARE(api.compareCalls, 0);
    QVERIFY(!pane.hasImage(0));
    QVERIFY(!pane.hasImage(1));
    QVERIFY(!pane.hasMergedImage());
    QVERIFY(!pane.mergeButton()->isEnabled());
    QVERIFY(!pane.compareButton()->isEnabled());
    QVERIFY(!pane.exportHexButton()->isEnabled());
    QVERIFY(!pane.exportBinButton()->isEnabled());
    QCOMPARE(pane.conflictTable()->rowCount(), 0);
    QCOMPARE(pane.diffTable()->rowCount(), 0);
    QVERIFY(pane.infoLabel(0)->text().contains(QStringLiteral("尚未加载")));
    QVERIFY(pane.mergeSummary()->text().contains(QStringLiteral("尚未合并")));
    QVERIFY(pane.diffSummary()->text().contains(QStringLiteral("尚未对比")));
    QVERIFY(!QFile::exists(iniPath));
}

void TestFwmerge::paneLoadsSlotsAndSettings()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto settings = std::make_shared<Settings>(dir.filePath(QStringLiteral("egt.ini")));
    FakeApi api;
    const QString pathA = dir.filePath(QStringLiteral("a.hex"));
    const QString pathB = dir.filePath(QStringLiteral("b.bin"));
    api.loads.insert(pathA, makeLoaded(imageFrom({{0x10, "0102"}}), ImageFormat::IntelHex,
                                       pathA, 2));
    api.loads.insert(pathB, makeLoaded(imageFrom({{0x1000, "0304"}}), ImageFormat::Binary,
                                       pathB));

    QStringList openDirs;
    FwmergePickers pickers;
    pickers.open = [&](QWidget *, const QString &, const QString &, const QString &dirPath) {
        openDirs.append(dirPath);
        return pathA;
    };
    FwmergePane pane(api, pickers, settings);

    pane.browseButton(0)->click();
    QCOMPARE(api.loadRequests.size(), 1);
    QCOMPARE(api.loadRequests.at(0).path, pathA);
    QVERIFY(api.loadRequests.at(0).format == ImageFormat::Auto);
    QCOMPARE(pane.pathEdit(0)->text(), pathA);
    QVERIFY(pane.hasImage(0));
    QVERIFY(pane.infoLabel(0)->text().contains(QStringLiteral("HEX")));
    QVERIFY(pane.infoLabel(0)->text().contains(QStringLiteral("2 字节")));
    QCOMPARE(pane.pathEdit(0)->text(), pathA);
    QCOMPARE(openDirs.size(), 1);
    QVERIFY(openDirs.at(0).isEmpty());
    QCOMPARE(settings->stringValue(QStringLiteral("fwmerge/lastDir")), dir.path());

    // The next dialog starts in the remembered directory.
    pane.browseButton(0)->click();
    QCOMPARE(openDirs.size(), 2);
    QCOMPARE(openDirs.at(1), dir.path());

    pane.formatCombo(1)->setCurrentIndex(
        pane.formatCombo(1)->findData(int(ImageFormat::Binary)));
    pane.baseEdit(1)->setText(QStringLiteral("0x00001000"));
    pane.pathEdit(1)->setText(pathB);
    pane.loadButton(1)->click();
    QCOMPARE(api.loadRequests.size(), 3);
    const ImageLoadRequest &request = api.loadRequests.at(2);
    QCOMPARE(request.path, pathB);
    QVERIFY(request.format == ImageFormat::Binary);
    QCOMPARE(request.baseAddress, quint32(0x1000));
    QVERIFY(pane.hasImage(1));
    QVERIFY(pane.mergeButton()->isEnabled());
    QVERIFY(pane.compareButton()->isEnabled());
    QVERIFY(pane.infoLabel(1)->text().contains(QStringLiteral("BIN")));

    // Switching slot 1 to HEX disables its base address field.
    pane.formatCombo(0)->setCurrentIndex(
        pane.formatCombo(0)->findData(int(ImageFormat::IntelHex)));
    QVERIFY(!pane.baseEdit(0)->isEnabled());
    QVERIFY(pane.baseEdit(1)->isEnabled());
}

void TestFwmerge::paneMergeCompareAndTables()
{
    FakeApi api;
    const QString pathA = QStringLiteral("/tmp/a.hex");
    const QString pathB = QStringLiteral("/tmp/b.hex");
    api.loads.insert(pathA, makeLoaded(imageFrom({{0x100, "01020304"}}), ImageFormat::IntelHex,
                                       pathA, 2));
    api.loads.insert(pathB, makeLoaded(imageFrom({{0x102, "030905"}}), ImageFormat::IntelHex,
                                       pathB, 2));
    FwmergePane pane(api);

    pane.pathEdit(0)->setText(pathA);
    pane.loadButton(0)->click();
    pane.pathEdit(1)->setText(pathB);
    pane.loadButton(1)->click();
    QVERIFY(pane.hasImage(0));
    QVERIFY(pane.hasImage(1));
    QVERIFY(pane.mergeButton()->isEnabled());

    pane.mergeButton()->click();
    QCOMPARE(api.mergeCalls, 1);
    QVERIFY(api.mergePolicies.last() == MergePolicy::KeepRight);
    QVERIFY(pane.hasMergedImage());
    QVERIFY(pane.mergedImage()->byteAt(0x103).has_value());
    QCOMPARE(int(*pane.mergedImage()->byteAt(0x103)), 0x09);
    QCOMPARE(pane.conflictTable()->rowCount(), 1);
    QCOMPARE(pane.conflictTable()->item(0, 0)->text(), QStringLiteral("0x00000103"));
    QCOMPARE(pane.conflictTable()->item(0, 1)->text(), QStringLiteral("1"));
    QCOMPARE(pane.conflictTable()->item(0, 2)->text(), QStringLiteral("04"));
    QCOMPARE(pane.conflictTable()->item(0, 3)->text(), QStringLiteral("09"));
    QVERIFY(pane.mergeSummary()->text().contains(QStringLiteral("重叠 2")));
    QVERIFY(pane.mergeSummary()->text().contains(QStringLiteral("冲突 1")));
    QVERIFY(pane.mergeNote()->text().contains(QStringLiteral("1 段冲突")));
    QVERIFY(pane.exportHexButton()->isEnabled());
    QVERIFY(pane.exportBinButton()->isEnabled());
    QCOMPARE(pane.exportBaseEdit()->text(), QStringLiteral("0x00000100"));

    pane.compareButton()->click();
    QCOMPARE(api.compareCalls, 1);
    QCOMPARE(pane.diffTable()->rowCount(), 3);
    QVERIFY(pane.comparison().has_value());
    QCOMPARE(pane.diffTable()->item(0, 0)->text(), QStringLiteral("仅 A（移除）"));
    QCOMPARE(pane.diffTable()->item(0, 1)->text(), QStringLiteral("0x00000100"));
    QCOMPARE(pane.diffTable()->item(0, 2)->text(), QStringLiteral("2"));
    QCOMPARE(pane.diffTable()->item(1, 0)->text(), QStringLiteral("内容不同"));
    QCOMPARE(pane.diffTable()->item(2, 0)->text(), QStringLiteral("仅 B（新增）"));
    QVERIFY(pane.diffSummary()->text().contains(QStringLiteral("变更 1")));
    QVERIFY(pane.diffNote()->text().contains(QStringLiteral("3 段")));

    // Keep-left: the conflicting byte keeps A's value.
    pane.policyCombo()->setCurrentIndex(
        pane.policyCombo()->findData(int(MergePolicy::KeepLeft)));
    pane.mergeButton()->click();
    QCOMPARE(int(*pane.mergedImage()->byteAt(0x103)), 0x04);
    QCOMPARE(int(*pane.mergedImage()->byteAt(0x104)), 0x05);

    // Reject: the failure is reported and the stale merge is dropped.
    pane.policyCombo()->setCurrentIndex(
        pane.policyCombo()->findData(int(MergePolicy::RejectOnConflict)));
    pane.mergeButton()->click();
    QVERIFY(!pane.hasMergedImage());
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("冲突")));
    QCOMPARE(pane.conflictTable()->rowCount(), 0);
    QVERIFY(!pane.exportHexButton()->isEnabled());
    QVERIFY(!pane.exportBinButton()->isEnabled());
}

void TestFwmerge::paneExport()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto settings = std::make_shared<Settings>(dir.filePath(QStringLiteral("egt.ini")));
    FakeApi api;
    const QString pathA = QStringLiteral("/tmp/a.hex");
    const QString pathB = QStringLiteral("/tmp/b.hex");
    api.loads.insert(pathA, makeLoaded(imageFrom({{0x100, "0102"}}), ImageFormat::IntelHex,
                                       pathA));
    api.loads.insert(pathB, makeLoaded(imageFrom({{0x104, "05"}}), ImageFormat::IntelHex,
                                       pathB));

    QString savePath;
    QStringList saveDirs;
    QStringList suggestedNames;
    FwmergePickers pickers;
    pickers.save = [&](QWidget *, const QString &, const QString &suggested,
                       const QString &, const QString &dirPath) {
        suggestedNames.append(suggested);
        saveDirs.append(dirPath);
        return savePath;
    };
    FwmergePane pane(api, pickers, settings);
    pane.pathEdit(0)->setText(pathA);
    pane.loadButton(0)->click();
    pane.pathEdit(1)->setText(pathB);
    pane.loadButton(1)->click();
    pane.mergeButton()->click();
    QVERIFY(pane.hasMergedImage());

    // Cancelled save dialog: nothing is exported, nothing is remembered.
    pane.exportHexButton()->click();
    QCOMPARE(api.exportRequests.size(), 0);
    QVERIFY(!QFile::exists(dir.filePath(QStringLiteral("egt.ini"))));

    savePath = dir.filePath(QStringLiteral("merged.hex"));
    pane.exportHexButton()->click();
    QCOMPARE(api.exportRequests.size(), 1);
    QVERIFY(api.exportRequests.at(0).format == ImageFormat::IntelHex);
    QCOMPARE(api.exportRequests.at(0).path, savePath);
    QCOMPARE(suggestedNames.at(1), QStringLiteral("merged.hex"));
    QCOMPARE(settings->stringValue(QStringLiteral("fwmerge/lastExportDir")), dir.path());
    QVERIFY(pane.statusLabel()->text().contains(QStringLiteral("已导出")));

    savePath = dir.filePath(QStringLiteral("merged.bin"));
    pane.exportBaseEdit()->setText(QStringLiteral("0x00000100"));
    pane.gapCombo()->setCurrentIndex(pane.gapCombo()->findData(int(BinGapPolicy::FillErase)));
    pane.exportBinButton()->click();
    QCOMPARE(api.exportRequests.size(), 2);
    QVERIFY(api.exportRequests.at(1).format == ImageFormat::Binary);
    QCOMPARE(api.exportRequests.at(1).binary.baseAddress, quint32(0x100));
    QVERIFY(api.exportRequests.at(1).binary.gapPolicy == BinGapPolicy::FillErase);
    QCOMPARE(saveDirs.last(), dir.path());

    // An invalid base stops before the facade is called.
    pane.exportBaseEdit()->setText(QStringLiteral("not-hex"));
    savePath = dir.filePath(QStringLiteral("bad.bin"));
    pane.exportBinButton()->click();
    QCOMPARE(api.exportRequests.size(), 2);
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("起始地址无效")));

    // Slot 1 now formats the suggested name from the export directory.
    pane.exportBaseEdit()->setText(QStringLiteral("0x00000100"));
    savePath = dir.filePath(QStringLiteral("merged.bin"));
    pane.exportBinButton()->click();
    QCOMPARE(suggestedNames.last(), QStringLiteral("merged.bin"));
    QCOMPARE(saveDirs.last(), dir.path());

    pane.exportHexButton()->click();
    QCOMPARE(api.exportRequests.size(), 4);
}

void TestFwmerge::paneErrorsAndCancellation()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString iniPath = dir.filePath(QStringLiteral("egt.ini"));
    auto settings = std::make_shared<Settings>(iniPath);
    FakeApi api;
    api.loadOk = false;
    api.loadError = QStringLiteral("加载失败：坏文件");

    int openCalls = 0;
    FwmergePickers pickers;
    pickers.open = [&](QWidget *, const QString &, const QString &, const QString &) {
        ++openCalls;
        return QString();
    };
    FwmergePane pane(api, pickers, settings);

    pane.browseButton(0)->click();
    QCOMPARE(openCalls, 1);
    QCOMPARE(api.loadRequests.size(), 0);
    QVERIFY(pane.pathEdit(0)->text().isEmpty());
    QVERIFY(!QFile::exists(iniPath));

    pane.pathEdit(0)->setText(QStringLiteral("/tmp/missing.hex"));
    pane.loadButton(0)->click();
    QCOMPARE(api.loadRequests.size(), 1);
    QVERIFY(!pane.hasImage(0));
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("坏文件")));

    pane.pathEdit(0)->clear();
    pane.loadButton(0)->click();
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("请先选择")));

    // A BIN load with an unparsable base address does not reach the facade.
    pane.pathEdit(0)->setText(QStringLiteral("/tmp/a.bin"));
    pane.formatCombo(0)->setCurrentIndex(
        pane.formatCombo(0)->findData(int(ImageFormat::Binary)));
    pane.baseEdit(0)->setText(QStringLiteral("oops"));
    pane.loadButton(0)->click();
    QCOMPARE(api.loadRequests.size(), 1);
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("起始地址无效")));

    // Successful loads, then a failing merge.
    api.loadOk = true;
    api.loads.insert(QStringLiteral("/tmp/a.bin"),
                     makeLoaded(imageFrom({{0x100, "0102"}}), ImageFormat::Binary,
                                QStringLiteral("/tmp/a.bin")));
    api.loads.insert(QStringLiteral("/tmp/b.hex"),
                     makeLoaded(imageFrom({{0x101, "09"}}), ImageFormat::IntelHex,
                                QStringLiteral("/tmp/b.hex")));
    pane.baseEdit(0)->setText(QStringLiteral("0x00000100"));
    pane.loadButton(0)->click();
    QVERIFY(pane.hasImage(0));
    pane.pathEdit(1)->setText(QStringLiteral("/tmp/b.hex"));
    pane.loadButton(1)->click();
    QVERIFY(pane.hasImage(1));
    QVERIFY(pane.errorLabel()->text().isEmpty());

    api.mergeOk = false;
    api.mergeError = QStringLiteral("合并失败：boom");
    pane.mergeButton()->click();
    QVERIFY(!pane.hasMergedImage());
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("boom")));

    api.compareOk = false;
    api.compareError = QStringLiteral("对比失败：oof");
    pane.compareButton()->click();
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("oof")));
    QCOMPARE(pane.diffTable()->rowCount(), 0);
    QVERIFY(pane.diffSummary()->text().contains(QStringLiteral("对比失败")));
}

// ---------------------------------------------------------------------------------------
// Module
// ---------------------------------------------------------------------------------------

void TestFwmerge::moduleActivatesAndOpensNothing()
{
    FakeHost host;
    auto api = std::make_unique<FakeApi>();
    FakeApi *rawApi = api.get();
    FwmergeModule module(std::move(api));

    QCOMPARE(module.id(), QStringLiteral("fwmerge"));
    QCOMPARE(module.title(), QStringLiteral("固件合并"));
    QCOMPARE(FwmergeModule::paneId(), QStringLiteral("fwmerge.main"));

    module.activate(host);
    QCOMPARE(host.panes.size(), 1);
    QCOMPARE(host.panes.at(0).id, QStringLiteral("fwmerge.main"));
    QCOMPARE(host.panes.at(0).title, QStringLiteral("固件合并"));
    QVERIFY(module.pane() != nullptr);
    // Activation reads no file and performs no merge.
    QCOMPARE(rawApi->loadRequests.size(), 0);
    QCOMPARE(rawApi->mergeCalls, 0);
    QCOMPARE(rawApi->compareCalls, 0);

    QWidget parent;
    QWidget *widget = host.panes.at(0).create(&parent);
    QVERIFY(widget != nullptr);
    QVERIFY(dynamic_cast<FwmergePane *>(widget) != nullptr);
    QCOMPARE(widget->parentWidget(), &parent);

    module.deactivate();
    QCOMPARE(host.removedPanes, QStringList{QStringLiteral("fwmerge.main")});
    QVERIFY(module.pane() == nullptr);
    QVERIFY(host.panes.at(0).create(&parent) == nullptr);
    QVERIFY(host.errors.isEmpty());
}

void TestFwmerge::moduleReactivatesAndFactoryIdentity()
{
    auto module = egt::createFwmergeModule();
    QVERIFY(module != nullptr);
    QCOMPARE(module->id(), QStringLiteral("fwmerge"));
    QVERIFY(dynamic_cast<FwmergeModule *>(module.get()) != nullptr);

    FakeHost host;
    module->activate(host);
    QCOMPARE(host.panes.size(), 1);
    module->deactivate();
    QCOMPARE(host.removedPanes, QStringList{QStringLiteral("fwmerge.main")});
    QVERIFY(host.errors.isEmpty());

    module->activate(host);
    QCOMPARE(host.panes.size(), 2);
    QCOMPARE(host.panes.at(1).id, QStringLiteral("fwmerge.main"));
    module->deactivate();
    QVERIFY(host.errors.isEmpty());
}

QTEST_MAIN(TestFwmerge)
#include "tst_fwmerge.moc"
