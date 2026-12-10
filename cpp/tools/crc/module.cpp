#include "tools/crc/module.h"

#include "tools/crc/presentation/CrcPane.h"

#include <QPointer>

namespace egt {
namespace {
class CrcModule final : public IToolModule {
public:
    QString id() const override { return QStringLiteral("crc"); }
    QString title() const override { return QStringLiteral("CRC 计算"); }
    QString glyph() const override { return QStringLiteral("C"); }
    void activate(IToolHost &host) override
    {
        if (m_pane != nullptr) {
            return;
        }
        host.addPane({QStringLiteral("crc.main"), title(),
                      [this](QWidget *parent) -> QWidget * {
                          auto *pane = new crc::CrcPane(parent);
                          m_pane = pane;
                          return pane;
                      }});
    }
    void deactivate() override { m_pane = nullptr; }
private:
    QPointer<crc::CrcPane> m_pane;
};
} // namespace
std::unique_ptr<IToolModule> createCrcModule() { return std::make_unique<CrcModule>(); }
} // namespace egt
