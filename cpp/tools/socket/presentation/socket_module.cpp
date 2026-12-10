#include "tools/socket/presentation/socket_module.h"

#include "tools/socket/presentation/bridge.h"
#include "tools/socket/presentation/socket_pane.h"

#include <QObject>
#include <QPointer>

#include <algorithm>
#include <stdexcept>

namespace egt::socket {
namespace {

const QString kPaneId = QStringLiteral("socket.main");
const QString kPaneTitle = QStringLiteral("网络调试");

QString exceptionText(const std::exception &error)
{
    return QString::fromUtf8(error.what());
}

} // namespace

struct SocketToolModule::Connection {
    QString paneId;
    std::unique_ptr<NetApi> api;
    SocketBridge *bridge = nullptr;
    QPointer<SocketPane> pane;
    Unsubscribe unsubscribe;
};

SocketToolModule::SocketToolModule(ApiFactory apiFactory) : m_apiFactory(std::move(apiFactory))
{
}

SocketToolModule::~SocketToolModule()
{
    deactivate();
}

QString SocketToolModule::id() const
{
    return QStringLiteral("socket");
}

QString SocketToolModule::title() const
{
    return kPaneTitle;
}

QString SocketToolModule::glyph() const
{
    return QStringLiteral("⇄");
}

void SocketToolModule::activate(IToolHost &host)
{
    if (m_active) {
        deactivate();
    }
    m_active = true;
    m_host = &host;
    m_nextNumber = 1;
    try {
        // One idle pane; no socket is opened until the user clicks 连接/监听/绑定.
        openConnection();
    } catch (...) {
        deactivate();
        throw;
    }
}

void SocketToolModule::deactivate()
{
    if (!m_active) {
        return;
    }
    m_active = false;
    while (!m_connections.empty()) {
        closeConnection(m_connections.back()->paneId);
    }
    m_host = nullptr;
    m_nextNumber = 1;
}

int SocketToolModule::connectionCount() const
{
    return static_cast<int>(m_connections.size());
}

SocketPane *SocketToolModule::pane(const QString &paneId) const
{
    const auto it = std::find_if(m_connections.begin(), m_connections.end(),
                                 [&paneId](const std::unique_ptr<Connection> &connection) {
                                     return connection->paneId == paneId;
                                 });
    if (it == m_connections.end()) {
        return nullptr;
    }
    return it->get()->pane.data();
}

void SocketToolModule::requestNewConnection()
{
    if (!m_active || m_host == nullptr) {
        return;
    }
    try {
        openConnection();
    } catch (const std::exception &error) {
        m_host->reportError(QStringLiteral("新建网络连接失败：%1").arg(exceptionText(error)));
    } catch (...) {
        m_host->reportError(QStringLiteral("新建网络连接失败：未知错误"));
    }
}

void SocketToolModule::openConnection()
{
    if (m_host == nullptr) {
        throw std::runtime_error("网络调试没有工作台主机");
    }
    const int number = m_nextNumber++;
    const QString paneId =
        number == 1 ? kPaneId : QStringLiteral("socket.session.%1").arg(number);
    const QString title =
        number == 1 ? kPaneTitle : QStringLiteral("%1 %2").arg(kPaneTitle).arg(number);

    auto connection = std::make_unique<Connection>();
    connection->paneId = paneId;
    if (!m_apiFactory) {
        throw std::runtime_error("网络调试服务工厂未配置");
    }
    connection->api = m_apiFactory();
    if (!connection->api) {
        throw std::runtime_error("网络调试服务创建失败");
    }
    connection->bridge = new SocketBridge();
    connection->unsubscribe = connection->api->subscribe(connection->bridge);
    connection->bridge->start();

    PaneSpec spec;
    spec.id = paneId;
    spec.title = title;
    if (!m_connections.empty()) {
        spec.placement = PaneSpec::Placement::Split;
    }
    spec.create = [this, paneId](QWidget *parent) -> QWidget * {
        // The shell may create the widget after addPane returns; resolving the
        // connection by id keeps a pane that arrives after its connection was
        // closed from touching a destroyed one.
        Connection *connection = nullptr;
        for (const std::unique_ptr<Connection> &candidate : m_connections) {
            if (candidate->paneId == paneId) {
                connection = candidate.get();
                break;
            }
        }
        if (connection == nullptr) {
            return new QWidget(parent);
        }
        auto *pane = new SocketPane(connection->api.get(), parent);
        pane->setNewConnectionHandler([this]() { requestNewConnection(); });
        pane->setCloseHandler([this, paneId]() { closeConnection(paneId); });
        QObject::connect(connection->bridge, &SocketBridge::messageReady, pane,
                         &SocketPane::applyMessage);
        QObject::connect(connection->bridge, &SocketBridge::snapshotChanged, pane,
                         &SocketPane::applySnapshot);
        QObject::connect(connection->bridge, &SocketBridge::overflowNotice, pane,
                         &SocketPane::showOverflow);
        connection->pane = pane;
        // Applying the current snapshot here keeps a deferred creation from
        // showing stale defaults.
        try {
            pane->applySnapshot(connection->api->snapshot());
        } catch (const std::exception &error) {
            if (m_host != nullptr) {
                m_host->reportError(QStringLiteral("网络调试：读取当前状态失败：%1")
                                        .arg(exceptionText(error)));
            }
        } catch (...) {
            if (m_host != nullptr) {
                m_host->reportError(QStringLiteral("网络调试：读取当前状态失败"));
            }
        }
        return pane;
    };

    m_connections.push_back(std::move(connection));
    try {
        m_host->addPane(spec);
    } catch (...) {
        auto failed = std::move(m_connections.back());
        m_connections.pop_back();
        teardown(*failed, false);
        throw;
    }

}

void SocketToolModule::closeConnection(const QString &paneId)
{
    const auto it = std::find_if(m_connections.begin(), m_connections.end(),
                                 [&paneId](const std::unique_ptr<Connection> &connection) {
                                     return connection->paneId == paneId;
                                 });
    if (it == m_connections.end()) {
        return;
    }
    auto connection = std::move(*it);
    m_connections.erase(it);
    teardown(*connection, true);
}

void SocketToolModule::teardown(Connection &connection, bool removePane)
{
    if (connection.unsubscribe) {
        try {
            connection.unsubscribe();
        } catch (...) {
            // Teardown must always finish.
        }
    }
    if (connection.bridge != nullptr) {
        connection.bridge->stop();
    }
    if (!connection.pane.isNull()) {
        connection.pane->detachApi();
    }
    if (connection.api) {
        try {
            connection.api->disconnect();
        } catch (const std::exception &error) {
            if (m_host != nullptr) {
                m_host->reportError(QStringLiteral("断开网络连接失败：%1").arg(exceptionText(error)));
            }
        } catch (...) {
            if (m_host != nullptr) {
                m_host->reportError(QStringLiteral("断开网络连接失败：未知错误"));
            }
        }
        try {
            connection.api->shutdown();
        } catch (const std::exception &error) {
            if (m_host != nullptr) {
                m_host->reportError(QStringLiteral("停止网络调试服务失败：%1")
                                        .arg(exceptionText(error)));
            }
        } catch (...) {
            if (m_host != nullptr) {
                m_host->reportError(QStringLiteral("停止网络调试服务失败：未知错误"));
            }
        }
    }
    if (removePane && m_host != nullptr) {
        try {
            m_host->removePane(connection.paneId);
        } catch (...) {
            // The shell may have removed it already.
        }
    }
    if (connection.bridge != nullptr) {
        connection.bridge->deleteLater();
    }
}

} // namespace egt::socket
