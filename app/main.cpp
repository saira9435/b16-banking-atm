#include <QApplication>
#include <QMainWindow>
#include <QWidget>
#include <QTabWidget>
#include <QTextEdit>
#include <QPushButton>
#include <QLabel>
#include <QSlider>
#include <QComboBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFrame>
#include <QProcess>
#include <QDir>
#include <QFile>
#include <QTimer>
#include <QQueue>
#include <QStringList>
#include <QCloseEvent>
#include <QMessageBox>
#include <QScrollBar>

#include <signal.h>
#include <sys/types.h>

class BankingGUI : public QMainWindow
{
    Q_OBJECT

private:
    QProcess *master;
    QProcess *replayProcess;
    QTimer *replayTimer;
    QTimer *slowDisplayTimer;

    QTabWidget *tabs;

    QTextEdit *atmLog;
    QTextEdit *ledgerLog;
    QTextEdit *securityLog;
    QTextEdit *consoleLog;

    QPushButton *startButton;
    QPushButton *stopButton;
    QPushButton *lockButton;
    QPushButton *resumeButton;
    QPushButton *replayButton;
    QPushButton *pauseOutputButton;
    QComboBox *speedSelect;

    QLabel *atmCountLabel;
    QLabel *ledgerCountLabel;
    QLabel *fraudCountLabel;
    QLabel *systemStatusLabel;
    QLabel *queuePendingLabel;

    QSlider *replaySlider;
    QLabel *replayLabel;

    QStringList events;
    QQueue<QString> displayQueue;
    QString pendingOutput;

    QString projectPath;
    QString incidentFilePath;

    qint64 incidentFilePosition = 0;

    int atmEvents = 0;
    int ledgerEvents = 0;
    int fraudEvents = 0;
    bool outputPaused = false;

public:
    BankingGUI(QWidget *parent = nullptr)
        : QMainWindow(parent)
    {
        setWindowTitle("B16 - Banking & ATM Network");
        resize(1120, 760);

        projectPath =
            QDir(QCoreApplication::applicationDirPath())
                .absoluteFilePath("..");

        incidentFilePath = "/tmp/incident_replay.log";

        master = new QProcess(this);
        master->setWorkingDirectory(projectPath);

        replayProcess = new QProcess(this);
        replayProcess->setWorkingDirectory(projectPath);

        replayTimer = new QTimer(this);
        slowDisplayTimer = new QTimer(this);

        createInterface();

        connect(master, &QProcess::readyReadStandardOutput,
                this, &BankingGUI::readMasterOutput);

        connect(master, &QProcess::readyReadStandardError,
                this, &BankingGUI::readMasterError);

        connect(master,
                QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, &BankingGUI::masterFinished);

        connect(replayProcess,
                &QProcess::readyReadStandardOutput,
                this, &BankingGUI::readReplayOutput);

        connect(replayProcess,
                &QProcess::readyReadStandardError,
                this, &BankingGUI::readReplayError);

        connect(replayProcess,
                QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, &BankingGUI::replayFinished);

        connect(replayTimer, &QTimer::timeout,
                this, &BankingGUI::loadForensicEvents);

        connect(slowDisplayTimer, &QTimer::timeout,
                this, &BankingGUI::processNextQueuedLine);

        replayTimer->start(500);
        slowDisplayTimer->start(900);

        loadForensicEvents();
    }

private:
    void appendColoredLine(QTextEdit *box, const QString &text,
                           const QString &bgHex, const QString &fgHex)
    {
        QString escaped = text.toHtmlEscaped();
        QString html;
        if (!bgHex.isEmpty()) {
            html = QString("<div style='background-color:%1; color:%2; padding:2px 6px; margin:1px 0; border-radius:3px;'>%3</div>")
                       .arg(bgHex, fgHex, escaped);
        } else {
            html = QString("<div style='color:%1; padding:1px 4px;'>%2</div>")
                       .arg(fgHex, escaped);
        }
        box->append(html);
        box->verticalScrollBar()->setValue(box->verticalScrollBar()->maximum());
    }

    void createInterface()
    {
        QWidget *central = new QWidget;
        central->setStyleSheet("background-color: #dce9ff;");

        QVBoxLayout *mainLayout = new QVBoxLayout(central);
        mainLayout->setContentsMargins(14, 10, 14, 12);
        mainLayout->setSpacing(8);

        // Clean Heading
        QLabel *heading = new QLabel("B16 BANKING & ATM NETWORK");
        heading->setAlignment(Qt::AlignCenter);
        heading->setStyleSheet(
            "font-size: 22px; font-weight: bold; color: #17365D;"
            "background: transparent; padding: 6px;");
        mainLayout->addWidget(heading);

        // Live module activity bar
        QFrame *statusBar = new QFrame;
        statusBar->setStyleSheet(
            "QFrame { background-color: #c5dcff; border: 1px solid #a2c3f5;"
            "border-radius: 5px; } QLabel { background: transparent; color: #102a43; font-weight: bold; font-size: 12px; }");
        QHBoxLayout *statusLayout = new QHBoxLayout(statusBar);
        statusLayout->setContentsMargins(12, 6, 12, 6);

        QLabel *activityTitle = new QLabel("Live Module Activity");
        activityTitle->setStyleSheet("color: #17365D; font-weight: bold; font-size: 12px;");

        atmCountLabel = new QLabel("ATM Events: 0");
        ledgerCountLabel = new QLabel("Ledger Events: 0");
        fraudCountLabel = new QLabel("Fraud Events: 0");
        systemStatusLabel = new QLabel("System: STOPPED");
        queuePendingLabel = new QLabel("Buffered Lines: 0");

        statusLayout->addWidget(activityTitle);
        statusLayout->addStretch();
        statusLayout->addWidget(atmCountLabel);
        statusLayout->addStretch();
        statusLayout->addWidget(ledgerCountLabel);
        statusLayout->addStretch();
        statusLayout->addWidget(fraudCountLabel);
        statusLayout->addStretch();
        statusLayout->addWidget(systemStatusLabel);
        statusLayout->addStretch();
        statusLayout->addWidget(queuePendingLabel);
        mainLayout->addWidget(statusBar);

        // System Controls & Speed Bar
        QLabel *ctrlHeading = new QLabel("System Controls & Display Speed");
        ctrlHeading->setStyleSheet("font-weight: bold; color: #17365D; font-size: 12px; background: transparent;");
        mainLayout->addWidget(ctrlHeading);

        QHBoxLayout *controlLayout = new QHBoxLayout;
        controlLayout->setSpacing(8);

        startButton = new QPushButton("Start System");
        stopButton = new QPushButton("Stop System");
        lockButton = new QPushButton("Lockdown");
        resumeButton = new QPushButton("Resume");
        pauseOutputButton = new QPushButton("Pause Logs");

        speedSelect = new QComboBox;
        speedSelect->addItem("Very Slow (1.5s/line)", 1500);
        speedSelect->addItem("Slow (0.9s/line)", 900);
        speedSelect->addItem("Normal (0.3s/line)", 300);
        speedSelect->addItem("Fast (0.05s/line)", 50);
        speedSelect->setCurrentIndex(1);
        speedSelect->setStyleSheet(
            "QComboBox { background-color: white; border: 1px solid #8ab4f8;"
            "border-radius: 4px; padding: 6px 10px; font-weight: bold; color: #17365D; }");

        startButton->setStyleSheet(
            "QPushButton { background-color: #198754; color: white; border-radius: 6px; padding: 9px 14px; font-weight: bold; }"
            "QPushButton:disabled { background-color: #7cc4a0; }");
        stopButton->setStyleSheet(
            "QPushButton { background-color: #6f42c1; color: white; border-radius: 6px; padding: 9px 14px; font-weight: bold; }"
            "QPushButton:disabled { background-color: #b49be0; }");
        lockButton->setStyleSheet(
            "QPushButton { background-color: #14806d; color: white; border-radius: 6px; padding: 9px 14px; font-weight: bold; }"
            "QPushButton:disabled { background-color: #7ec2b6; }");
        resumeButton->setStyleSheet(
            "QPushButton { background-color: #2f7df6; color: white; border-radius: 6px; padding: 9px 14px; font-weight: bold; }"
            "QPushButton:disabled { background-color: #9bc0fb; }");
        pauseOutputButton->setStyleSheet(
            "QPushButton { background-color: #198754; color: white; border-radius: 6px; padding: 9px 14px; font-weight: bold; }");

        stopButton->setEnabled(false);
        lockButton->setEnabled(false);
        resumeButton->setEnabled(false);

        QLabel *speedLbl = new QLabel("Speed:");
        speedLbl->setStyleSheet("font-weight: bold; color: #17365D; background: transparent;");

        controlLayout->addWidget(startButton, 1);
        controlLayout->addWidget(stopButton, 1);
        controlLayout->addWidget(lockButton, 1);
        controlLayout->addWidget(resumeButton, 1);
        controlLayout->addWidget(pauseOutputButton, 1);
        controlLayout->addWidget(speedLbl);
        controlLayout->addWidget(speedSelect, 1);
        mainLayout->addLayout(controlLayout);

        // Module Tabs
        tabs = new QTabWidget;
        tabs->setStyleSheet(
            "QTabWidget::pane { border: 1px solid #9dbef0; border-radius: 4px; background: white; }"
            "QTabBar::tab { background: #b8d3ff; color: #102a43; font-weight: bold; padding: 7px 16px; border-top-left-radius: 4px; border-top-right-radius: 4px; margin-right: 2px; }"
            "QTabBar::tab:selected { background: #198754; color: white; }");

        atmLog = createLogBox();
        ledgerLog = createLogBox();
        securityLog = createLogBox();

        tabs->addTab(atmLog, "ATM Module");
        tabs->addTab(ledgerLog, "Ledger Module");
        tabs->addTab(securityLog, "Security / Fraud Module");

        mainLayout->addWidget(tabs, 3);

        // Live console
        QLabel *consoleHeading = new QLabel("Live System Console (Raw Output)");
        consoleHeading->setStyleSheet("font-weight: bold; color: #17365D; font-size: 12px; background: transparent;");
        mainLayout->addWidget(consoleHeading);

        consoleLog = createLogBox();
        mainLayout->addWidget(consoleLog, 2);

        // Incident Event Replay
        QLabel *replayHeading = new QLabel("Incident Event Replay");
        replayHeading->setStyleSheet("font-weight: bold; color: #17365D; font-size: 12px; background: transparent;");
        mainLayout->addWidget(replayHeading);

        replayButton = new QPushButton("Replay Incident (10x)");
        replayButton->setStyleSheet(
            "QPushButton { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #5e43f3, stop:1 #7b61ff);"
            "color: white; font-weight: bold; padding: 9px; border-radius: 6px; }");
        mainLayout->addWidget(replayButton);

        replayLabel = new QLabel("No events recorded yet.");
        replayLabel->setStyleSheet("color: #102a43; font-size: 12px; background: transparent;");
        mainLayout->addWidget(replayLabel);

        replaySlider = new QSlider(Qt::Horizontal);
        replaySlider->setRange(0, 0);
        replaySlider->setEnabled(false);
        mainLayout->addWidget(replaySlider);

        setCentralWidget(central);

        // Connections
        connect(startButton, &QPushButton::clicked, this, &BankingGUI::startSystem);
        connect(stopButton, &QPushButton::clicked, this, &BankingGUI::stopSystem);
        connect(lockButton, &QPushButton::clicked, this, &BankingGUI::lockdown);
        connect(resumeButton, &QPushButton::clicked, this, &BankingGUI::resumeBranch);
        connect(pauseOutputButton, &QPushButton::clicked, this, &BankingGUI::togglePauseOutput);
        connect(speedSelect, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, &BankingGUI::changeSpeed);
        connect(replayButton, &QPushButton::clicked, this, &BankingGUI::startForensicReplay);
        connect(replaySlider, &QSlider::valueChanged, this, &BankingGUI::showReplayEvent);
    }

    QTextEdit *createLogBox()
    {
        QTextEdit *box = new QTextEdit;
        box->setReadOnly(true);
        box->setPlaceholderText("Waiting for system output...");
        box->setStyleSheet(
            "QTextEdit { background-color: #ffffff; border: 1px solid #9dbef0;"
            "border-radius: 4px; font-family: monospace; font-size: 12px; padding: 4px; }");
        return box;
    }

    void addEvent(const QString &line)
    {
        if (line.trimmed().isEmpty())
            return;

        events.append(line);
        replaySlider->setEnabled(true);
        replaySlider->setRange(0, events.size() - 1);
        replaySlider->setValue(events.size() - 1);

        replayLabel->setText(
            QString("Event %1 of %2: %3")
                .arg(events.size())
                .arg(events.size())
                .arg(line));
    }

    void updateCounters()
    {
        atmCountLabel->setText(QString("ATM Events: %1").arg(atmEvents));
        ledgerCountLabel->setText(QString("Ledger Events: %1").arg(ledgerEvents));
        fraudCountLabel->setText(QString("Fraud Events: %1").arg(fraudEvents));
        queuePendingLabel->setText(QString("Buffered Lines: %1").arg(displayQueue.size()));
    }

    void classifyLine(const QString &line)
    {
        QString lower = line.toLower();

        bool isFreeze = lower.contains("freeze") || lower.contains("frozen");
        bool isFraud = lower.contains("fraud") || lower.contains("attack") ||
                       lower.contains("alert") || lower.contains("lockdown");
        bool isTxOk = lower.contains("committed") || lower.contains("deposit") ||
                      lower.contains("withdraw") || lower.contains("transfer");

        // ATM Module tab
        if (lower.contains("[atm]") || lower.contains("terminal") ||
            lower.contains("dispens") || lower.contains("session")) {
            if (isFreeze) {
                appendColoredLine(atmLog, line, "#cfe8ff", "#084298"); // Light blue shadow on freeze
            } else if (isTxOk) {
                appendColoredLine(atmLog, line, "#d4f4dd", "#0f5132"); // Green shadow on tx
            } else {
                appendColoredLine(atmLog, line, "", "#1f2933");
            }
            atmEvents++;
        }

        // Ledger Module tab
        if (lower.contains("[ledger]") || lower.contains("balance") ||
            lower.contains("checkpoint") || lower.contains("transfer")) {
            if (isTxOk || lower.contains("committed")) {
                appendColoredLine(ledgerLog, line, "#d4f4dd", "#0f5132"); // Green shadow on transaction
            } else {
                appendColoredLine(ledgerLog, line, "", "#1f2933");
            }
            ledgerEvents++;
        }

        // Security / Fraud Module tab
        if (lower.contains("[fraud") || lower.contains("alert") ||
            lower.contains("lockdown") || lower.contains("frozen") ||
            lower.contains("freeze") || lower.contains("security") ||
            lower.contains("incident") || lower.contains("attack")) {
            if (isFreeze) {
                appendColoredLine(securityLog, line, "#cfe8ff", "#084298"); // Light blue shadow on freeze
            } else if (isFraud) {
                appendColoredLine(securityLog, line, "#ffd6d6", "#842029"); // Red shadow on fraud/lockdown
            } else {
                appendColoredLine(securityLog, line, "", "#1f2933");
            }
            fraudEvents++;
        }

        updateCounters();
    }

private slots:
    void togglePauseOutput()
    {
        outputPaused = !outputPaused;
        pauseOutputButton->setText(outputPaused ? "Resume Logs" : "Pause Logs");
    }

    void changeSpeed(int)
    {
        int ms = speedSelect->currentData().toInt();
        slowDisplayTimer->setInterval(ms);
    }

    void processNextQueuedLine()
    {
        if (outputPaused || displayQueue.isEmpty())
            return;

        QString line = displayQueue.dequeue();
        displayLine(line);
        updateCounters();
    }

    void startSystem()
    {
        if (master->state() != QProcess::NotRunning)
            return;

        QString masterPath = QDir(projectPath).absoluteFilePath("master");
        if (!QFile::exists(masterPath)) {
            QMessageBox::critical(
                this, "Error",
                "Master executable not found.\nBuild your project using make first.");
            return;
        }

        appendColoredLine(consoleLog, "Starting Banking & ATM Network...", "", "#1f2933");
        master->start(masterPath);

        if (!master->waitForStarted(3000)) {
            appendColoredLine(consoleLog, "ERROR: Could not start Master: " + master->errorString(),
                              "#ffd6d6", "#842029");
            return;
        }

        systemStatusLabel->setText("System: RUNNING");
        startButton->setEnabled(false);
        stopButton->setEnabled(true);
        lockButton->setEnabled(true);
        resumeButton->setEnabled(true);
        appendColoredLine(consoleLog, "Master process started successfully.", "#d4f4dd", "#0f5132");
    }

    void stopSystem()
    {
        if (master->state() == QProcess::NotRunning)
            return;

        appendColoredLine(consoleLog, "Sending SIGINT to Master...", "", "#1f2933");
        ::kill(static_cast<pid_t>(master->processId()), SIGINT);

        if (!master->waitForFinished(3000)) {
            master->terminate();
            if (!master->waitForFinished(2000))
                master->kill();
        }
    }

    void lockdown()
    {
        if (master->state() == QProcess::NotRunning)
            return;

        if (::kill(static_cast<pid_t>(master->processId()), SIGUSR1) == 0)
            appendColoredLine(consoleLog, "LOCKDOWN requested: SIGUSR1 sent to Master.", "#ffd6d6", "#842029");
        else
            appendColoredLine(consoleLog, "ERROR: Could not send lockdown signal.", "#ffd6d6", "#842029");
    }

    void resumeBranch()
    {
        if (master->state() == QProcess::NotRunning)
            return;

        if (::kill(static_cast<pid_t>(master->processId()), SIGUSR2) == 0)
            appendColoredLine(consoleLog, "RESUME requested: SIGUSR2 sent to Master.", "#d4f4dd", "#0f5132");
        else
            appendColoredLine(consoleLog, "ERROR: Could not send resume signal.", "#ffd6d6", "#842029");
    }

    void readMasterOutput()
    {
        pendingOutput += QString::fromLocal8Bit(master->readAllStandardOutput());
        QStringList lines = pendingOutput.split('\n');
        pendingOutput = lines.takeLast();

        for (const QString &line : lines) {
            if (!line.trimmed().isEmpty())
                displayQueue.enqueue(line);
        }
        updateCounters();
    }

    void readMasterError()
    {
        QString output = QString::fromLocal8Bit(master->readAllStandardError());
        if (!output.trimmed().isEmpty()) {
            appendColoredLine(consoleLog, "[ERROR] " + output.trimmed(), "#ffd6d6", "#842029");
            appendColoredLine(securityLog, "[ERROR] " + output.trimmed(), "#ffd6d6", "#842029");
            fraudEvents++;
            updateCounters();
        }
    }

    void displayLine(const QString &line)
    {
        if (line.trimmed().isEmpty())
            return;

        appendColoredLine(consoleLog, line, "", "#1f2933");
        addEvent(line);
        classifyLine(line);

        QString lower = line.toLower();
        if (lower.contains("lockdown"))
            systemStatusLabel->setText("System: LOCKDOWN");
        if (lower.contains("resumed") || lower.contains("lockdown lifted"))
            systemStatusLabel->setText("System: RUNNING");
    }

    void loadForensicEvents()
    {
        QFile file(incidentFilePath);
        if (!file.exists()) return;
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return;

        if (file.size() < incidentFilePosition)
            incidentFilePosition = 0;
        if (!file.seek(incidentFilePosition)) {
            file.close();
            return;
        }

        while (!file.atEnd()) {
            QString line = QString::fromLocal8Bit(file.readLine()).trimmed();
            if (line.isEmpty()) continue;

            QString event = "[SAVED FORENSIC EVENT] " + line;
            appendColoredLine(securityLog, event, "#ffd6d6", "#842029");
            appendColoredLine(consoleLog, event, "", "#1f2933");
            addEvent(event);
        }

        incidentFilePosition = file.pos();
        file.close();
    }

    void startForensicReplay()
    {
        if (replayProcess->state() != QProcess::NotRunning)
            return;

        QString replayPath = QDir(projectPath).absoluteFilePath("audit_daemon");
        if (!QFile::exists(replayPath)) {
            QMessageBox::critical(this, "Error",
                                  "audit_daemon executable not found.\nBuild your project first.");
            return;
        }

        appendColoredLine(securityLog, "Starting forensic incident replay...", "#cfe8ff", "#084298");
        appendColoredLine(consoleLog, "Running audit_daemon --replay 10", "", "#1f2933");
        replayButton->setEnabled(false);

        replayProcess->start(replayPath, QStringList() << "--replay" << "10");
        if (!replayProcess->waitForStarted(3000)) {
            appendColoredLine(securityLog, "Could not start replay: " + replayProcess->errorString(),
                              "#ffd6d6", "#842029");
            replayButton->setEnabled(true);
        }
    }

    void readReplayOutput()
    {
        QString output = QString::fromLocal8Bit(replayProcess->readAllStandardOutput());
        if (!output.isEmpty()) {
            appendColoredLine(securityLog, output, "", "#1f2933");
            appendColoredLine(consoleLog, output, "", "#1f2933");
        }
    }

    void readReplayError()
    {
        QString output = QString::fromLocal8Bit(replayProcess->readAllStandardError());
        if (!output.trimmed().isEmpty()) {
            appendColoredLine(securityLog, "[REPLAY ERROR] " + output, "#ffd6d6", "#842029");
            appendColoredLine(consoleLog, "[REPLAY ERROR] " + output, "#ffd6d6", "#842029");
        }
    }

    void replayFinished(int exitCode, QProcess::ExitStatus status)
    {
        readReplayOutput();
        readReplayError();
        appendColoredLine(consoleLog, QString("Forensic replay finished. Exit code: %1").arg(exitCode),
                          "", "#1f2933");
        if (status == QProcess::CrashExit)
            appendColoredLine(securityLog, "Forensic replay process crashed.", "#ffd6d6", "#842029");
        replayButton->setEnabled(true);
    }

    void showReplayEvent(int index)
    {
        if (index < 0 || index >= events.size())
            return;
        replayLabel->setText(
            QString("Event %1 of %2: %3")
                .arg(index + 1)
                .arg(events.size())
                .arg(events.at(index)));
    }

    void masterFinished(int exitCode, QProcess::ExitStatus status)
    {
        if (!pendingOutput.trimmed().isEmpty()) {
            displayQueue.enqueue(pendingOutput);
            pendingOutput.clear();
        }
        appendColoredLine(consoleLog, QString("Master stopped. Exit code: %1").arg(exitCode),
                          "", "#1f2933");
        if (status == QProcess::CrashExit)
            appendColoredLine(consoleLog, "Master process ended unexpectedly.", "#ffd6d6", "#842029");

        systemStatusLabel->setText("System: STOPPED");
        startButton->setEnabled(true);
        stopButton->setEnabled(false);
        lockButton->setEnabled(false);
        resumeButton->setEnabled(false);
    }

protected:
    void closeEvent(QCloseEvent *event) override
    {
        replayTimer->stop();
        slowDisplayTimer->stop();

        if (replayProcess->state() != QProcess::NotRunning) {
            replayProcess->terminate();
            if (!replayProcess->waitForFinished(1500))
                replayProcess->kill();
        }

        if (master->state() != QProcess::NotRunning) {
            ::kill(static_cast<pid_t>(master->processId()), SIGINT);
            if (!master->waitForFinished(3000)) {
                master->terminate();
                if (!master->waitForFinished(2000))
                    master->kill();
            }
        }

        event->accept();
    }
};

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    BankingGUI window;
    window.show();
    return app.exec();
}

#include "main.moc"
