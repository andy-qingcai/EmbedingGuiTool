#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "tools/tsprof/application/dtos.h"
#include "tools/tsprof/application/facade.h"
#include "tools/tsprof/application/ports.h"
#include "tools/tsprof/application/report.h"
#include "tools/tsprof/application/service.h"
#include "tools/tsprof/domain/decoder.h"
#include "tools/tsprof/domain/models.h"
#include "tools/tsprof/domain/protocol.h"
#include "tools/tsprof/domain/spans.h"
#include "tools/tsprof/domain/stats.h"
#include "tools/tsprof/infrastructure/file_reader.h"
#include "tools/tsprof/module.h"
#include "tools/tsprof/presentation/bridge.h"
#include "tools/tsprof/presentation/pane.h"

#include <QApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMutex>
#include <QMutexLocker>
#include <QPushButton>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>

using namespace egt::tsprof;

namespace {

// ---- synthetic TSTRP v2 fixtures ------------------------------------------------

void appendU32(QByteArray &out, quint32 value)
{
    out.append(char(value & 0xFFu));
    out.append(char((value >> 8) & 0xFFu));
    out.append(char((value >> 16) & 0xFFu));
    out.append(char((value >> 24) & 0xFFu));
}

QByteArray makeHeader(const QVector<Channel> &channels, quint32 tickHz = 1'000'000,
                      quint8 flags = 0, quint32 startTick = 0)
{
    QByteArray out("TSTR", 4);
    out.append(char(kVersion));
    appendU32(out, tickHz);
    out.append(char(flags));
    out.append(char(channels.size()));
    appendU32(out, startTick);
    for (const Channel &channel : channels) {
        const QByteArray name = channel.name.toUtf8();
        out.append(char(channel.id));
        out.append(char(channel.kind));
        out.append(char(name.size()));
        out.append(name);
    }
    return out;
}

QByteArray makeStream(const QVector<Channel> &channels, const QVector<QByteArray> &frames,
                      quint32 tickHz = 1'000'000, quint8 flags = 0, quint32 startTick = 0)
{
    QByteArray out = makeHeader(channels, tickHz, flags, startTick);
    for (const QByteArray &frame : frames) {
        out.append(frame);
    }
    return out;
}

QVector<Channel> sampleChannels()
{
    return {
        Channel{1, kKindSpan, QStringLiteral("work")},
        Channel{0, kKindInstant, QStringLiteral("sys.heartbeat")},
    };
}

/// One session exercising a counter wrap, two valid spans, a nested/unmatched
/// END, an unclosed BEGIN, a DROP/DROPCNT pair and a SEQ gap.
QVector<QByteArray> sampleFrames()
{
    return {
        encodeFrame(RecordType::Begin, 1, 0xFFFFFFF0u),   // t=0 (wrap)
        encodeFrame(RecordType::Instant, 0, 0x00000000u), // t=16
        encodeFrame(RecordType::End, 1, 0x00000010u),     // t=32, span 0..32
        encodeFrame(RecordType::Begin, 1, 0x00000020u),   // t=48
        encodeFrame(RecordType::End, 1, 0x00000050u),     // t=96, span 48..96
        encodeFrame(RecordType::End, 1, 0x00000060u),     // t=112, unmatched
        encodeFrame(RecordType::Begin, 1, 0x00000070u),   // t=128, unclosed
        encodeFrame(RecordType::Drop, 0, 0x00000080u),    // t=144, gap 128..144
        encodeFrame(RecordType::DropCount, 0, 5),
        encodeFrame(RecordType::Seq, 0, 15),              // 7 events + 1 DROP = 8
    };
}

QByteArray sampleStream()
{
    return makeStream(sampleChannels(), sampleFrames(), 1'000'000, 0, 0xFFFFFFF0u);
}

Analysis sampleAnalysis()
{
    DecodeResult decoded = decodeTrace(sampleStream());
    return analyze(std::move(decoded.trace));
}

quint64 countKind(const Analysis &analysis, AnomalyKind kind)
{
    quint64 count = 0;
    for (const Anomaly &anomaly : analysis.anomalies) {
        if (anomaly.kind == kind) {
            ++count;
        }
    }
    return count;
}

TsprofSnapshot snapshotOf(Analysis analysis, const QString &path = QStringLiteral("sample.tstr"))
{
    TsprofSnapshot snapshot;
    snapshot.revision = 1;
    snapshot.sourcePath = path;
    snapshot.report = std::make_shared<const Analysis>(std::move(analysis));
    return snapshot;
}

class FakeApi final : public ITsprofApi {
public:
    bool loadFile(const QString &path, QString *error) override
    {
        Q_UNUSED(error);
        loaded.append(path);
        return loadResult;
    }

    TsprofSnapshot snapshot() const override { return m_snapshot; }
    void subscribe(ITsprofListener *listener) override { listeners.append(listener); }
    void unsubscribe(ITsprofListener *listener) override { listeners.removeAll(listener); }
    void shutdown(double) override {}

    QStringList loaded;
    bool loadResult = true;
    TsprofSnapshot m_snapshot;
    QList<ITsprofListener *> listeners;
};

class CapturingListener final : public ITsprofListener {
public:
    void onSnapshot(const TsprofSnapshot &snapshot) override
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        m_snapshots.append(snapshot);
    }

    bool hasReport() const
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        return !m_snapshots.isEmpty() && static_cast<bool>(m_snapshots.last().report);
    }

    bool hasError() const
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        return !m_snapshots.isEmpty() && m_snapshots.last().error.has_value();
    }

    TsprofSnapshot last() const
    {
        QMutexLocker<QMutex> locker(&m_mutex);
        return m_snapshots.isEmpty() ? TsprofSnapshot{} : m_snapshots.last();
    }

private:
    mutable QMutex m_mutex;
    QVector<TsprofSnapshot> m_snapshots;
};

class FakeHost final : public egt::IToolHost {
public:
    struct Pane {
        QString id;
        QString title;
        egt::PaneSpec spec;
    };

    void addPane(const egt::PaneSpec &pane) override
    {
        panes.append(Pane{pane.id, pane.title, pane});
    }

    void removePane(const QString &id) override { removed.append(id); }
    void setPaneTitle(const QString &, const QString &) override {}
    void reportError(const QString &message) override { errors.append(message); }
    void log(const QString &message) override { logs.append(message); }
    QString workspace() const override { return workspacePath; }
    egt::ServiceRegistry &services() override { return registry; }

    QVector<Pane> panes;
    QStringList removed;
    QStringList errors;
    QStringList logs;
    QString workspacePath;
    egt::ServiceRegistry registry;
};

} // namespace

class TestTsprof : public QObject {
    Q_OBJECT

private slots:
    void headerAndTickWrap();
    void lifoSpanPairing();
    void unmatchedEndAndUnclosedBegin();
    void dropAndSeqAccounting();
    void dropCountWithoutDropIsReported();
    void spanCrossingGapIsExcludedFromStats();
    void reservedTypeReportedAndResynchronized();
    void byteMisalignmentRollsBackToSeqAnchor();
    void reservedFrameAtEndIsSkipped();
    void corruptionWithoutRecoveryPoint();
    void truncatedTailReported();
    void malformedHeaderRejected();
    void recordLimitStopsDecoding();
    void cancellationStopsDecoding();
    void fileReaderEnforcesSizeLimit();
    void percentileAndStats();
    void serviceLoadsFile();
    void serviceReportsMissingFile();
    void bridgeBoundedQueue();
    void paneRendersSummary();
    void paneOpensFileAndPersistsPath();
    void paneExportsCsvAndJson();
    void csvQuotesChannelNames();
    void moduleIdentityAndActivation();
};

void TestTsprof::headerAndTickWrap()
{
    const DecodeResult decoded = decodeTrace(sampleStream());
    QVERIFY(decoded.ok);
    QVERIFY(decoded.error.isEmpty());
    QVERIFY(!decoded.trace.truncated);
    QVERIFY(decoded.trace.decodeError.isEmpty());

    const Trace &trace = decoded.trace;
    QCOMPARE(trace.tickHz, quint32(1'000'000));
    QCOMPARE(trace.startTick, quint32(0xFFFFFFF0u));
    QCOMPARE(int(trace.flags), 0);
    QCOMPARE(int(trace.channels.size()), 2);
    QCOMPARE(int(trace.channelOrder.size()), 2);
    QCOMPARE(int(trace.channelOrder.at(0)), 1); // session-header order, not sorted by id
    QCOMPARE(int(trace.channelOrder.at(1)), 0);
    QCOMPARE(trace.channelName(1), QStringLiteral("work"));
    QCOMPARE(trace.channelName(0), QStringLiteral("sys.heartbeat"));
    QCOMPARE(trace.channelName(9), QStringLiteral("chan9"));
    QCOMPARE(int(trace.channelKind(1)), int(kKindSpan));
    QCOMPARE(int(trace.channelKind(9)), 0);

    QCOMPARE(int(trace.events.size()), 7);
    // The payload wrapped from 0xFFFFFFF0 to 0x00000000: the modular delta is
    // 16 ticks, not a huge negative step.
    QCOMPARE(trace.events.at(0).t, quint64(0));
    QCOMPARE(trace.events.at(1).t, quint64(16));
    QCOMPARE(trace.events.at(2).t, quint64(32));
    QCOMPARE(trace.events.at(3).t, quint64(48));
    QCOMPARE(trace.events.at(4).t, quint64(96));
    QCOMPARE(trace.events.at(5).t, quint64(112));
    QCOMPARE(trace.events.at(6).t, quint64(128));
    QCOMPARE(trace.lastTick, quint64(144)); // the DROP record advances time too
    QCOMPARE(trace.framesRead, quint64(10));

    // Header-only session (no channels, no records) is legal.
    const DecodeResult empty = decodeTrace(makeHeader({}, 1'000'000, 0, 7));
    QVERIFY(empty.ok);
    QCOMPARE(int(empty.trace.events.size()), 0);
    QCOMPARE(empty.trace.startTick, quint32(7));
}

void TestTsprof::lifoSpanPairing()
{
    const QVector<Channel> channels{Channel{1, kKindSpan, QStringLiteral("nested")}};
    const QVector<QByteArray> frames{
        encodeFrame(RecordType::Begin, 1, 10),
        encodeFrame(RecordType::Begin, 1, 20),
        encodeFrame(RecordType::End, 1, 25),
        encodeFrame(RecordType::End, 1, 40),
    };
    const DecodeResult decoded = decodeTrace(makeStream(channels, frames, 1, 0, 0));
    QVERIFY(decoded.ok);
    const Analysis analysis = analyze(decoded.trace);

    QCOMPARE(int(analysis.spans.size()), 2);
    QCOMPARE(analysis.spans.at(0).begin, quint64(20));
    QCOMPARE(analysis.spans.at(0).end, quint64(25));
    QCOMPARE(analysis.spans.at(0).duration(), quint64(5));
    QCOMPARE(analysis.spans.at(1).begin, quint64(10));
    QCOMPARE(analysis.spans.at(1).end, quint64(40));
    QCOMPARE(analysis.spans.at(1).duration(), quint64(30));
    QVERIFY(analysis.anomalies.isEmpty());

    QCOMPARE(int(analysis.spanStats.size()), 1);
    const Stats &stats = analysis.spanStats.first().stats;
    QCOMPARE(stats.count, quint64(2));
    QCOMPARE(stats.total, quint64(35));
    QCOMPARE(stats.min, quint64(5));
    QCOMPARE(stats.max, quint64(30));
    QVERIFY(std::abs(stats.mean - 17.5) < 1e-9);
    QVERIFY(std::abs(stats.p50 - 17.5) < 1e-9);
    QVERIFY(std::abs(stats.p95 - 28.75) < 1e-9);
    QVERIFY(std::abs(stats.p99 - 29.75) < 1e-9);

    QCOMPARE(int(analysis.channels.size()), 1);
    QCOMPARE(analysis.channels.first().begin, quint64(2));
    QCOMPARE(analysis.channels.first().end, quint64(2));
    QCOMPARE(analysis.channels.first().spans, quint64(2));
}

void TestTsprof::unmatchedEndAndUnclosedBegin()
{
    const QVector<Channel> channels{Channel{1, kKindSpan, QStringLiteral("work")}};
    const QVector<QByteArray> frames{
        encodeFrame(RecordType::Begin, 1, 10),
        encodeFrame(RecordType::End, 1, 20),
        encodeFrame(RecordType::End, 1, 30),
        encodeFrame(RecordType::Begin, 1, 40),
    };
    const DecodeResult decoded = decodeTrace(makeStream(channels, frames, 1, 0, 0));
    QVERIFY(decoded.ok);
    const Analysis analysis = analyze(decoded.trace);

    QCOMPARE(int(analysis.spans.size()), 1);
    QCOMPARE(analysis.spans.first().begin, quint64(10));
    QCOMPARE(analysis.spans.first().end, quint64(20));
    QCOMPARE(countKind(analysis, AnomalyKind::EndWithoutBegin), quint64(1));
    QCOMPARE(countKind(analysis, AnomalyKind::UnclosedBegin), quint64(1));
    QCOMPARE(int(analysis.anomalies.size()), 2);
    QCOMPARE(analysis.anomalies.at(0).t, quint64(30));
    QCOMPARE(analysis.anomalies.at(1).t, quint64(40));
    QCOMPARE(analysis.channels.first().anomalies, quint64(2));
    QCOMPARE(analysis.spanStats.first().stats.count, quint64(1));
}

void TestTsprof::dropAndSeqAccounting()
{
    const QVector<Channel> channels{Channel{1, kKindSpan, QStringLiteral("work")}};
    const QVector<QByteArray> frames{
        encodeFrame(RecordType::Instant, 1, 100),
        encodeFrame(RecordType::Drop, 1, 150),
        encodeFrame(RecordType::DropCount, 1, 7),
        encodeFrame(RecordType::End, 1, 160),
        encodeFrame(RecordType::Begin, 1, 170),
        encodeFrame(RecordType::Seq, 1, 10),  // 3 events + 1 DROP = 4 accounted
        encodeFrame(RecordType::Seq, 1, 12),  // within the already-known gap
        encodeFrame(RecordType::Seq, 1, 13),
        encodeFrame(RecordType::Seq, 1, 20),  // gap grows to 20 - 10 = 10
    };
    const DecodeResult decoded = decodeTrace(makeStream(channels, frames, 1, 0, 0));
    QVERIFY(decoded.ok);
    const Trace &trace = decoded.trace;

    QCOMPARE(trace.dropRecords, quint64(1));
    QCOMPARE(trace.droppedTotal, quint64(7));
    QCOMPARE(int(trace.gaps.size()), 1);
    QCOMPARE(trace.gaps.first().start, quint64(100));
    QCOMPARE(trace.gaps.first().end, quint64(150));
    QCOMPARE(trace.gaps.first().dropped, quint64(7));
    // SEQ says the MCU wrote 10, 12, 13 and 20 data records while this decoder
    // saw 4: the cumulative loss is 20 - 4 = 16, not just the last delta.
    QCOMPARE(trace.lostInTransit, quint64(16));
    QCOMPARE(int(trace.seqMarks.size()), 4);
    QCOMPARE(trace.seqMarks.first().accounted, quint64(10));
    QCOMPARE(trace.seqMarks.last().written, quint64(20));
    QCOMPARE(trace.seqMarks.last().accounted, quint64(20));
    QCOMPARE(trace.framesRead, quint64(9));
    QCOMPARE(trace.lastTick, quint64(170));

    const Analysis analysis = analyze(decoded.trace);
    QCOMPARE(countKind(analysis, AnomalyKind::SeqGap), quint64(4));
}

void TestTsprof::dropCountWithoutDropIsReported()
{
    const QVector<Channel> channels{Channel{0, kKindInstant, QStringLiteral("sys")}};
    QVector<QByteArray> frames{encodeFrame(RecordType::DropCount, 0, 3)};
    for (quint32 payload = 10; payload <= 80; payload += 10) {
        frames.append(encodeFrame(RecordType::Instant, 0, payload));
    }
    const DecodeResult decoded = decodeTrace(makeStream(channels, frames, 1, 0, 0));
    QVERIFY(decoded.ok);
    QVERIFY(!decoded.trace.truncated);
    QCOMPARE(decoded.trace.resyncs, quint64(1));
    QCOMPARE(decoded.trace.droppedTotal, quint64(0));
    QCOMPARE(int(decoded.trace.events.size()), 8);
    QCOMPARE(decoded.trace.lastTick, quint64(80));
    const Analysis analysis = analyze(decoded.trace);
    QCOMPARE(countKind(analysis, AnomalyKind::DropCountWithoutGap), quint64(1));
}

void TestTsprof::spanCrossingGapIsExcludedFromStats()
{
    const QVector<Channel> channels{Channel{1, kKindSpan, QStringLiteral("work")}};
    const QVector<QByteArray> frames{
        encodeFrame(RecordType::Begin, 1, 10),
        encodeFrame(RecordType::Drop, 1, 20),
        encodeFrame(RecordType::DropCount, 1, 3),
        encodeFrame(RecordType::End, 1, 30),   // span 10..30 crosses gap 10..20
        encodeFrame(RecordType::Begin, 1, 40),
        encodeFrame(RecordType::End, 1, 50),   // span 40..50 is clean
    };
    const DecodeResult decoded = decodeTrace(makeStream(channels, frames, 1, 0, 0));
    QVERIFY(decoded.ok);
    const Analysis analysis = analyze(decoded.trace);

    QCOMPARE(int(analysis.spans.size()), 2);
    QVERIFY(analysis.spans.at(0).corrupted);
    QVERIFY(!analysis.spans.at(1).corrupted);
    QCOMPARE(analysis.corruptedSpans, quint64(1));
    QCOMPARE(countKind(analysis, AnomalyKind::SpanCrossesGap), quint64(1));
    QCOMPARE(analysis.channels.first().spans, quint64(2));
    QCOMPARE(analysis.channels.first().corruptedSpans, quint64(1));

    QCOMPARE(int(analysis.spanStats.size()), 1);
    const SpanStat &stat = analysis.spanStats.first();
    QCOMPARE(stat.corrupted, quint64(1));
    QCOMPARE(stat.stats.count, quint64(1));
    QCOMPARE(stat.stats.total, quint64(10));
    QCOMPARE(stat.stats.min, quint64(10));
    QCOMPARE(stat.stats.max, quint64(10));
}

void TestTsprof::reservedTypeReportedAndResynchronized()
{
    const QVector<Channel> channels{Channel{0, kKindInstant, QStringLiteral("sys")}};
    QVector<QByteArray> frames{
        encodeFrame(RecordType::Instant, 0, 10),
        encodeFrame(RecordType::Seq, 0, 1),
        encodeFrame(RecordType(6), 0, 0), // reserved type: corruption
    };
    for (quint32 payload = 20; payload <= 90; payload += 10) {
        frames.append(encodeFrame(RecordType::Instant, 0, payload));
    }
    const DecodeResult decoded = decodeTrace(makeStream(channels, frames, 1, 0, 0));
    QVERIFY(decoded.ok);
    const Trace &trace = decoded.trace;

    QCOMPARE(countKind(analyze(trace), AnomalyKind::ReservedType), quint64(1));
    QCOMPARE(countKind(analyze(trace), AnomalyKind::CorruptedSpan), quint64(1));
    QCOMPARE(trace.resyncs, quint64(1));
    QCOMPARE(trace.corruptedBytes, quint64(kFrameBytes));
    QVERIFY(!trace.truncated);
    // The first INSTANT survives the SEQ-anchored rollback; the eight frames
    // after the reserved one are decoded again from the resynchronized offset.
    QCOMPARE(int(trace.events.size()), 9);
    QCOMPARE(trace.events.first().t, quint64(10));
    QCOMPARE(trace.events.last().t, quint64(90));
    QCOMPARE(trace.lostInTransit, quint64(0));
}

void TestTsprof::byteMisalignmentRollsBackToSeqAnchor()
{
    const QVector<Channel> channels{Channel{1, kKindInstant, QStringLiteral("ctrl")}};
    QByteArray data = makeStream(channels,
                                 {
                                     encodeFrame(RecordType::Instant, 1, 1000),
                                     encodeFrame(RecordType::Seq, 0, 1),
                                     encodeFrame(RecordType::Instant, 1, 2000),
                                 },
                                 1, 0, 0);
    data.append(QByteArray(7, char(0xFF))); // non-multiple-of-5 damage
    QVector<QByteArray> tail;
    for (quint32 tick = 3000; tick <= 12000; tick += 1000) {
        tail.append(encodeFrame(RecordType::Instant, 1, tick));
    }
    for (const QByteArray &frame : tail) {
        data.append(frame);
    }

    const DecodeResult decoded = decodeTrace(data);
    QVERIFY(decoded.ok);
    QVERIFY(!decoded.trace.truncated);
    QCOMPARE(decoded.trace.resyncs, quint64(1));
    QCOMPARE(decoded.trace.rolledBackRecords, quint64(1));
    QCOMPARE(decoded.trace.lostInTransit, quint64(1));
    QCOMPARE(int(decoded.trace.events.size()), 11);
    QCOMPARE(decoded.trace.events.first().t, quint64(1000));
    QCOMPARE(decoded.trace.events.at(1).t, quint64(3000));
    QCOMPARE(decoded.trace.lastTick, quint64(12000));
    QCOMPARE(countKind(analyze(decoded.trace), AnomalyKind::CorruptedSpan), quint64(1));
}

void TestTsprof::reservedFrameAtEndIsSkipped()
{
    const QVector<Channel> channels{Channel{0, kKindInstant, QStringLiteral("sys")}};
    const QVector<QByteArray> frames{
        encodeFrame(RecordType::Instant, 0, 10),
        encodeFrame(RecordType(7), 0, 0),
    };
    const DecodeResult decoded = decodeTrace(makeStream(channels, frames, 1, 0, 0));
    QVERIFY(decoded.ok); // a valid session header still yields a report
    QVERIFY(!decoded.trace.truncated);
    QVERIFY(decoded.trace.decodeError.isEmpty());
    QCOMPARE(decoded.trace.resyncs, quint64(1));
    QCOMPARE(decoded.trace.corruptedBytes, quint64(kFrameBytes));
    QCOMPARE(int(decoded.trace.events.size()), 1);
    const Analysis analysis = analyze(decoded.trace);
    QCOMPARE(countKind(analysis, AnomalyKind::ReservedType), quint64(1));
    QCOMPARE(countKind(analysis, AnomalyKind::CorruptedSpan), quint64(1));
}

void TestTsprof::corruptionWithoutRecoveryPoint()
{
    QByteArray data = makeStream({Channel{0, kKindInstant, QStringLiteral("sys")}},
                                 {encodeFrame(RecordType::Instant, 0, 10),
                                  encodeFrame(RecordType(6), 0, 0)},
                                 1, 0, 0);
    data.append(QByteArray(9, char(0xFF))); // a partial tail defeats resync
    const DecodeResult decoded = decodeTrace(data);
    QVERIFY(decoded.ok);
    QVERIFY(decoded.trace.truncated);
    QVERIFY(!decoded.trace.decodeError.isEmpty());
    QCOMPARE(int(decoded.trace.events.size()), 1);
    QCOMPARE(countKind(analyze(decoded.trace), AnomalyKind::ReservedType), quint64(1));
}

void TestTsprof::truncatedTailReported()
{
    QByteArray data = sampleStream();
    data.append("\x01\x02\x03", 3);
    const DecodeResult decoded = decodeTrace(data);
    QVERIFY(decoded.ok);
    QVERIFY(decoded.trace.truncated);
    QVERIFY(!decoded.trace.recordLimitReached);
    QVERIFY(decoded.trace.decodeError.contains(QStringLiteral("截断")));
    QCOMPARE(int(decoded.trace.events.size()), 7); // the truncated tail keeps its records
    const Analysis analysis = analyze(decoded.trace);
    QCOMPARE(countKind(analysis, AnomalyKind::TruncatedTail), quint64(1));
}

void TestTsprof::malformedHeaderRejected()
{
    {
        QByteArray bad = sampleStream();
        bad.replace(0, 4, QByteArray("XXXX", 4));
        const DecodeResult decoded = decodeTrace(bad);
        QVERIFY(!decoded.ok);
        QVERIFY(decoded.error.contains(QStringLiteral("magic")));
        QCOMPARE(int(decoded.trace.events.size()), 0);
    }
    {
        QByteArray bad = sampleStream();
        bad[4] = char(3);
        const DecodeResult decoded = decodeTrace(bad);
        QVERIFY(!decoded.ok);
        QVERIFY(decoded.error.contains(QStringLiteral("版本")));
    }
    {
        const DecodeResult decoded = decodeTrace(makeHeader({}, 0, 0, 0));
        QVERIFY(!decoded.ok);
        QVERIFY(decoded.error.contains(QStringLiteral("tick_hz")));
    }
    {
        const DecodeResult decoded = decodeTrace(QByteArray("TSTR\x02", 5));
        QVERIFY(!decoded.ok);
        QVERIFY(!decoded.error.isEmpty());
    }
    {
        QByteArray bad = makeHeader({Channel{1, kKindSpan, QStringLiteral("work")}});
        bad.chop(2); // the channel name is incomplete
        const DecodeResult decoded = decodeTrace(bad);
        QVERIFY(!decoded.ok);
        QVERIFY(decoded.error.contains(QStringLiteral("通道")));
    }
}

void TestTsprof::recordLimitStopsDecoding()
{
    QVector<QByteArray> frames;
    for (quint32 payload = 1; payload <= 10; ++payload) {
        frames.append(encodeFrame(RecordType::Instant, 0, payload));
    }
    DecodeLimits limits;
    limits.maxRecords = 3;
    const DecodeResult decoded = decodeTrace(
        makeStream({Channel{0, kKindInstant, QStringLiteral("sys")}}, frames, 1, 0, 0), limits);
    QVERIFY(decoded.ok);
    QVERIFY(decoded.trace.recordLimitReached);
    QVERIFY(decoded.trace.truncated);
    QCOMPARE(decoded.trace.framesRead, quint64(3));
    QCOMPARE(int(decoded.trace.events.size()), 3);
    const Analysis analysis = analyze(decoded.trace);
    QCOMPARE(countKind(analysis, AnomalyKind::RecordLimit), quint64(1));
}

void TestTsprof::cancellationStopsDecoding()
{
    QVector<QByteArray> frames;
    for (quint32 payload = 1; payload <= 5000; ++payload) {
        frames.append(encodeFrame(RecordType::Instant, 0, payload));
    }
    DecodeLimits limits;
    limits.cancelled = [] { return true; };
    const DecodeResult decoded = decodeTrace(
        makeStream({Channel{0, kKindInstant, QStringLiteral("sys")}}, frames, 1, 0, 0), limits);
    QVERIFY(decoded.ok);
    QVERIFY(decoded.trace.truncated);
    QVERIFY(decoded.trace.decodeError.contains(QStringLiteral("取消")));
    QCOMPARE(decoded.trace.framesRead, quint64(4095)); // the check runs every 4096 frames
    QCOMPARE(int(decoded.trace.events.size()), 4095);
    QCOMPARE(countKind(analyze(decoded.trace), AnomalyKind::DecodeCancelled), quint64(1));
}

void TestTsprof::fileReaderEnforcesSizeLimit()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("small.tstr"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(QByteArray(10, char(0x5A)));
    file.close();

    TsprofFileReader reader(4);
    bool threw = false;
    try {
        reader.read(path);
    } catch (const FileReadError &exc) {
        threw = true;
        QVERIFY(exc.message().contains(QStringLiteral("上限")));
    }
    QVERIFY(threw);
}

void TestTsprof::percentileAndStats()
{
    const QVector<quint64> sorted{1, 2, 3, 4};
    QVERIFY(std::abs(percentile(sorted, 0.0) - 1.0) < 1e-9);
    QVERIFY(std::abs(percentile(sorted, 0.5) - 2.5) < 1e-9);
    QVERIFY(std::abs(percentile(sorted, 1.0) - 4.0) < 1e-9);

    const Stats empty = describe({});
    QVERIFY(empty.empty());
    QCOMPARE(empty.count, quint64(0));

    const Stats stats = describe({32, 48});
    QCOMPARE(stats.count, quint64(2));
    QCOMPARE(stats.total, quint64(80));
    QCOMPARE(stats.min, quint64(32));
    QCOMPARE(stats.max, quint64(48));
    QVERIFY(std::abs(stats.mean - 40.0) < 1e-9);
    QVERIFY(std::abs(stats.stddev - 8.0) < 1e-9);
    QVERIFY(std::abs(stats.p50 - 40.0) < 1e-9);
    QVERIFY(std::abs(stats.p95 - 47.2) < 1e-9);
    QVERIFY(std::abs(stats.p99 - 47.84) < 1e-9);
}

void TestTsprof::serviceLoadsFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("session.tstr"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(sampleStream()), qint64(sampleStream().size()));
    file.close();

    TsprofService service(std::make_shared<TsprofFileReader>());
    CapturingListener listener;
    service.subscribe(&listener);
    QString error;
    QVERIFY2(service.loadFile(path, &error), qPrintable(error));

    QTRY_VERIFY_WITH_TIMEOUT(listener.hasReport(), 5000);
    const TsprofSnapshot snapshot = listener.last();
    QVERIFY(!snapshot.loading);
    QVERIFY(snapshot.sourcePath.has_value());
    QCOMPARE(*snapshot.sourcePath, path);
    QVERIFY(snapshot.report != nullptr);
    QCOMPARE(int(snapshot.report->trace.events.size()), 7);
    QCOMPARE(snapshot.report->trace.lostInTransit, quint64(7));
    QVERIFY(!snapshot.error.has_value());

    service.shutdown(3.0);
    QString closedError;
    QVERIFY(!service.loadFile(path, &closedError));
    QVERIFY(closedError.contains(QStringLiteral("关闭")));
}

void TestTsprof::serviceReportsMissingFile()
{
    const QString missing =
        QDir::temp().filePath(QStringLiteral("egt-tsprof-missing-%1.tstr").arg(QCoreApplication::applicationPid()));
    QVERIFY(!QFileInfo::exists(missing));

    TsprofService service(std::make_shared<TsprofFileReader>());
    CapturingListener listener;
    service.subscribe(&listener);
    QString error;
    QVERIFY(service.loadFile(missing, &error));
    QTRY_VERIFY_WITH_TIMEOUT(listener.hasError(), 5000);
    QVERIFY(listener.last().error->contains(QStringLiteral("不存在")));
    service.shutdown(3.0);
}

void TestTsprof::bridgeBoundedQueue()
{
    TsprofBridge bridge(nullptr, 2, 100'000);
    QSignalSpy ready(&bridge, &TsprofBridge::snapshotReady);
    QSignalSpy dropped(&bridge, &TsprofBridge::snapshotsDropped);

    for (int revision = 1; revision <= 3; ++revision) {
        TsprofSnapshot snapshot;
        snapshot.revision = quint64(revision);
        bridge.onSnapshot(snapshot);
    }
    QCOMPARE(bridge.pending(), 2);
    QCOMPARE(bridge.droppedCount(), 1);

    QMetaObject::invokeMethod(&bridge, "drain", Qt::DirectConnection);
    QCOMPARE(ready.count(), 2);
    QCOMPARE(dropped.count(), 1);
    QCOMPARE(bridge.pending(), 0);
    const auto first = qvariant_cast<TsprofSnapshot>(ready.at(0).at(0));
    QCOMPARE(first.revision, quint64(2)); // the oldest state was superseded
}

void TestTsprof::paneRendersSummary()
{
    FakeApi api;
    TsprofPane pane(api);
    pane.applySnapshot(snapshotOf(sampleAnalysis()));

    QCOMPARE(int(pane.channelTable()->rowCount()), 2);
    QCOMPARE(pane.channelTable()->item(0, 0)->text(), QStringLiteral("1"));
    QCOMPARE(int(pane.spanTable()->rowCount()), 2);
    QCOMPARE(int(pane.anomalyTable()->rowCount()), 3);
    QCOMPARE(int(pane.statsTable()->rowCount()), 1);
    QCOMPARE(int(pane.gapTable()->rowCount()), 1);
    QVERIFY(pane.sessionLabel()->text().contains(QStringLiteral("TSTRP v2")));
    QVERIFY(pane.accountLabel()->text().contains(QStringLiteral("传输丢失 7")));
    QCOMPARE(pane.statsTable()->item(0, 8)->text(), QStringLiteral("47.20"));
    QVERIFY(pane.exportCsvButton()->isEnabled());
    QVERIFY(pane.exportJsonButton()->isEnabled());
    QVERIFY(pane.errorLabel()->isHidden());
}

void TestTsprof::paneOpensFileAndPersistsPath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString settingsPath = dir.filePath(QStringLiteral("settings.ini"));
    const QString tracePath = dir.filePath(QStringLiteral("picked.tstr"));
    Settings settings(settingsPath);

    FakeApi api;
    bool pickerCalled = false;
    TsprofPane pane(api, &settings,
                    [&](QWidget *) {
                        pickerCalled = true;
                        return tracePath;
                    },
                    TsprofPane::ExportPicker{}, TsprofPane::ExportPicker{}, nullptr);
    pane.openButton()->click();

    QVERIFY(pickerCalled);
    QCOMPARE(api.loaded.size(), 1);
    QCOMPARE(api.loaded.first(), tracePath);
    QCOMPARE(settings.stringValue(QStringLiteral("tsprof/lastPath")), tracePath);
}

void TestTsprof::paneExportsCsvAndJson()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString csvPath = dir.filePath(QStringLiteral("spans.csv"));
    const QString jsonPath = dir.filePath(QStringLiteral("report.json"));

    FakeApi api;
    TsprofPane pane(api);
    pane.applySnapshot(snapshotOf(sampleAnalysis()));

    QString error;
    QVERIFY2(pane.exportCsv(csvPath, &error), qPrintable(error));
    QFile csv(csvPath);
    QVERIFY(csv.open(QIODevice::ReadOnly));
    const QByteArray csvData = csv.readAll();
    QVERIFY(csvData.startsWith("\xEF\xBB\xBF"));
    QVERIFY(csvData.contains("channel,channel_name,begin_tick"));
    QVERIFY(csvData.contains("work"));

    QVERIFY2(pane.exportJson(jsonPath, &error), qPrintable(error));
    QFile json(jsonPath);
    QVERIFY(json.open(QIODevice::ReadOnly));
    const QJsonDocument document = QJsonDocument::fromJson(json.readAll());
    QVERIFY(document.isObject());
    const QJsonObject root = document.object();
    QCOMPARE(root.value(QStringLiteral("protocol")).toString(), QStringLiteral("TSTRP"));
    QCOMPARE(root.value(QStringLiteral("version")).toInt(), 2);
    QCOMPARE(root.value(QStringLiteral("counts")).toObject().value(QStringLiteral("spans")).toInt(), 2);
    QCOMPARE(root.value(QStringLiteral("counts")).toObject().value(QStringLiteral("events")).toInt(), 7);
    QCOMPARE(root.value(QStringLiteral("channels")).toArray().size(), 2);
    QCOMPARE(root.value(QStringLiteral("channels"))
                 .toArray()
                 .at(0)
                 .toObject()
                 .value(QStringLiteral("id"))
                 .toInt(),
             1);
    QCOMPARE(root.value(QStringLiteral("stats")).toArray().size(), 1);
    QCOMPARE(root.value(QStringLiteral("anomalies")).toArray().size(), 3);
    QCOMPARE(root.value(QStringLiteral("gaps")).toArray().size(), 1);
    QCOMPARE(root.value(QStringLiteral("spans")).toArray().size(), 2);
    QCOMPARE(root.value(QStringLiteral("spans_total")).toInt(), 2);
}

void TestTsprof::csvQuotesChannelNames()
{
    Analysis analysis = sampleAnalysis();
    analysis.trace.channels[1].name = QStringLiteral("work,phase \"A\"");
    QVERIFY(spansCsvHeader().startsWith(QStringLiteral("channel,channel_name")));
    const QString row = spanCsvRow(analysis, analysis.spans.first());
    QVERIFY(row.startsWith(QStringLiteral("1,\"work,phase \"\"A\"\"\",0,32,32,")));
    QVERIFY(row.endsWith(QStringLiteral(",ok\n")));
}

void TestTsprof::moduleIdentityAndActivation()
{
    auto module = egt::createTsprofModule();
    QVERIFY(module != nullptr);
    QCOMPARE(module->id(), QStringLiteral("tsprof"));
    QCOMPARE(module->title(), QStringLiteral("时间戳剖析"));
    QCOMPARE(QString::fromUtf8(egt::tsprof::kPaneId), QStringLiteral("tsprof.main"));

    FakeHost host;
    module->activate(host);
    QCOMPARE(int(host.panes.size()), 1);
    QCOMPARE(host.panes.first().id, QStringLiteral("tsprof.main"));
    QCOMPARE(host.panes.first().title, QStringLiteral("时间戳剖析"));
    QWidget *widget = host.panes.first().spec.create(nullptr);
    QVERIFY(widget != nullptr);
    QVERIFY(qobject_cast<TsprofPane *>(widget) != nullptr);

    module->deactivate();
    module->deactivate();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(host.errors.isEmpty());

    // A shut-down service is not restartable; activation builds a fresh one.
    module->activate(host);
    QCOMPARE(int(host.panes.size()), 2);
    QCOMPARE(host.panes.last().id, QStringLiteral("tsprof.main"));
    module->deactivate();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(host.errors.isEmpty());
}

QTEST_MAIN(TestTsprof)
#include "tst_tsprof.moc"
