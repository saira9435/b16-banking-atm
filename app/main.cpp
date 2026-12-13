
#include <QApplication>
#include <QMainWindow>
#include <QWidget>
#include <QTabWidget>
#include <QTextEdit>
#include <QPushButton>
#include <QLabel>
#include <QSlider>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QProcess>
#include <QDir>
#include <QFile>
#include <QTimer>
#include <QStringList>
#include <QCloseEvent>
#include <QMessageBox>

#include <signal.h>
#include <sys/types.h>

class BankingGUI : public QMainWindow
{
    Q_OBJECT

private:
    QProcess *master;
    QProcess *replayProcess;
    QTimer *replayTimer;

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

    QLabel *atmCountLabel;
    QLabel *ledgerCountLabel;
    QLabel *fraudCountLabel;
    QLabel *systemStatusLabel;

    QSlider *replaySlider;
    QLabel *replayLabel;

    QStringList events;
    QString pendingOutput;

    QString projectPath;
    QString incidentFilePath;

    qint64 incidentFilePosition = 0;

    int atmEvents = 0;
    int ledgerEvents = 0;
    int fraudEvents = 0;

public:
    BankingGUI(QWidget *parent = nullptr)
        : QMainWindow(parent)
    {
        setWindowTitle("B16 - Banking & ATM Network");
        resize(1100, 750);

        projectPath =
            QDir(QCoreApplication::applicationDirPath())
                .absoluteFilePath("..");

        incidentFilePath = "/tmp/incident_replay.log";

        master = new QProcess(this);
        master->setWorkingDirectory(projectPath);

        replayProcess = new QProcess(this);
        replayProcess->setWorkingDirectory(projectPath);

        replayTimer = new QTimer(this);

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

        replayTimer->start(500);

        loadForensicEvents();
    }

private:

    void createInterface()
    {
        QWidget *central = new QWidget;
        QVBoxLayout *mainLayout = new QVBoxLayout(central);

        QLabel *heading =
            new QLabel("B16 BANKING & ATM NETWORK");

        heading->setAlignment(Qt::AlignCenter);
        heading->setStyleSheet(
            "font-size: 24px; font-weight: bold;"
            "color: #17365D; padding: 12px;");

        mainLayout->addWidget(heading);

        QLabel *description =
            new QLabel(
                "Operating Systems Lab - Process Management System");

        description->setAlignment(Qt::AlignCenter);
        mainLayout->addWidget(description);

        // Live module counters
        QGroupBox *statusGroup =
            new QGroupBox("Live Module Activity");

        QHBoxLayout *statusLayout =
            new QHBoxLayout(statusGroup);

        atmCountLabel = new QLabel("ATM Events: 0");
        ledgerCountLabel = new QLabel("Ledger Events: 0");
        fraudCountLabel = new QLabel("Fraud Events: 0");
        systemStatusLabel = new QLabel("System: STOPPED");

        statusLayout->addWidget(atmCountLabel);
        statusLayout->addWidget(ledgerCountLabel);
        statusLayout->addWidget(fraudCountLabel);
        statusLayout->addWidget(systemStatusLabel);

        mainLayout->addWidget(statusGroup);

        // System controls
        QGroupBox *controls =
            new QGroupBox("System Controls");

        QHBoxLayout *controlLayout =
            new QHBoxLayout(controls);

        startButton = new QPushButton("Start System");
        stopButton = new QPushButton("Stop System");
        lockButton = new QPushButton("Lockdown");
        resumeButton = new QPushButton("Resume");

        startButton->setStyleSheet(
            "background-color: #198754; color: white; padding: 9px;");

        stopButton->setStyleSheet(
            "background-color: #dc3545; color: white; padding: 9px;");

        lockButton->setStyleSheet(
            "background-color: #fd7e14; color: white; padding: 9px;");

        resumeButton->setStyleSheet(
            "background-color: #0d6efd; color: white; padding: 9px;");

        stopButton->setEnabled(false);
        lockButton->setEnabled(false);
        resumeButton->setEnabled(false);

        controlLayout->addWidget(startButton);
        controlLayout->addWidget(stopButton);
        controlLayout->addWidget(lockButton);
        controlLayout->addWidget(resumeButton);

        mainLayout->addWidget(controls);

        // Module tabs
        tabs = new QTabWidget;

        atmLog = createLogBox();
        ledgerLog = createLogBox();
        securityLog = createLogBox();

        tabs->addTab(atmLog, "ATM Module");
        tabs->addTab(ledgerLog, "Ledger Module");
        tabs->addTab(securityLog, "Security / Fraud Module");

        mainLayout->addWidget(tabs, 3);

        // Live console
        QGroupBox *consoleGroup =
            new QGroupBox("Live System Console");

        QVBoxLayout *consoleLayout =
            new QVBoxLayout(consoleGroup);

        consoleLog = createLogBox();

        consoleLayout->addWidget(consoleLog);

        mainLayout->addWidget(consoleGroup, 2);

        // Incident replay
        QGroupBox *replayGroup =
            new QGroupBox("Incident Event Replay");

        QVBoxLayout *replayLayout =
            new QVBoxLayout(replayGroup);

        replayLabel =
            new QLabel("No events recorded yet.");

        replayButton =
            new QPushButton("Replay Incident (10x)");

        replayButton->setStyleSheet(
            "background-color: #6f42c1;"
            "color: white; padding: 9px;");

        replaySlider = new QSlider(Qt::Horizontal);
        replaySlider->setRange(0, 0);
        replaySlider->setEnabled(false);

        replayLayout->addWidget(replayButton);
        replayLayout->addWidget(replayLabel);
        replayLayout->addWidget(replaySlider);

        mainLayout->addWidget(replayGroup);

        setCentralWidget(central);

        // Button connections
        connect(startButton, &QPushButton::clicked,
                this, &BankingGUI::startSystem);

        connect(stopButton, &QPushButton::clicked,
                this, &BankingGUI::stopSystem);

        connect(lockButton, &QPushButton::clicked,
                this, &BankingGUI::lockdown);

        connect(resumeButton, &QPushButton::clicked,
                this, &BankingGUI::resumeBranch);

        connect(replayButton, &QPushButton::clicked,
                this, &BankingGUI::startForensicReplay);

        connect(replaySlider, &QSlider::valueChanged,
                this, &BankingGUI::showReplayEvent);
    }

    QTextEdit *createLogBox()
    {
        QTextEdit *box = new QTextEdit;
        box->setReadOnly(true);
        box->setPlaceholderText("Waiting for system output...");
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
        atmCountLabel->setText(
            QString("ATM Events: %1").arg(atmEvents));

        ledgerCountLabel->setText(
            QString("Ledger Events: %1").arg(ledgerEvents));

        fraudCountLabel->setText(
            QString("Fraud Events: %1").arg(fraudEvents));
    }

    void classifyLine(const QString &line)
    {
        QString lower = line.toLower();

        if (lower.contains("atm") ||
            lower.contains("terminal") ||
            lower.contains("dispens") ||
            lower.contains("session") ||
            lower.contains("transaction"))
        {
            atmLog->append(line);
            atmEvents++;
        }

        if (lower.contains("ledger") ||
            lower.contains("balance") ||
            lower.contains("checkpoint") ||
            lower.contains("transfer"))
        {
            ledgerLog->append(line);
            ledgerEvents++;
        }

        if (lower.contains("fraud") ||
            lower.contains("alert") ||
            lower.contains("lockdown") ||
            lower.contains("frozen") ||
            lower.contains("security") ||
            lower.contains("incident"))
        {
            securityLog->append(line);
            fraudEvents++;
        }

        updateCounters();
    }

private slots:

    void startSystem()
    {
        if (master->state() != QProcess::NotRunning)
            return;

        QString masterPath =
            QDir(projectPath).absoluteFilePath("master");

        if (!QFile::exists(masterPath)) {
            QMessageBox::critical(
                this, "Error",
                "Master executable not found.\n"
                "Build your project using make first.");

            return;
        }

        consoleLog->append(
            "Starting Banking & ATM Network...");

        master->start(masterPath);

        if (!master->waitForStarted(3000)) {
            consoleLog->append(
                "ERROR: Could not start Master: "
                + master->errorString());

            return;
        }

        systemStatusLabel->setText("System: RUNNING");

        startButton->setEnabled(false);
        stopButton->setEnabled(true);
        lockButton->setEnabled(true);
        resumeButton->setEnabled(true);

        consoleLog->append(
            "Master process started successfully.");
    }

    void stopSystem()
    {
        if (master->state() == QProcess::NotRunning)
            return;

        consoleLog->append(
            "Sending SIGINT to Master...");

        ::kill(
            static_cast<pid_t>(master->processId()),
            SIGINT);

        if (!master->waitForFinished(3000)) {
            consoleLog->append(
                "Master did not stop in time. Terminating...");

            master->terminate();

            if (!master->waitForFinished(2000))
                master->kill();
        }
    }

    void lockdown()
    {
        if (master->state() == QProcess::NotRunning)
            return;

        if (::kill(
                static_cast<pid_t>(master->processId()),
                SIGUSR1) == 0)
        {
            consoleLog->append(
                "LOCKDOWN requested: SIGUSR1 sent to Master.");
        }
        else {
            consoleLog->append(
                "ERROR: Could not send lockdown signal.");
        }
    }

    void resumeBranch()
    {
        if (master->state() == QProcess::NotRunning)
            return;

        if (::kill(
                static_cast<pid_t>(master->processId()),
                SIGUSR2) == 0)
        {
            consoleLog->append(
                "RESUME requested: SIGUSR2 sent to Master.");
        }
        else {
            consoleLog->append(
                "ERROR: Could not send resume signal.");
        }
    }

    void readMasterOutput()
    {
        pendingOutput += QString::fromLocal8Bit(
            master->readAllStandardOutput());

        QStringList lines = pendingOutput.split('\n');

        pendingOutput = lines.takeLast();

        for (const QString &line : lines)
            displayLine(line);
    }

    void readMasterError()
    {
        QString output =
            QString::fromLocal8Bit(
                master->readAllStandardError());

        if (!output.trimmed().isEmpty()) {
            consoleLog->append("[ERROR] " + output.trimmed());
            securityLog->append("[ERROR] " + output.trimmed());

            fraudEvents++;
            updateCounters();
        }
    }

    void displayLine(const QString &line)
    {
        if (line.trimmed().isEmpty())
            return;

        consoleLog->append(line);

        addEvent(line);
        classifyLine(line);

        QString lower = line.toLower();

        if (lower.contains("lockdown"))
            systemStatusLabel->setText("System: LOCKDOWN");

        if (lower.contains("resumed") ||
            lower.contains("lockdown lifted"))
            systemStatusLabel->setText("System: RUNNING");
    }

    // Load persisted incident history.
    void loadForensicEvents()
    {
        QFile file(incidentFilePath);

        if (!file.exists())
            return;

        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
            return;

        // Handle truncation when a new incident overwrites the file.
        if (file.size() < incidentFilePosition)
            incidentFilePosition = 0;

        if (!file.seek(incidentFilePosition)) {
            file.close();
            return;
        }

        while (!file.atEnd()) {
            QByteArray data = file.readLine();

            QString line =
                QString::fromLocal8Bit(data).trimmed();

            if (line.isEmpty())
                continue;

            QString event =
                "[SAVED FORENSIC EVENT] " + line;

            securityLog->append(event);
            consoleLog->append(event);

            addEvent(event);
        }

        incidentFilePosition = file.pos();

        file.close();
    }

    // Run the existing M3 replay functionality.
    void startForensicReplay()
    {
        if (replayProcess->state() != QProcess::NotRunning)
            return;

        QString replayPath =
            QDir(projectPath).absoluteFilePath("audit_daemon");

        if (!QFile::exists(replayPath)) {
            QMessageBox::critical(
                this, "Error",
                "audit_daemon executable not found.\n"
                "Build your project first.");

            return;
        }

        securityLog->append(
            "Starting forensic incident replay...");

        consoleLog->append(
            "Running audit_daemon --replay 10");

        replayButton->setEnabled(false);

        replayProcess->start(
            replayPath,
            QStringList() << "--replay" << "10");

        if (!replayProcess->waitForStarted(3000)) {
            securityLog->append(
                "Could not start replay: "
                + replayProcess->errorString());

            replayButton->setEnabled(true);
        }
    }

    void readReplayOutput()
    {
        QString output =
            QString::fromLocal8Bit(
                replayProcess->readAllStandardOutput());

        if (!output.isEmpty()) {
            securityLog->append(output);
            consoleLog->append(output);
        }
    }

    void readReplayError()
    {
        QString output =
            QString::fromLocal8Bit(
                replayProcess->readAllStandardError());

        if (!output.trimmed().isEmpty()) {
            securityLog->append(
                "[REPLAY ERROR] " + output);

            consoleLog->append(
                "[REPLAY ERROR] " + output);
        }
    }

    void replayFinished(
        int exitCode,
        QProcess::ExitStatus status)
    {
        readReplayOutput();
        readReplayError();

        consoleLog->append(
            QString("Forensic replay finished. Exit code: %1")
                .arg(exitCode));

        if (status == QProcess::CrashExit) {
            securityLog->append(
                "Forensic replay process crashed.");
        }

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

    void masterFinished(
        int exitCode,
        QProcess::ExitStatus status)
    {
        if (!pendingOutput.trimmed().isEmpty()) {
            displayLine(pendingOutput);
            pendingOutput.clear();
        }

        consoleLog->append(
            QString("Master stopped. Exit code: %1")
                .arg(exitCode));

        if (status == QProcess::CrashExit)
            consoleLog->append(
                "Master process ended unexpectedly.");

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

        if (replayProcess->state() != QProcess::NotRunning) {
            replayProcess->terminate();

            if (!replayProcess->waitForFinished(1500))
                replayProcess->kill();
        }

        if (master->state() != QProcess::NotRunning) {
            ::kill(
                static_cast<pid_t>(master->processId()),
                SIGINT);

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
