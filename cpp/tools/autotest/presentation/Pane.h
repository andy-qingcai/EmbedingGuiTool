#pragma once

#include "tools/autotest/application/Dtos.h"
#include "tools/autotest/application/Facade.h"
#include "tools/autotest/domain/Report.h"

#include <QWidget>

#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTabWidget;
class QTableWidget;

namespace egt::autotest {

/// The tool's only pane: plan editor, run controls, verdict table and
/// transcript. Every request goes through the injected AutotestApi; every call
/// that can throw is caught so nothing escapes a Qt slot. The pane never opens
/// a port by itself: opening is one button with the DTR/RTS warning dialog.
class AutotestPane final : public QWidget {
    Q_OBJECT
public:
    explicit AutotestPane(AutotestApi *api, QWidget *parent = nullptr,
                          std::function<QString()> filePicker = {},
                          std::function<QString()> savePicker = {});

    void applySnapshot(const RunSnapshot &snapshot);
    void applyResult(const StepResult &result);
    void applyTranscript(const TranscriptEntry &entry);
    void showOverflow(int dropped);
    void clearRunView();

    // Public for GUI tests.
    QComboBox *sessionCombo = nullptr;
    QPushButton *refreshButton = nullptr;
    QPushButton *openButton = nullptr;
    QPushButton *detachButton = nullptr;
    QLabel *sourceStatus = nullptr;
    QPlainTextEdit *planEdit = nullptr;
    QPushButton *validateButton = nullptr;
    QPushButton *loadButton = nullptr;
    QPushButton *saveButton = nullptr;
    QPushButton *visualButton = nullptr;
    QLabel *planStatus = nullptr;
    QPushButton *startButton = nullptr;
    QPushButton *stopButton = nullptr;
    QSpinBox *repeatSpin = nullptr;
    QCheckBox *stopOnFailCheck = nullptr;
    QLabel *runStatus = nullptr;
    QLabel *summaryLabel = nullptr;
    QTableWidget *resultTable = nullptr;
    QPlainTextEdit *transcriptView = nullptr;
    QTabWidget *tabs = nullptr;
    QLabel *reportLabel = nullptr;
    QPushButton *openReportButton = nullptr;
    QLabel *errorLabel = nullptr;

private slots:
    void refreshSessions();
    void onSessionSelected(int index);
    void onOpenSerial();
    void onDetach();
    void onValidate();
    void onVisualEdit();
    void onLoadPlan();
    void onSavePlan();
    void onStart();
    void onStop();
    void onOpenReport();

private:
    void applyEnabled(RunState state);
    void showError(const QString &message);
    QString defaultFilePicker() const;
    QString defaultSavePicker() const;

    AutotestApi *m_api = nullptr;
    std::function<QString()> m_filePicker;
    std::function<QString()> m_savePicker;
    qint64 m_lastRunStarted = 0;
    bool m_attaching = false;
    QString m_reportDir;
};

} // namespace egt::autotest
