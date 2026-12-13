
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
#include <QStringList>
#include <QCloseEvent>
#include <QMessageBox>

#include <signal.h>

class BankingGUI : public QMainWindow
{
    Q_OBJECT

private:
    QProcess *master;

    QTabWidget *tabs;
    QTextEdit *atmLog;
    QTextEdit *ledgerLog;
    QTextEdit *securityLog;
    QTextEdit *consoleLog;

    QPushButton *startButton;
    QPushButton *stopButton;
    QPushButton *lockButton;
    QPushButton *resumeButton;

    QSlider *replaySlider;
    QLabel *replayLabel;

    QStringList events;
    QString pendingOutput;

    QString projectPath;

public:
    BankingGUI(QWidget *parent = nullptr)
        : QMainWindow(parent)
    {
        setWindowTitle("B16 - Banking & ATM Network");
        resize(1050, 700);

        // Project root is one folder above the GUI executable.
        projectPath =
            QDir(QCoreApplication::applicationDirPath())
                .absoluteFilePath("..");

        master = new QProcess(this);
        master->setWorkingDirectory(projectPath);

        createInterface();

        connect(master, &QProcess::readyReadStandardOutput,
                this, &BankingGUI::readMasterOutput);

        connect(master, &QProcess::readyReadStandardError,
                this, &BankingGUI::readMasterError);

        connect(master,
                QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, &BankingGUI::masterFinished);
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
            "font-size: 24px; font-weight: bold; "
            "color: #17365D; padding: 12px;");

        mainLayout->addWidget(heading);

        QLabel *description =
            new QLabel("Operating Systems Lab - Process Management System");

        description->setAlignment(Qt::AlignCenter);
        mainLayout->addWidget(description);

        // System control buttons
        QGroupBox *controls = new QGroupBox("System Controls");
        QHBoxLayout *controlLayout = new QHBoxLayout(controls);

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

        // Main system console
        QGroupBox *consoleGroup = new QGroupBox("Live System Console");
        QVBoxLayout *consoleLayout = new QVBoxLayout(consoleGroup);

        consoleLog = createLogBox();
        consoleLayout->addWidget(consoleLog);

        mainLayout->addWidget(consoleGroup, 2);

        // Event replay controls
        QGroupBox *replayGroup = new QGroupBox("Incident Event Replay");
        QVBoxLayout *replayLayout = new QVBoxLayout(replayGroup);

        replayLabel = new QLabel("No events recorded yet.");

        replaySlider = new QSlider(Qt::Horizontal);
        replaySlider->setRange(0, 0);
        replaySlider->setEnabled(false);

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

private slots:

    void startSystem()
    {
        if (master->state() != QProcess::NotRunning)
            return;

        QString masterPath =
            QDir(projectPath).absoluteFilePath("master");

        if (!QDir(projectPath).exists("master")) {
            QMessageBox::critical(
                this, "Error",
                "Master executable not found.\n"
                "First build your project using make.");
            return;
        }

        consoleLog->append("Starting Banking & ATM Network...");

        master->start(masterPath);

        if (!master->waitForStarted(3000)) {
            consoleLog->append(
                "ERROR: Could not start master process: "
                + master->errorString());

            return;
        }

        startButton->setEnabled(false);
        stopButton->setEnabled(true);
        lockButton->setEnabled(true);
        resumeButton->setEnabled(true);

        consoleLog->append("Master process started successfully.");
    }

    void stopSystem()
    {
        if (master->state() == QProcess::NotRunning)
            return;

        consoleLog->append("Sending shutdown signal to Master...");

        master->write(""); // No input is required.

        ::kill(static_cast<pid_t>(master->processId()), SIGINT);

        if (!master->waitForFinished(3000)) {
            consoleLog->append(
                "Master did not stop in time. Terminating it.");

            master->terminate();

            if (!master->waitForFinished(2000))
                master->kill();
        }
    }

    void lockdown()
    {
        if (master->state() == QProcess::NotRunning)
            return;

        if (::kill(static_cast<pid_t>(master->processId()), SIGUSR1) == 0) {
            consoleLog->append(
                "LOCKDOWN requested: SIGUSR1 sent to Master.");
        } else {
            consoleLog->append("ERROR: Could not send lockdown signal.");
        }
    }

    void resumeBranch()
    {
        if (master->state() == QProcess::NotRunning)
            return;

        if (::kill(static_cast<pid_t>(master->processId()), SIGUSR2) == 0) {
            consoleLog->append(
                "RESUME requested: SIGUSR2 sent to Master.");
        } else {
            consoleLog->append("ERROR: Could not send resume signal.");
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
            QString::fromLocal8Bit(master->readAllStandardError());

        if (!output.trimmed().isEmpty()) {
            consoleLog->append("[ERROR] " + output.trimmed());
            securityLog->append("[ERROR] " + output.trimmed());
        }
    }

    void displayLine(const QString &line)
    {
        if (line.trimmed().isEmpty())
            return;

        consoleLog->append(line);
        addEvent(line);

        if (line.contains("atm", Qt::CaseInsensitive)) {
            atmLog->append(line);
        }
        else if (line.contains("ledger", Qt::CaseInsensitive)) {
            ledgerLog->append(line);
        }
        else {
            // Master and fraud-related messages are shown here.
            securityLog->append(line);
        }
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
            displayLine(pendingOutput);
            pendingOutput.clear();
        }

        consoleLog->append(
            QString("Master stopped. Exit code: %1").arg(exitCode));

        if (status == QProcess::CrashExit)
            consoleLog->append("Master process ended unexpectedly.");

        startButton->setEnabled(true);
        stopButton->setEnabled(false);
        lockButton->setEnabled(false);
        resumeButton->setEnabled(false);
    }

protected:

    void closeEvent(QCloseEvent *event) override
    {
        if (master->state() != QProcess::NotRunning) {
            ::kill(static_cast<pid_t>(master->processId()), SIGINT);
            master->waitForFinished(3000);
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

