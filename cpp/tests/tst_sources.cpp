#include "core/source/FileSourceProvider.h"
#include "core/source/SourceHub.h"
#include "tools/serial/application/SerialSourceProvider.h"

#include <QFile>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <atomic>
#include <thread>

using egt::SourceDelivery;
using egt::SourceHub;
using egt::SourceInfo;
using egt::SourceKind;
using egt::SourceState;
using egt::SourceTimeBase;

namespace {

/// A push provider with no transport: the point of the catalogue is that a
/// consumer cannot tell it apart from a serial port, a socket or an RTT
/// channel.
class FakePushProvider final : public egt::ISourceProvider {
public:
    FakePushProvider(const QString &providerId, SourceKind kind,
                     const QString &nativeId = QStringLiteral("1"),
                     egt::SourceCapability caps = egt::SourceCapability::Read)
        : m_providerId(providerId)
    {
        m_info.id = QStringLiteral("%1:%2").arg(providerId, nativeId);
        m_info.nativeId = nativeId;
        m_info.kind = kind;
        m_info.title = QStringLiteral("%1 source").arg(providerId);
        m_info.timeBase = SourceTimeBase::Monotonic;
        m_info.delivery = SourceDelivery::Push;
        m_info.capabilities = caps;
        m_info.state = SourceState::Open;
    }

    QString providerId() const override { return m_providerId; }
    QList<SourceInfo> sources() const override { return {m_info}; }

    bool subscribe(const QString &sourceId, egt::IRawSourceListener *listener) override
    {
        if (sourceId != m_info.id || listener == nullptr) {
            return false;
        }
        if (!m_listeners.contains(listener)) {
            m_listeners.append(listener);
        }
        return true;
    }

    void unsubscribe(const QString &sourceId, egt::IRawSourceListener *listener) override
    {
        if (sourceId == m_info.id) {
            m_listeners.removeAll(listener);
        }
    }

    const SourceInfo &info() const { return m_info; }
    void setTitle(const QString &title) { m_info.title = title; }
    int listenerCount() const { return static_cast<int>(m_listeners.size()); }

    void publish(const QByteArray &bytes)
    {
        egt::RawChunk chunk;
        chunk.sessionId = m_info.nativeId;
        chunk.sequence = m_sequence++;
        chunk.monotonicNs = static_cast<qint64>(chunk.sequence) * 1000000;
        chunk.bytes = bytes;
        for (egt::IRawSourceListener *listener : m_listeners) {
            listener->onRawChunk(chunk);
        }
    }

private:
    QString m_providerId;
    SourceInfo m_info;
    QList<egt::IRawSourceListener *> m_listeners;
    quint64 m_sequence = 0;
};

struct CountingListener final : public egt::IRawSourceListener {
    void onRawChunk(const egt::RawChunk &chunk) override
    {
        ++chunks;
        bytes.append(chunk.bytes);
        sequences.append(chunk.sequence);
    }

    int chunks = 0;
    QByteArray bytes;
    QList<quint64> sequences;
};

struct BlockingListener final : public egt::IRawSourceListener {
    void onRawChunk(const egt::RawChunk &) override
    {
        chunks.fetch_add(1);
        entered.release();
        release.acquire(); // released by the test once detach is in flight
    }

    QSemaphore entered;
    QSemaphore release;
    std::atomic<int> chunks{0};
};

struct CountingCatalog final : public egt::ISourceCatalogListener {
    void onSourcesChanged() override { ++calls; }
    int calls = 0;
};

struct SelfRemovingCatalog final : public egt::ISourceCatalogListener {
    void onSourcesChanged() override
    {
        ++calls;
        hub->removeCatalogListener(this);
    }

    SourceHub *hub = nullptr;
    int calls = 0;
};

class FakeRawSource final : public egt::IRawSource {
public:
    QList<egt::SourceSessionInfo> sourceSessions() const override { return sessions; }

    QString openSession(const egt::SourceOpenRequest &request, QString *error) override
    {
        Q_UNUSED(error);
        lastEndpoint = request.endpoint;
        lastBaud = request.baudRate;
        lastCapture = request.capture;
        return openResult;
    }

    void closeSession(const QString &) override {}
    qint64 send(const QString &, const QByteArray &, QString *) override { return 0; }
    bool isEndpointBusy(const QString &) const override { return busy; }

    void subscribe(egt::IRawSourceListener *listener) override
    {
        ++subscribeCalls;
        if (!listeners.contains(listener)) {
            listeners.append(listener);
        }
    }

    void unsubscribe(egt::IRawSourceListener *listener) override
    {
        ++unsubscribeCalls;
        listeners.removeAll(listener);
    }

    void shutdown() override {}

    void publish(const QString &sessionId, const QByteArray &bytes)
    {
        egt::RawChunk chunk;
        chunk.sessionId = sessionId;
        chunk.sequence = ++sequence;
        chunk.monotonicNs = static_cast<qint64>(chunk.sequence) * 1000000;
        chunk.bytes = bytes;
        const QList<egt::IRawSourceListener *> copy = listeners;
        for (egt::IRawSourceListener *listener : copy) {
            listener->onRawChunk(chunk);
        }
    }

    QList<egt::SourceSessionInfo> sessions;
    QList<egt::IRawSourceListener *> listeners;
    int subscribeCalls = 0;
    int unsubscribeCalls = 0;
    bool busy = false;
    QString openResult = QStringLiteral("serial-9");
    QString lastEndpoint;
    int lastBaud = 0;
    bool lastCapture = false;

private:
    quint64 sequence = 0;
};

egt::SourceSessionInfo sessionInfo(const QString &id, SourceState state,
                                   const QString &endpoint = QStringLiteral("/dev/tty.TEST"),
                                   int baudRate = 115200, const QString &error = QString())
{
    egt::SourceSessionInfo info;
    info.id = id;
    info.endpoint = endpoint;
    info.baudRate = baudRate;
    info.state = state;
    info.error = error;
    return info;
}

QString writeTempFile(const QString &path, const QByteArray &payload)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return {};
    }
    file.write(payload);
    return path;
}

constexpr qint64 kMaxFileBytes = 64LL * 1024 * 1024;

} // namespace

class TestSources : public QObject {
    Q_OBJECT
private slots:
    void catalogueListsProvidersInRegistrationOrder();
    void duplicateSourceIdsKeepTheFirstProvider();
    void catalogListenersAreNotifiedAndCanLeave();
    void providerRemovalDropsItsSources();
    void pushChunksFanOutAndDetachStops();
    void serialProviderPublishesSessions();
    void serialProviderForwardsChunksPerSession();
    void serialProviderSubscribesOnceAndUnsubscribesWhenEmpty();
    void serialProviderUnsubscribeWaitsForInFlightForwarding();
    void serialProviderOpensSessionsAndReportsBusy();
    void serialProviderWithoutSourceFailsHonestly();
    void fileSourceRefusesMissingDirectoryAndOversized();
    void fileSourceReadsPartiallyAndCanRewind();
    void fileSourceHasExactlyOneReader();
    void fileSourceRemovalAndClear();
    void hubRoutesAttachAndReaderByDelivery();
};

void TestSources::catalogueListsProvidersInRegistrationOrder()
{
    SourceHub hub;
    FakePushProvider serialLike(QStringLiteral("serial"), SourceKind::Serial,
                                QStringLiteral("serial-1"),
                                egt::SourceCapability::Read | egt::SourceCapability::Open);
    FakePushProvider tcpLike(QStringLiteral("tcp"), SourceKind::Tcp);

    hub.addProvider(&serialLike);
    hub.addProvider(&tcpLike);
    hub.addProvider(nullptr);
    hub.addProvider(&tcpLike); // adding the same provider twice is ignored

    const QList<SourceInfo> sources = hub.sources();
    QCOMPARE(sources.size(), 2);
    QCOMPARE(sources[0].id, QStringLiteral("serial:serial-1"));
    QCOMPARE(sources[0].kind, SourceKind::Serial);
    QCOMPARE(sources[1].id, QStringLiteral("tcp:1"));
    QCOMPARE(sources[1].kind, SourceKind::Tcp);
    QVERIFY(hub.source(QStringLiteral("tcp:1")).has_value());
    QVERIFY(!hub.source(QStringLiteral("nope:1")).has_value());
    QVERIFY(!hub.source(QString()).has_value());

    // No provider implements an opener for these kinds; opening must fail
    // honestly instead of pretending a source exists.
    QString error;
    QVERIFY(hub.openSource(SourceKind::Serial, QStringLiteral("/dev/none"), false, &error)
                .isEmpty());
    QVERIFY(!error.isEmpty());
    QVERIFY(error.contains(QStringLiteral("没有可打开")));
    QCOMPARE(hub.openerFor(SourceKind::Serial), nullptr);
    QVERIFY(!hub.isEndpointBusy(QStringLiteral("/dev/none")));
}

void TestSources::duplicateSourceIdsKeepTheFirstProvider()
{
    SourceHub hub;
    FakePushProvider first(QStringLiteral("dup"), SourceKind::Tcp);
    FakePushProvider second(QStringLiteral("dup"), SourceKind::Tcp);
    first.setTitle(QStringLiteral("first"));
    second.setTitle(QStringLiteral("second"));
    hub.addProvider(&first);
    hub.addProvider(&second);

    const QList<SourceInfo> sources = hub.sources();
    QCOMPARE(sources.size(), 1);
    QCOMPARE(sources[0].title, QStringLiteral("first"));

    CountingListener listener;
    QVERIFY(hub.attach(QStringLiteral("dup:1"), &listener));
    QCOMPARE(first.listenerCount(), 1);
    QCOMPARE(second.listenerCount(), 0);

    first.publish(QByteArrayLiteral("a"));
    QCOMPARE(listener.chunks, 1);
    second.publish(QByteArrayLiteral("b"));
    QCOMPARE(listener.chunks, 1);

    hub.detach(QStringLiteral("dup:1"), &listener);
    QCOMPARE(first.listenerCount(), 0);
}

void TestSources::catalogListenersAreNotifiedAndCanLeave()
{
    SourceHub hub;
    CountingCatalog counter;
    hub.addCatalogListener(&counter);
    hub.addCatalogListener(&counter); // duplicate registration is ignored

    FakePushProvider provider(QStringLiteral("a"), SourceKind::Tcp);
    hub.addProvider(&provider);
    QCOMPARE(counter.calls, 1);
    hub.removeProvider(&provider);
    QCOMPARE(counter.calls, 2);
    hub.removeProvider(&provider); // unknown now: no notification
    QCOMPARE(counter.calls, 2);
    hub.addProvider(&provider);
    QCOMPARE(counter.calls, 3);
    hub.addProvider(nullptr);
    QCOMPARE(counter.calls, 3);

    // A listener may remove itself from its own callback: the hub iterates a
    // snapshot, so this is safe and it is not called again afterwards.
    SelfRemovingCatalog self;
    self.hub = &hub;
    hub.addCatalogListener(&self);
    hub.notifySourcesChanged();
    QCOMPARE(self.calls, 1);
    hub.notifySourcesChanged();
    QCOMPARE(self.calls, 1);

    hub.removeCatalogListener(&counter);
    hub.removeCatalogListener(nullptr);
    const int beforeManualNotify = counter.calls;
    hub.notifySourcesChanged();
    QCOMPARE(counter.calls, beforeManualNotify);
    QCOMPARE(self.calls, 1);
}

void TestSources::providerRemovalDropsItsSources()
{
    SourceHub hub;
    FakePushProvider provider(QStringLiteral("tcp"), SourceKind::Tcp);
    hub.addProvider(&provider);
    QCOMPARE(hub.sources().size(), 1);

    hub.removeProvider(&provider);
    QVERIFY(hub.sources().isEmpty());
    QVERIFY(!hub.source(QStringLiteral("tcp:1")).has_value());

    CountingListener listener;
    QVERIFY(!hub.attach(QStringLiteral("tcp:1"), &listener));
    hub.detach(QStringLiteral("tcp:1"), &listener); // harmless after removal
    QVERIFY(hub.reader(QStringLiteral("tcp:1")) == nullptr);

    // Re-adding the provider publishes it again.
    hub.addProvider(&provider);
    QCOMPARE(hub.sources().size(), 1);
    QVERIFY(hub.attach(QStringLiteral("tcp:1"), &listener));
    provider.publish(QByteArrayLiteral("hello"));
    QCOMPARE(listener.chunks, 1);
    QCOMPARE(listener.bytes, QByteArrayLiteral("hello"));
    hub.detach(QStringLiteral("tcp:1"), &listener);
}

void TestSources::pushChunksFanOutAndDetachStops()
{
    SourceHub hub;
    FakePushProvider provider(QStringLiteral("tcp"), SourceKind::Tcp);
    hub.addProvider(&provider);

    CountingListener first;
    CountingListener second;
    QVERIFY(hub.attach(QStringLiteral("tcp:1"), &first));
    QVERIFY(hub.attach(QStringLiteral("tcp:1"), &second));
    QCOMPARE(provider.listenerCount(), 2);

    provider.publish(QByteArrayLiteral("ab"));
    provider.publish(QByteArrayLiteral("cd"));
    QCOMPARE(first.chunks, 2);
    QCOMPARE(second.chunks, 2);
    QCOMPARE(first.bytes, QByteArrayLiteral("abcd"));
    QCOMPARE(second.bytes, QByteArrayLiteral("abcd"));
    QCOMPARE(first.sequences, QList<quint64>({0, 1}));

    hub.detach(QStringLiteral("tcp:1"), &first);
    QCOMPARE(provider.listenerCount(), 1);
    provider.publish(QByteArrayLiteral("ef"));
    QCOMPARE(first.chunks, 2);
    QCOMPARE(second.chunks, 3);

    // Null listener and unknown ids are rejected / ignored, never crash.
    QVERIFY(!hub.attach(QStringLiteral("tcp:1"), nullptr));
    hub.detach(QStringLiteral("tcp:1"), nullptr);
    hub.detach(QStringLiteral("nope:1"), &second);
    QVERIFY(!hub.attach(QStringLiteral("nope:1"), &second));
}

void TestSources::serialProviderPublishesSessions()
{
    FakeRawSource source;
    source.sessions = {sessionInfo(QStringLiteral("serial-1"), SourceState::Open,
                                   QStringLiteral("/dev/tty.USB0"), 115200),
                       sessionInfo(QStringLiteral("serial-2"), SourceState::Closed,
                                   QStringLiteral("/dev/tty.CLOSED")),
                       sessionInfo(QStringLiteral("serial-3"), SourceState::Error,
                                   QStringLiteral("sim://sensor"), 9600,
                                   QStringLiteral("端口错误"))};
    egt::serial::SerialSourceProvider provider(&source);

    const QList<SourceInfo> sources = provider.sources();
    QCOMPARE(sources.size(), 2);
    QCOMPARE(sources[0].id, QStringLiteral("serial:serial-1"));
    QCOMPARE(sources[0].nativeId, QStringLiteral("serial-1"));
    QCOMPARE(sources[0].kind, SourceKind::Serial);
    QCOMPARE(sources[0].delivery, SourceDelivery::Push);
    QCOMPARE(sources[0].timeBase, SourceTimeBase::Monotonic);
    QCOMPARE(sources[0].state, SourceState::Open);
    QVERIFY(sources[0].canRead());
    QVERIFY(egt::hasCapability(sources[0].capabilities, egt::SourceCapability::Open));
    QCOMPARE(sources[0].title, QStringLiteral("/dev/tty.USB0"));
    QCOMPARE(sources[0].detail, QStringLiteral("/dev/tty.USB0 @ 115200"));
    QCOMPARE(sources[1].id, QStringLiteral("serial:serial-3"));
    QCOMPARE(sources[1].state, SourceState::Error);
    QCOMPARE(sources[1].detail, QStringLiteral("端口错误"));

    QCOMPARE(provider.providerId(), QStringLiteral("serial"));
    QCOMPARE(provider.idFor(QStringLiteral("x")), QStringLiteral("serial:x"));
    QCOMPARE(provider.idFor(QStringLiteral("serial:x")), QStringLiteral("serial:x"));
    QCOMPARE(provider.nativeFor(QStringLiteral("serial:x")), QStringLiteral("x"));
    QCOMPARE(provider.nativeFor(QStringLiteral("x")), QStringLiteral("x"));
    QVERIFY(provider.kinds().contains(SourceKind::Serial));
}

void TestSources::serialProviderForwardsChunksPerSession()
{
    FakeRawSource source;
    source.sessions = {sessionInfo(QStringLiteral("a"), SourceState::Open),
                       sessionInfo(QStringLiteral("b"), SourceState::Open),
                       sessionInfo(QStringLiteral("closed"), SourceState::Closed)};
    egt::serial::SerialSourceProvider provider(&source);

    CountingListener a;
    CountingListener b;
    QVERIFY(provider.subscribe(QStringLiteral("serial:a"), &a));
    QVERIFY(provider.subscribe(QStringLiteral("serial:a"), &a)); // deduplicated
    QVERIFY(provider.subscribe(QStringLiteral("serial:b"), &b));
    QVERIFY(!provider.subscribe(QStringLiteral("serial:missing"), &a));
    QVERIFY(!provider.subscribe(QStringLiteral("serial:closed"), &a));
    QVERIFY(!provider.subscribe(QStringLiteral("serial:a"), nullptr));

    source.publish(QStringLiteral("a"), QByteArrayLiteral("hello"));
    QCOMPARE(a.chunks, 1);
    QCOMPARE(b.chunks, 0);
    QCOMPARE(a.bytes, QByteArrayLiteral("hello"));

    source.publish(QStringLiteral("unknown"), QByteArrayLiteral("ignored"));
    QCOMPARE(a.chunks, 1);
    QCOMPARE(b.chunks, 0);

    provider.unsubscribe(QStringLiteral("serial:a"), &a);
    source.publish(QStringLiteral("a"), QByteArrayLiteral("after"));
    QCOMPARE(a.chunks, 1);
    QCOMPARE(b.chunks, 0);

    provider.unsubscribe(QStringLiteral("serial:a"), &a); // idempotent
    provider.unsubscribe(QStringLiteral("serial:missing"), &b);
    provider.unsubscribe(QStringLiteral("serial:b"), nullptr);

    // The catalogue routes attach/detach to the provider.
    SourceHub hub;
    hub.addProvider(&provider);
    CountingListener throughHub;
    QVERIFY(hub.attach(QStringLiteral("serial:b"), &throughHub));
    source.publish(QStringLiteral("b"), QByteArrayLiteral("via hub"));
    QCOMPARE(throughHub.bytes, QByteArrayLiteral("via hub"));
    hub.detach(QStringLiteral("serial:b"), &throughHub);
    source.publish(QStringLiteral("b"), QByteArrayLiteral("detached"));
    QCOMPARE(throughHub.bytes, QByteArrayLiteral("via hub"));
    hub.detach(QStringLiteral("serial:b"), &b);
}

void TestSources::serialProviderSubscribesOnceAndUnsubscribesWhenEmpty()
{
    FakeRawSource source;
    source.sessions = {sessionInfo(QStringLiteral("a"), SourceState::Open)};
    egt::serial::SerialSourceProvider provider(&source);

    CountingListener a;
    CountingListener b;
    QVERIFY(provider.subscribe(QStringLiteral("serial:a"), &a));
    QCOMPARE(source.subscribeCalls, 1);
    QVERIFY(provider.subscribe(QStringLiteral("serial:a"), &b));
    QCOMPARE(source.subscribeCalls, 1);

    provider.unsubscribe(QStringLiteral("serial:a"), &a);
    QCOMPARE(source.unsubscribeCalls, 0); // b is still attached
    QVERIFY(provider.subscribe(QStringLiteral("serial:a"), &a));
    QCOMPARE(source.subscribeCalls, 1);
    provider.unsubscribe(QStringLiteral("serial:a"), &b);
    QCOMPARE(source.unsubscribeCalls, 0);
    provider.unsubscribe(QStringLiteral("serial:a"), &a);
    QCOMPARE(source.unsubscribeCalls, 1);
    QVERIFY(source.listeners.isEmpty());

    // Destroying a provider that still has a listener leaves the source.
    FakeRawSource scopedSource;
    scopedSource.sessions = {sessionInfo(QStringLiteral("a"), SourceState::Open)};
    {
        egt::serial::SerialSourceProvider scoped(&scopedSource);
        QVERIFY(scoped.subscribe(QStringLiteral("serial:a"), &a));
        QCOMPARE(scopedSource.subscribeCalls, 1);
    }
    QCOMPARE(scopedSource.unsubscribeCalls, 1);
    QVERIFY(scopedSource.listeners.isEmpty());
}

void TestSources::serialProviderUnsubscribeWaitsForInFlightForwarding()
{
    FakeRawSource source;
    source.sessions = {sessionInfo(QStringLiteral("a"), SourceState::Open)};
    egt::serial::SerialSourceProvider provider(&source);

    BlockingListener listener;
    QVERIFY(provider.subscribe(QStringLiteral("serial:a"), &listener));

    std::thread publisher([&source]() { source.publish(QStringLiteral("a"), QByteArrayLiteral("x")); });
    const bool entered = listener.entered.tryAcquire(1, 3000);

    std::atomic<bool> detachStarted{false};
    std::atomic<bool> detachDone{false};
    std::thread detacher([&provider, &listener, &detachStarted, &detachDone]() {
        detachStarted.store(true);
        provider.unsubscribe(QStringLiteral("serial:a"), &listener);
        detachDone.store(true);
    });
    while (!detachStarted.load()) {
        std::this_thread::yield();
    }

    // The callback is blocked inside the provider's fan-out, so unsubscribe
    // must not have returned yet.
    bool stayedBlocked = true;
    for (int i = 0; i < 40 && !detachDone.load(); ++i) {
        QThread::msleep(5);
    }
    if (detachDone.load()) {
        stayedBlocked = false;
    }

    listener.release.release();
    detacher.join();
    publisher.join();

    QVERIFY(entered);
    QVERIFY(stayedBlocked);
    QVERIFY(detachDone.load());
    QCOMPARE(listener.chunks.load(), 1);
    QCOMPARE(source.unsubscribeCalls, 1);
    QVERIFY(source.listeners.isEmpty());

    // Once unsubscribe returned, nothing is delivered any more.
    source.publish(QStringLiteral("a"), QByteArrayLiteral("after"));
    QCOMPARE(listener.chunks.load(), 1);
}

void TestSources::serialProviderOpensSessionsAndReportsBusy()
{
    FakeRawSource source;
    egt::serial::SerialSourceProvider provider(&source);

    QString error;
    QCOMPARE(provider.openSource(SourceKind::Serial, QStringLiteral("sim://sensor"), true,
                                 &error),
             QStringLiteral("serial:serial-9"));
    QVERIFY(error.isEmpty());
    QCOMPARE(source.lastEndpoint, QStringLiteral("sim://sensor"));
    QCOMPARE(source.lastBaud, 115200);
    QVERIFY(source.lastCapture);

    error.clear();
    QVERIFY(provider.openSource(SourceKind::Tcp, QStringLiteral("example:1"), false, &error)
                .isEmpty());
    QVERIFY(error.contains(QStringLiteral("串口工具")));

    QVERIFY(!provider.isEndpointBusy(QStringLiteral("sim://sensor")));
    source.busy = true;
    QVERIFY(provider.isEndpointBusy(QStringLiteral("sim://sensor")));

    SourceHub hub;
    hub.addProvider(&provider);
    QVERIFY(hub.openerFor(SourceKind::Serial) == &provider);
    QCOMPARE(hub.openerFor(SourceKind::File), nullptr);
    QVERIFY(hub.isEndpointBusy(QStringLiteral("sim://sensor")));

    source.openResult = QStringLiteral("serial-10");
    error.clear();
    QCOMPARE(hub.openSource(SourceKind::Serial, QStringLiteral("sim://echo"), false, &error),
             QStringLiteral("serial:serial-10"));
    QVERIFY(error.isEmpty());

    error.clear();
    QVERIFY(hub.openSource(SourceKind::File, QStringLiteral("data.log"), false, &error)
                .isEmpty());
    QVERIFY(error.contains(QStringLiteral("没有可打开")));
}

void TestSources::serialProviderWithoutSourceFailsHonestly()
{
    egt::serial::SerialSourceProvider provider(nullptr);
    QVERIFY(provider.sources().isEmpty());

    CountingListener listener;
    QVERIFY(!provider.subscribe(QStringLiteral("serial:x"), &listener));
    provider.unsubscribe(QStringLiteral("serial:x"), &listener); // harmless

    QString error;
    QVERIFY(provider.openSource(SourceKind::Serial, QStringLiteral("x"), false, &error)
                .isEmpty());
    QVERIFY(error.contains(QStringLiteral("串口服务不可用")));
    QVERIFY(!provider.isEndpointBusy(QStringLiteral("x")));
}

void TestSources::fileSourceRefusesMissingDirectoryAndOversized()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    SourceHub hub;
    egt::FileSourceProvider files(&hub);
    hub.addProvider(&files);

    QString error;
    QVERIFY(files.addFile(dir.filePath(QStringLiteral("missing.log")), &error).isEmpty());
    QVERIFY(!error.isEmpty());

    error.clear();
    QVERIFY(files.addFile(dir.path(), &error).isEmpty()); // a directory is not a file
    QVERIFY(!error.isEmpty());

    const QString oversized = dir.filePath(QStringLiteral("big.bin"));
    {
        QFile file(oversized);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.resize(kMaxFileBytes + 1));
    }
    error.clear();
    QVERIFY(files.addFile(oversized, &error).isEmpty());
    QVERIFY(error.contains(QStringLiteral("64 MiB")));

    QVERIFY(files.sources().isEmpty());
    QVERIFY(hub.sources().isEmpty());
}

void TestSources::fileSourceReadsPartiallyAndCanRewind()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QByteArray payload;
    for (int i = 0; i < 900; ++i) {
        payload.append(QStringLiteral("line %1: 0123456789\n").arg(i).toUtf8());
    }
    const QString path = dir.filePath(QStringLiteral("samples.log"));
    QVERIFY(!writeTempFile(path, payload).isEmpty());

    SourceHub hub;
    egt::FileSourceProvider files(&hub);
    hub.addProvider(&files);

    QString error;
    const QString id = files.addFile(path, &error);
    QVERIFY2(!id.isEmpty(), qPrintable(error));

    const auto info = hub.source(id);
    QVERIFY(info.has_value());
    QCOMPARE(info->kind, SourceKind::File);
    QCOMPARE(info->delivery, SourceDelivery::Pull);
    QCOMPARE(info->timeBase, SourceTimeBase::SyntheticIndex);
    QVERIFY(info->canRead());
    QVERIFY(info->isOpen());
    QVERIFY(!info->detail.isEmpty());
    QCOMPARE(info->nativeId, id);

    egt::ISourceReader *reader = hub.reader(id);
    QVERIFY(reader != nullptr);

    QByteArray actual;
    bool eof = false;
    int reads = 0;
    int firstReadSize = 0;
    while (!eof) {
        const QByteArray part = reader->read(id, 1000, &eof, &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        if (reads == 0) {
            firstReadSize = static_cast<int>(part.size());
        }
        actual.append(part);
        ++reads;
        QVERIFY(reads < 1000);
    }
    QCOMPARE(firstReadSize, 1000); // partial reads are normal, not an error
    QCOMPARE(actual, payload);

    // EOF is sticky until release.
    QVERIFY(reader->read(id, 16, &eof, &error).isEmpty());
    QVERIFY(eof);
    QVERIFY(error.isEmpty());

    reader->release(id);
    eof = false;
    QCOMPARE(reader->read(id, 16, &eof, &error), payload.left(16));
    QVERIFY(!eof);

    // A non-positive budget is clamped to one byte instead of looping.
    reader->release(id);
    QCOMPARE(reader->read(id, 0, &eof, &error).size(), 1);
    reader->release(id);

    error.clear();
    bool unknownEof = false;
    QVERIFY(files.read(QStringLiteral("file:999"), 16, &unknownEof, &error).isEmpty());
    QVERIFY(!error.isEmpty());
    QVERIFY(hub.reader(QStringLiteral("file:999")) == nullptr);

    // An empty file is a valid, immediately exhausted source.
    const QString emptyPath = dir.filePath(QStringLiteral("empty.log"));
    {
        QFile file(emptyPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
    }
    error.clear();
    const QString emptyId = files.addFile(emptyPath, &error);
    QVERIFY2(!emptyId.isEmpty(), qPrintable(error));
    bool emptyEof = false;
    QVERIFY(files.read(emptyId, 16, &emptyEof, &error).isEmpty());
    QVERIFY(emptyEof);
    QVERIFY(error.isEmpty());
}

void TestSources::fileSourceHasExactlyOneReader()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("one.log"));
    QVERIFY(!writeTempFile(path, QByteArrayLiteral("0123456789")).isEmpty());

    egt::FileSourceProvider files;
    QString error;
    const QString id = files.addFile(path, &error);
    QVERIFY2(!id.isEmpty(), qPrintable(error));

    bool eof = false;
    QCOMPARE(files.read(id, 1, &eof, &error), QByteArrayLiteral("0"));
    QVERIFY(error.isEmpty());

    // A second thread must not interleave the file position.
    QByteArray other;
    QString otherError;
    bool otherEof = false;
    std::thread stranger([&files, id, &other, &otherEof, &otherError]() {
        other = files.read(id, 1, &otherEof, &otherError);
    });
    stranger.join();
    QVERIFY(other.isEmpty());
    QVERIFY(!otherError.isEmpty());

    // release() from a thread that does not own the source is ignored.
    std::thread strangerRelease([&files, id]() { files.release(id); });
    strangerRelease.join();
    QCOMPARE(files.read(id, 1, &eof, &error), QByteArrayLiteral("1"));

    files.release(id);

    // After release another reader may claim it from the beginning.
    QByteArray replacement;
    QString replacementError;
    bool replacementEof = false;
    std::thread owner([&files, id, &replacement, &replacementEof, &replacementError]() {
        replacement = files.read(id, 2, &replacementEof, &replacementError);
        files.release(id);
    });
    owner.join();
    QCOMPARE(replacement, QByteArrayLiteral("01"));
    QVERIFY(replacementError.isEmpty());

    // And the first thread can read again after the other one released.
    eof = false;
    QCOMPARE(files.read(id, 1, &eof, &error), QByteArrayLiteral("0"));
    files.release(id);
}

void TestSources::fileSourceRemovalAndClear()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString pathA = dir.filePath(QStringLiteral("a.log"));
    const QString pathB = dir.filePath(QStringLiteral("b.log"));
    QVERIFY(!writeTempFile(pathA, QByteArrayLiteral("aaa")).isEmpty());
    QVERIFY(!writeTempFile(pathB, QByteArrayLiteral("bbb")).isEmpty());

    SourceHub hub;
    egt::FileSourceProvider files(&hub);
    hub.addProvider(&files);
    CountingCatalog catalog;
    hub.addCatalogListener(&catalog);

    QString error;
    const QString idA = files.addFile(pathA, &error);
    const QString idB = files.addFile(pathB, &error);
    QVERIFY(!idA.isEmpty());
    QVERIFY(!idB.isEmpty());
    QCOMPARE(hub.sources().size(), 2);
    const int afterAdds = catalog.calls;
    QVERIFY(afterAdds >= 2);

    files.removeFile(idA);
    QCOMPARE(hub.sources().size(), 1);
    QVERIFY(!hub.source(idA).has_value());
    QVERIFY(hub.reader(idA) == nullptr);
    QVERIFY(catalog.calls > afterAdds);

    bool eof = false;
    QVERIFY(files.read(idA, 4, &eof, &error).isEmpty());
    QVERIFY(!error.isEmpty());
    files.removeFile(QStringLiteral("file:999")); // idempotent

    files.clear();
    QVERIFY(hub.sources().isEmpty());
    QVERIFY(!hub.source(idB).has_value());
    files.removeFile(idB); // harmless after clear

    error.clear();
    const QString idC = files.addFile(pathB, &error);
    QVERIFY2(!idC.isEmpty(), qPrintable(error));
    QCOMPARE(hub.sources().size(), 1);
    QVERIFY(idC != idB); // ids are not reused
    hub.removeCatalogListener(&catalog);
}

void TestSources::hubRoutesAttachAndReaderByDelivery()
{
    SourceHub hub;
    FakePushProvider push(QStringLiteral("fake"), SourceKind::Synthetic);
    egt::FileSourceProvider files(&hub);
    hub.addProvider(&push);
    hub.addProvider(&files);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("pull.log"));
    QVERIFY(!writeTempFile(path, QByteArrayLiteral("row\n")).isEmpty());
    QString error;
    const QString fileId = files.addFile(path, &error);
    QVERIFY(!fileId.isEmpty());

    // A pull source has no push side, and a push source has no reader.
    QVERIFY(hub.reader(push.info().id) == nullptr);
    QVERIFY(hub.reader(fileId) != nullptr);
    CountingListener listener;
    QVERIFY(!hub.attach(fileId, &listener));
    QVERIFY(!files.subscribe(fileId, &listener));

    QVERIFY(hub.attach(push.info().id, &listener));
    push.publish(QByteArrayLiteral("data"));
    QCOMPARE(listener.bytes, QByteArrayLiteral("data"));
    hub.detach(push.info().id, &listener);
    push.publish(QByteArrayLiteral("more"));
    QCOMPARE(listener.bytes, QByteArrayLiteral("data"));
}

QTEST_GUILESS_MAIN(TestSources)
#include "tst_sources.moc"
