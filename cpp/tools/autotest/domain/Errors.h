#pragma once

#include <QString>

#include <stdexcept>

namespace egt::autotest {

/// Base class for every user-visible failure of this tool.
class AutotestError : public std::runtime_error {
public:
    explicit AutotestError(const std::string &message) : std::runtime_error(message) {}
    explicit AutotestError(const QString &message)
        : std::runtime_error(message.toStdString())
    {
    }
};

/// The plan is not valid JSON or violates the schema.
class PlanError : public AutotestError {
public:
    using AutotestError::AutotestError;
};

/// A run cannot start or cannot continue.
class RunError : public AutotestError {
public:
    using AutotestError::AutotestError;
};

/// The serial source refused an operation.
class SourceError : public AutotestError {
public:
    using AutotestError::AutotestError;
};

/// A placeholder or condition names a variable that has no value yet.
class VariableLookupError : public AutotestError {
public:
    using AutotestError::AutotestError;
};

/// A saved value cannot be interpreted as requested, or an assertion failed.
class ValueFormatError : public AutotestError {
public:
    using AutotestError::AutotestError;
};

} // namespace egt::autotest
