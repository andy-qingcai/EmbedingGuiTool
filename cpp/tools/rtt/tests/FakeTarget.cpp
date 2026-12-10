#include "tests/FakeTarget.h"

#include "domain/Ring.h"
#include "domain/RttError.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>

#include <algorithm>

namespace egt::rtt::test {

namespace {

QByteArray appendU32(QByteArray &out, quint32 value)
{
    out.append(static_cast<char>(value & 0xFF));
    out.append(static_cast<char>((value >> 8) & 0xFF));
    out.append(static_cast<char>((value >> 16) & 0xFF));
    out.append(static_cast<char>((value >> 24) & 0xFF));
    return out;
}

QByteArray appendPointer(QByteArray &out, quint64 value, int pointerSize)
{
    for (int i = 0; i < pointerSize; ++i) {
        out.append(static_cast<char>((value >> (8 * i)) & 0xFF));
    }
    return out;
}

QByteArray framePacket(const QByteArray &payload)
{
    quint32 sum = 0;
    for (char byte : payload) {
        sum += static_cast<unsigned char>(byte);
    }
    QByteArray out;
    out.append('$');
    out.append(payload);
    out.append('#');
    out.append(QByteArray::number(sum & 0xFF, 16).rightJustified(2, '0'));
    return out;
}

} // namespace

MemoryImage::MemoryImage(quint64 base, int size)
    : m_base(base), m_data(std::max(size, 0), '\0')
{
}

quint64 MemoryImage::base() const
{
    return m_base;
}

int MemoryImage::size() const
{
    return m_data.size();
}

QByteArray MemoryImage::blob() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_data;
}

QByteArray MemoryImage::read(quint64 address, int length) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (length < 0 || address < m_base) {
        throw RttError(RttErrorKind::Memory,
                       QStringLiteral("read of %1 bytes at 0x%2 is outside the image")
                           .arg(length)
                           .arg(QString::number(address, 16)));
    }
    const quint64 offset = address - m_base;
    if (offset >= static_cast<quint64>(m_data.size())) {
        throw RttError(RttErrorKind::Memory,
                       QStringLiteral("address 0x%1 is past the image")
                           .arg(QString::number(address, 16)));
    }
    const int end = std::min<int>(static_cast<int>(offset) + length, m_data.size());
    return m_data.mid(static_cast<int>(offset), end - static_cast<int>(offset));
}

void MemoryImage::write(quint64 address, const QByteArray &data)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (address < m_base) {
        throw RttError(RttErrorKind::Memory,
                       QStringLiteral("address 0x%1 is below the image")
                           .arg(QString::number(address, 16)));
    }
    const quint64 offset = address - m_base;
    if (offset + static_cast<quint64>(data.size()) > static_cast<quint64>(m_data.size())) {
        throw RttError(RttErrorKind::Memory,
                       QStringLiteral("write of %1 bytes at 0x%2 is outside the image")
                           .arg(data.size())
                           .arg(QString::number(address, 16)));
    }
    m_data.replace(static_cast<int>(offset), data.size(), data);
}

quint32 MemoryImage::u32(quint64 address) const
{
    const QByteArray raw = read(address, 4);
    if (raw.size() != 4) {
        throw RttError(RttErrorKind::Memory, QStringLiteral("short read"));
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(raw.constData());
    return static_cast<quint32>(bytes[0]) | (static_cast<quint32>(bytes[1]) << 8)
        | (static_cast<quint32>(bytes[2]) << 16) | (static_cast<quint32>(bytes[3]) << 24);
}

void MemoryImage::setU32(quint64 address, quint32 value)
{
    QByteArray raw;
    appendU32(raw, value);
    write(address, raw);
}

void MemoryImage::fill(quint64 address, const QByteArray &data)
{
    write(address, data);
}

void MemoryImage::truncate(int length)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (length < 0 || length > m_data.size()) {
        throw std::invalid_argument("cannot truncate to that length");
    }
    m_data.truncate(length);
}

QByteArray MemoryImage::readMemory(quint64 address, int length) const
{
    return read(address, length);
}

void MemoryImage::writeMemory(quint64 address, const QByteArray &data)
{
    write(address, data);
}

BuiltImage buildRttImage(const QVector<ChannelSpec> &up,
                         const QVector<ChannelSpec> &down,
                         quint64 base,
                         int pointerSize,
                         BufferLayout layout,
                         int imageSize,
                         int prefix)
{
    QVector<ChannelSpec> specs = up;
    specs.append(down);
    const int descriptor =
        layout == BufferLayout::Simple ? pointerSize + 16 : 2 * pointerSize + 16;
    const int tableSize = ControlBlockHeaderSize + specs.size() * descriptor;
    int dataOffset = prefix + tableSize;
    QVector<quint64> dataAddresses;
    for (const ChannelSpec &spec : specs) {
        dataAddresses.append(base + static_cast<quint64>(dataOffset));
        dataOffset += spec.size;
    }
    const int nameOffset = dataOffset;
    QByteArray names;
    QVector<quint64> nameAddresses;
    for (const ChannelSpec &spec : specs) {
        nameAddresses.append(base + static_cast<quint64>(nameOffset) + names.size());
        names.append(spec.name.toUtf8());
        names.append('\0');
    }
    const int total = nameOffset + names.size() + 64;
    if (imageSize < 0) {
        imageSize = std::max(total, 0x1000);
    }
    if (imageSize < total) {
        throw std::invalid_argument("image is too small for the control block");
    }

    auto image = std::make_unique<MemoryImage>(base, imageSize);
    QByteArray block = rttIdField();
    appendU32(block, static_cast<quint32>(up.size()));
    appendU32(block, static_cast<quint32>(down.size()));
    for (int position = 0; position < specs.size(); ++position) {
        const ChannelSpec &spec = specs.at(position);
        appendPointer(block, nameAddresses.at(position), pointerSize);
        if (layout == BufferLayout::Segger) {
            appendPointer(block, dataAddresses.at(position), pointerSize);
            appendU32(block, static_cast<quint32>(spec.size));
            appendU32(block, spec.wrOff);
            appendU32(block, spec.rdOff);
            appendU32(block, spec.flags);
        } else {
            appendU32(block, static_cast<quint32>(spec.size));
            appendU32(block, spec.flags);
            appendU32(block, spec.wrOff);
            appendU32(block, spec.rdOff);
        }
    }
    image->write(base + static_cast<quint64>(prefix), block);
    image->write(base + static_cast<quint64>(nameOffset), names);

    BuiltImage built;
    built.image = std::move(image);
    built.block = parseControlBlock(built.image->blob().mid(prefix), base + prefix, pointerSize,
                                    layout);
    return built;
}

int targetWriteUp(MemoryImage &image, const RttChannel &channel, const QByteArray &data)
{
    const quint32 wr = image.u32(channel.wrOffAddress) % static_cast<quint32>(channel.size);
    const quint32 rd = image.u32(channel.rdOffAddress) % static_cast<quint32>(channel.size);
    const int take = std::min(static_cast<int>(data.size()), freeBytes(channel.size, wr, rd));
    const int first = std::min(take, channel.size - static_cast<int>(wr));
    image.write(channel.dataAddress + wr, data.left(first));
    if (take > first) {
        image.write(channel.dataAddress, data.mid(first, take - first));
    }
    image.setU32(channel.wrOffAddress,
                 static_cast<quint32>((wr + static_cast<quint32>(take))
                                      % static_cast<quint32>(channel.size)));
    return take;
}

QByteArray targetReadDown(MemoryImage &image, const RttChannel &channel)
{
    const quint32 wr = image.u32(channel.wrOffAddress) % static_cast<quint32>(channel.size);
    const quint32 rd = image.u32(channel.rdOffAddress) % static_cast<quint32>(channel.size);
    const int used = static_cast<int>((wr - rd) % static_cast<quint32>(channel.size));
    if (used == 0) {
        return {};
    }
    const int first = std::min(used, channel.size - static_cast<int>(rd));
    return image.read(channel.dataAddress + rd, first)
        + image.read(channel.dataAddress, used - first);
}

// ---- sessions -------------------------------------------------------------------

FakeSession::FakeSession(MemoryImage *image) : m_image(image)
{
}

QByteArray FakeSession::readMemory(quint64 address, int length)
{
    QString error;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_closed) {
            error = QStringLiteral("fake session is closed");
        }
        if (error.isEmpty()) {
            error = m_readError;
        }
        ++m_reads;
    }
    if (!error.isEmpty()) {
        throw RttError(RttErrorKind::Memory, error);
    }
    return m_image->read(address, length);
}

void FakeSession::writeMemory(quint64 address, const QByteArray &data)
{
    QString error;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_closed) {
            error = QStringLiteral("fake session is closed");
        }
        if (error.isEmpty()) {
            error = m_writeError;
        }
        ++m_writes;
        m_lastWrite = data;
    }
    if (!error.isEmpty()) {
        throw RttError(RttErrorKind::Memory, error);
    }
    m_image->write(address, data);
}

void FakeSession::close()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_closed = true;
}

void FakeSession::failReads(const QString &message)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_readError = message;
}

void FakeSession::failWrites(const QString &message)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_writeError = message;
}

bool FakeSession::closed() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_closed;
}

int FakeSession::readCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_reads;
}

int FakeSession::writeCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_writes;
}

QByteArray FakeSession::lastWrite() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastWrite;
}

FakeSessionFactory::FakeSessionFactory(MemoryImage *image) : m_image(image)
{
}

std::unique_ptr<RttSessionPort> FakeSessionFactory::open(const QString &host, quint16 port)
{
    Q_UNUSED(host);
    Q_UNUSED(port);
    QString error;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_opened;
        error = m_openError;
    }
    if (!error.isEmpty()) {
        throw RttError(RttErrorKind::Connection, error);
    }
    auto session = std::make_unique<FakeSession>(m_image);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_last = session.get();
    }
    return std::unique_ptr<RttSessionPort>(session.release());
}

void FakeSessionFactory::setOpenError(const QString &message)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_openError = message;
}

int FakeSessionFactory::openCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_opened;
}

FakeSession *FakeSessionFactory::lastSession() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_last;
}

// ---- fake GDB server ------------------------------------------------------------

FakeGdbServer::FakeGdbServer(MemoryImage *image, QObject *parent)
    : QObject(parent), m_image(image), m_server(new QTcpServer(this))
{
    connect(m_server, &QTcpServer::newConnection, this, &FakeGdbServer::onNewConnection);
}

FakeGdbServer::~FakeGdbServer()
{
    stop();
}

bool FakeGdbServer::start()
{
    return m_server->listen(QHostAddress::LocalHost, 0);
}

quint16 FakeGdbServer::port() const
{
    return m_server->serverPort();
}

void FakeGdbServer::stop()
{
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket->deleteLater();
        m_socket.clear();
    }
    m_server->close();
}

QVector<QString> FakeGdbServer::requests() const
{
    return m_requests;
}

void FakeGdbServer::onNewConnection()
{
    while (m_server->hasPendingConnections()) {
        QTcpSocket *connection = m_server->nextPendingConnection();
        if (!m_socket.isNull()) {
            m_socket->disconnect(this);
            m_socket->abort();
            m_socket->deleteLater();
        }
        m_socket = connection;
        m_buffer.clear();
        connect(connection, &QTcpSocket::readyRead, this, &FakeGdbServer::onReadyRead);
        connect(connection, &QTcpSocket::disconnected, connection, &QObject::deleteLater);
    }
}

void FakeGdbServer::onReadyRead()
{
    if (m_socket.isNull()) {
        return;
    }
    m_buffer.append(m_socket->readAll());
    for (;;) {
        const int start = m_buffer.indexOf('$');
        if (start < 0) {
            if (m_buffer.size() > 1) {
                m_buffer = m_buffer.right(1);
            }
            break;
        }
        if (start > 0) {
            m_buffer.remove(0, start);
        }
        const int end = m_buffer.indexOf('#', 1);
        if (end < 0 || m_buffer.size() < end + 3) {
            break;
        }
        const QByteArray raw = m_buffer.mid(1, end - 1);
        bool ok = false;
        const int expected = m_buffer.mid(end + 1, 2).toInt(&ok, 16);
        m_buffer.remove(0, end + 3);
        quint32 sum = 0;
        for (char byte : raw) {
            sum += static_cast<unsigned char>(byte);
        }
        if (!ok || static_cast<int>(sum & 0xFF) != expected) {
            m_socket->write("-");
            continue;
        }
        m_socket->write("+");
        m_requests.append(QString::fromLatin1(raw));
        const QByteArray reply = answer(raw);
        if (!reply.isNull()) {
            m_socket->write(framePacket(reply));
        }
    }
}

QByteArray FakeGdbServer::answer(const QByteArray &payload) const
{
    if (payload == "qSupported") {
        return QByteArray("PacketSize=4000;qXfer:features:read-");
    }
    if (payload == "?") {
        return QByteArray("T05thread:1;");
    }
    if (payload.startsWith('m')) {
        const int comma = payload.indexOf(',');
        if (comma < 0) {
            return QByteArray("E14");
        }
        bool okAddress = false;
        bool okLength = false;
        const quint64 address = payload.mid(1, comma - 1).toULongLong(&okAddress, 16);
        const int length = payload.mid(comma + 1).toInt(&okLength, 16);
        if (!okAddress || !okLength) {
            return QByteArray("E14");
        }
        try {
            return m_image->read(address, length).toHex();
        } catch (...) {
            return QByteArray("E14");
        }
    }
    if (payload.startsWith('M')) {
        const int colon = payload.indexOf(':');
        const int comma = payload.indexOf(',');
        if (colon < 0 || comma < 0 || comma > colon) {
            return QByteArray("E01");
        }
        bool okAddress = false;
        bool okLength = false;
        const quint64 address = payload.mid(1, comma - 1).toULongLong(&okAddress, 16);
        const int length = payload.mid(comma + 1, colon - comma - 1).toInt(&okLength, 16);
        const QByteArray data = QByteArray::fromHex(payload.mid(colon + 1));
        if (!okAddress || !okLength || data.size() != length) {
            return QByteArray("E01");
        }
        try {
            m_image->write(address, data);
            return QByteArray("OK");
        } catch (...) {
            return QByteArray("E01");
        }
    }
    return QByteArray();
}

bool waitUntil(const std::function<bool()> &predicate, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (predicate()) {
            return true;
        }
        QThread::msleep(2);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return predicate();
}

} // namespace egt::rtt::test
