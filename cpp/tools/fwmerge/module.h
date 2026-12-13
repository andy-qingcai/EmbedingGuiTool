#pragma once

#include "platform/ToolModule.h"
#include "tools/fwmerge/presentation/pane.h"

#include <QPointer>
#include <QString>

#include <memory>

namespace egt::fwmerge {

class IFwmergeApi;

/// One pane, one synchronous image service: the workbench's HEX/BIN merger.
///
/// `activate` creates the service (which opens no file) and docks the pane;
/// `deactivate` removes and deletes the pane. The service keeps no session
/// state, so the same instance serves a later activation. Activation never
/// reads a file: only the pane's load button does.
class FwmergeModule final : public IToolModule {
public:
    FwmergeModule();
    explicit FwmergeModule(std::unique_ptr<IFwmergeApi> api);
    ~FwmergeModule() override;

    QString id() const override;
    QString title() const override;
    QString glyph() const override;

    void activate(IToolHost &host) override;
    void deactivate() override;

    FwmergePane *pane() const { return m_pane.data(); }

    static QString paneId();

private:
    void start(IToolHost &host);

    std::unique_ptr<IFwmergeApi> m_api;
    QPointer<FwmergePane> m_pane;
    IToolHost *m_host = nullptr;
    bool m_active = false;
};

} // namespace egt::fwmerge

namespace egt {

/// Create the firmware-merge tool for the composition root.
std::unique_ptr<IToolModule> createFwmergeModule();

} // namespace egt
