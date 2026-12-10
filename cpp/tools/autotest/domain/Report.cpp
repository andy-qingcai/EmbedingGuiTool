#include "tools/autotest/domain/Report.h"

namespace egt::autotest {

QString verdictText(Verdict verdict)
{
    switch (verdict) {
    case Verdict::Pass:
        return QStringLiteral("PASS");
    case Verdict::Fail:
        return QStringLiteral("FAIL");
    case Verdict::Skip:
        return QStringLiteral("SKIP");
    }
    return QStringLiteral("FAIL");
}

} // namespace egt::autotest
