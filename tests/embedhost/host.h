#ifndef HOST_H
#define HOST_H

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <qt_windows.h>

class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QRadioButton;

// Where qView is supposed to show up
class HostArea : public QWidget
{
    Q_OBJECT

public:
    explicit HostArea(QWidget *parent = nullptr);

    HWND getHandle() const { return reinterpret_cast<HWND>(winId()); }
    void setChild(HWND newChild) { child = newChild; }
    void placeChild();

signals:
    void dropped(const QStringList &files);

protected:
    void paintEvent(QPaintEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;

private:
    HWND child {nullptr};
};

// Starts qView and talks to it, the same way as the real host would
class QViewLink : public QObject
{
    Q_OBJECT

public:
    explicit QViewLink(HostArea *area, QObject *parent = nullptr);
    ~QViewLink() override;

    void start(const QString &program, int mode, const QString &background = {}, const QString &file = {}, bool shouldConnect = true);
    void send(const QJsonObject &command);
    void sendRaw(const QByteArray &data);
    // Returns the id
    int open(const QString &file);
    int clear();
    void disconnectPipe();

    bool isRunning() const { return process && process->state() != QProcess::NotRunning; }
    HWND getHandle() const { return handle; }
    qint64 getProcessId() const { return process ? process->processId() : 0; }
    int getExitCode() const { return exitCode; }
    bool hasCrashed() const { return crashed; }
    QString getPipeName() const { return pipeName; }

    QList<QJsonObject> events;

signals:
    void received(const QJsonObject &event);
    void log(const QString &text);
    void finished();

private:
    void tryToConnect();
    void read();

    HostArea *area;
    QPointer<QProcess> process;
    QPointer<QLocalSocket> socket;
    QTimer connectTimer;
    QByteArray buffer;
    QString pipeName;
    HWND handle {nullptr};
    int lastId {0};
    int exitCode {-1};
    bool crashed {false};
};

class HostWindow : public QWidget
{
    Q_OBJECT

public:
    explicit HostWindow(const QString &program);

    HostArea *getArea() const { return area; }
    QViewLink *getLink() const { return link; }
    QLineEdit *getFocusField() const { return programEdit; }
    QString getProgram() const;
    int getMode() const;
    void appendLog(const QString &text);
    void openFolder(const QString &path);
    void setIsChecking(bool value) { isChecking = value; }

    static bool waitFor(const std::function<bool()> &condition, int timeout = 10000);
    static void wait(int duration);

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    void onReceived(const QJsonObject &event);
    void updateFocusLabel();

    HostArea *area;
    QViewLink *link;
    QLineEdit *programEdit;
    QRadioButton *secondModeButton;
    QListWidget *files;
    QLabel *imageLabel;
    QLabel *focusLabel;
    QPlainTextEdit *logEdit;
    bool isFollowing {false};
    bool isChecking {false};
};

#endif // HOST_H
