#pragma once

#include <QString>
#include <QWidget>

#include <functional>
#include <memory>

namespace egt {

class IToolHost;
class ServiceRegistry;

/// One tab the composition root can add to the workbench. `create` runs on the
/// GUI thread and receives the widget's parent.
struct PaneSpec {
    enum class Placement {
        Tab,   // joins the primary editor tab group
        Split, // gets its own editor column, visible next to the others
    };

    QString id;
    QString title;
    std::function<QWidget *(QWidget *parent)> create;
    Placement placement = Placement::Tab;
};

/// What a tool may ask of the shell. The shell owns tabs, logging and the
/// service registry; a tool never reaches into MainWindow.
class IToolHost {
public:
    virtual ~IToolHost() = default;

    virtual void addPane(const PaneSpec &pane) = 0;
    virtual void removePane(const QString &id) = 0;
    virtual void setPaneTitle(const QString &id, const QString &title) = 0;

    virtual void reportError(const QString &message) = 0;
    virtual void log(const QString &message) = 0;
    virtual QString workspace() const = 0;
    virtual ServiceRegistry &services() = 0;
};

/// A tool plug-in. Built-in tools are registered statically by the composition
/// root; there is no QPluginLoader in the default build.
class IToolModule {
public:
    virtual ~IToolModule() = default;

    virtual QString id() const = 0;
    virtual QString title() const = 0;
    virtual QString glyph() const { return {}; }

    /// Called once when the tool becomes available. `activate` must be cheap:
    /// create panes and start services, but never open a hardware port.
    virtual void activate(IToolHost &host) = 0;

    /// Called during shutdown. Stop workers, close sessions the tool opened and
    /// unsubscribe listeners; must be safe to call twice.
    virtual void deactivate() = 0;

    /// Start the tool's synthetic demo, if it has one. Must not open hardware.
    virtual void startDemo() {}
};

using ToolModulePtr = std::unique_ptr<IToolModule>;

} // namespace egt
