#pragma once

#include "tools/autotest/domain/Errors.h"

#include <QByteArray>
#include <QJsonValue>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <optional>
#include <vector>

namespace egt::autotest {

constexpr int MAX_STEPS = 1000;
constexpr int MAX_DEPTH = 5;
constexpr int MAX_NAME_CHARS = 120;
constexpr int MAX_STEP_NAME_CHARS = 80;
constexpr int MAX_PAYLOAD_BYTES = 4096;
constexpr int MAX_TIMEOUT_MS = 600000;
constexpr int MAX_DELAY_MS = 600000;
constexpr int MAX_RETRIES = 10;
constexpr int MAX_REPEAT = 10000;

/// Where a variable comes from and how it is interpreted.
struct SaveSpec {
    QString name;
    std::optional<QRegularExpression> regex;
    std::optional<qint64> hexOffset;
    std::optional<qint64> hexLength;
    std::optional<QString> integerFormat;

    bool usesRegex() const { return regex.has_value(); }
};

/// Numeric checks applied to the value a step just saved.
struct AssertionSpec {
    std::optional<double> minimum;
    std::optional<double> maximum;
    std::optional<double> equals;
};

/// A variable test used by an if block or a while loop.
struct Condition {
    QString var;
    QString op;
    QJsonValue value;
};

/// One step. `kind` decides which fields are meaningful; the parser guarantees
/// that only the fields of that kind are set.
struct Step {
    enum class Kind { Action, If, Repeat };

    Kind kind = Kind::Action;
    QString name;

    // Action.
    std::optional<QByteArray> send;
    std::optional<QString> sendText;
    std::optional<QString> sendHex;
    std::optional<QRegularExpression> expectText;
    std::optional<QByteArray> expectHex;
    double timeoutS = 0.0;
    double delayS = 0.0;
    int retries = 0;
    bool continueOnFail = false;
    std::optional<SaveSpec> save;
    std::optional<AssertionSpec> assertions;

    // If.
    std::optional<Condition> condition;
    std::vector<Step> thenSteps;
    std::vector<Step> elseSteps;

    // Repeat.
    std::optional<int> times;
    std::optional<Condition> whileCondition;
    int maxIterations = 1;
    double intervalS = 0.0;
    std::vector<Step> steps;

    bool hasExpectation() const { return expectText.has_value() || expectHex.has_value(); }
};

struct TestPlan {
    QString name;
    QString encoding;
    std::vector<Step> steps;
};

/// Validate `text` and return the plan. Every failure throws PlanError with a
/// Chinese message; unknown fields are rejected on purpose.
TestPlan parsePlan(const QString &text);

/// Count action steps (if/repeat containers are not counted).
int countActions(const std::vector<Step> &steps);

/// All variable names defined by any `save` in the tree.
QStringList saveNames(const std::vector<Step> &steps);

} // namespace egt::autotest
