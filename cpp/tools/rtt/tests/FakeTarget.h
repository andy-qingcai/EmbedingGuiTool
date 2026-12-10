#pragma once

#include "application/RttPorts.h"
#include "domain/Layout.h"
#include "domain/MemoryPorts.h"

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>
#include <mutex>

class QTcpServer;
class QTcpSocket;

namespace egt::rtt::test {

/// A byte array at an absolute base address. The fake GDB server and the
/// application tests share it; every access is guarded by one mutex.
class MemoryImage : public MemoryReader, public MemoryWriter {
public:
    MemoryImage(quint64 base, int size);

    quint64 base() const;
    int size() const;
    QByteArray blob() const;
    QByteArray read(quint64 address, int length) const;
    void write(quint64 address, const QByteArray &data);
    quint32 u32(quint64 address) const;
    void setU32(quint64 address, quint32 value);
    void fill(quint64 address, const QByteArray &data);
    void truncate(int length);

    QByteArray readMemory(quint64 address, int length) const override;
    void writeMemory(quint64 address, const QByteArray &data) override;

private:
    quint64 m_base;
    QByteArray m_data;
    mutable std::mutex m_mutex;
};

/// How one channel is laid out in the synthetic image.
struct ChannelSpec {
    QString name;
    int size = 0;
    quint32 flags = 0;
    quint32 wrOff = 0;
    quint32 rdOff = 0;
};

struct BuiltImage {
    std::unique_ptr<MemoryImage> image;
    RttControlBlock block;
};

/// Build a control block exactly as the parser reads it: signature, counters,
/// descriptors, ring data (simple layout) and names.
BuiltImage buildRttImage(const QVector<ChannelSpec> &up,
                         const QVector<ChannelSpec> &down,
                         quint64 base = 0x20000000,
                         int pointerSize = 4,
                         BufferLayout layout = BufferLayout::Simple,
                         int imageSize = -1,
                         int prefix = 0);

/// Put data into an up buffer and advance WrOff, as the target would.
int targetWriteUp(MemoryImage &image, const RttChannel &channel, const QByteArray &data);

/// Read a down buffer's contents without consuming them.
QByteArray targetReadDown(MemoryImage &image, const RttChannel &channel);

/// ``RttSessionPort`` over a MemoryImage, with failure knobs.
class FakeSession : public RttSessionPort {
public:
    explicit FakeSession(MemoryImage *image);

    QByteArray readMemory(quint64 address, int length) override;
    void writeMemory(quint64 address, const QByteArray &data) override;
    void close() override;

    void failReads(const QString &message);
    void failWrites(const QString &message);
    bool closed() const;

    int readCount() const;
    int writeCount() const;
    QByteArray lastWrite() const;

private:
    MemoryImage *m_image;
    mutable std::mutex m_mutex;
    QString m_readError;
    QString m_writeError;
    bool m_closed = false;
    int m_reads = 0;
    int m_writes = 0;
    QByteArray m_lastWrite;
};

/// Hands out FakeSession objects over one shared synthetic target.
class FakeSessionFactory : public RttSessionFactory {
public:
    explicit FakeSessionFactory(MemoryImage *image);

    std::unique_ptr<RttSessionPort> open(const QString &host, quint16 port) override;

    void setOpenError(const QString &message);
    int openCount() const;
    FakeSession *lastSession() const;

private:
    MemoryImage *m_image;
    mutable std::mutex m_mutex;
    QString m_openError;
    int m_opened = 0;
    FakeSession *m_last = nullptr;
};

/// A tiny loopback GDB Server over a synthetic image (no probe, no hardware).
/// It lives on the test thread; ``QCoreApplication::processEvents`` in the
/// wait helper drives its socket. Packet parsing is independent of the
/// production codec so an encoding bug cannot cancel itself out.
class FakeGdbServer : public QObject {
    Q_OBJECT
public:
    explicit FakeGdbServer(MemoryImage *image, QObject *parent = nullptr);
    ~FakeGdbServer() override;

    bool start();
    quint16 port() const;
    void stop();
    QVector<QString> requests() const;

private slots:
    void onNewConnection();
    void onReadyRead();

private:
    QByteArray answer(const QByteArray &payload) const;

    MemoryImage *m_image;
    QTcpServer *m_server;
    QPointer<QTcpSocket> m_socket;
    QByteArray m_buffer;
    QVector<QString> m_requests;
};

/// Poll ``predicate``, pumping the Qt event loop; false after ``timeoutMs``.
bool waitUntil(const std::function<bool()> &predicate, int timeoutMs = 3000);

} // namespace egt::rtt::test
