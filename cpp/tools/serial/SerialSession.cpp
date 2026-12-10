#include "tools/serial/SerialSession.h"

#include "core/RingBuffer.h"
#include "tools/serial/SerialWorker.h"

#include <QMetaObject>

SerialSession::SerialSession(QObject *parent)
    : QObject(parent), m_ring(new RingBuffer(4 * 1024 * 1024))
{
    m_thread.setObjectName(QStringLiteral("serial-worker"));
    m_worker = new SerialWorker(m_ring);
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_worker, &SerialWorker::opened, this, [this](bool ok, const QString &message) {
        m_open = ok;
        emit opened(ok, message);
    });
    connect(m_worker, &SerialWorker::closed, this, [this]() {
        m_open = false;
        emit closed();
    });
    connect(m_worker, &SerialWorker::failure, this, &SerialSession::failure);
    connect(m_worker, &SerialWorker::stats, this, &SerialSession::stats);
    m_thread.start();
}

SerialSession::~SerialSession()
{
    if (m_thread.isRunning()) {
        QMetaObject::invokeMethod(m_worker, "stop", Qt::BlockingQueuedConnection);
        m_thread.quit();
        m_thread.wait(3000);
    }
    delete m_ring;
}

void SerialSession::open(const QString &portName, int baudRate, bool capture, const QString &workspace)
{
    QMetaObject::invokeMethod(
        m_worker, [worker = m_worker, portName, baudRate, capture, workspace]() {
            worker->start(portName, baudRate, capture, workspace);
        },
        Qt::QueuedConnection);
}

void SerialSession::close()
{
    QMetaObject::invokeMethod(m_worker, "stop", Qt::QueuedConnection);
}

void SerialSession::write(const QByteArray &data)
{
    QMetaObject::invokeMethod(
        m_worker, [worker = m_worker, data]() { worker->write(data); }, Qt::QueuedConnection);
}

QByteArray SerialSession::read(qsizetype maxBytes)
{
    return m_ring != nullptr ? m_ring->read(maxBytes) : QByteArray();
}

qsizetype SerialSession::buffered() const
{
    return m_ring != nullptr ? m_ring->size() : 0;
}

quint64 SerialSession::droppedBytes() const
{
    return m_ring != nullptr ? m_ring->droppedBytes() : 0;
}

bool SerialSession::isOpen() const
{
    return m_open;
}
