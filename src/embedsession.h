#ifndef EMBEDSESSION_H
#define EMBEDSESSION_H

#include <memory>
#include <QColor>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QPointer>
#include <QTimer>

class MainWindow;
class QKeyEvent;
class QLocalServer;
class QLocalSocket;
class QVGraphicsView;
class QWindow;

// Shows images inside a window that belongs to another program, which starts qView like this and
// controls it through a named pipe:
//
//   qView.exe --wid=<window handle> --ipc=<pipe name> [--embed-bg=#RRGGBB] [file]
//
// Everything in here, and every check for isActive() elsewhere, only matters if qView was started
// that way. The protocol is described in docs/embedding.md. When changing it in an incompatible
// way, increase protocolVersion as well as the number in qView.pro.
class EmbedSession : public QObject
{
    Q_OBJECT

public:
    static constexpr int protocolVersion = 1;

    // Has to be called before the application object is created. Returns the exit code if the
    // parameters are there but unusable, otherwise 0.
    static int parseCommandLine();

    static bool isActive() { return options.isActive; }
    static QColor getBackgroundColor() { return options.backgroundColor; }

    // Null unless qView is embedded
    static EmbedSession *getInstance() { return instance; }

    // Background jobs keep a copy of this for as long as they might read an image file
    static std::shared_ptr<int> getFileUseToken() { return fileUseToken; }

    EmbedSession();
    ~EmbedSession() override;

    // Runs until the host doesn't need qView anymore and returns the exit code
    int run();

    void reportOpenWindow();

    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    struct Options
    {
        bool isActive = false;
        quintptr hostHandle = 0;
        QString pipeName;
        QColor backgroundColor;
        int mode = 1;
        QString filePath;
    };

    bool listen();
    bool embedWindow();
    void fillHost();
    bool isHostAlive() const;
    Q_INVOKABLE void checkHost();
    void quit();

    void acceptConnection();
    void readCommands();
    void runCommand(const QJsonObject &command);
    void openFile(const QJsonValue &id, const QString &filePath);
    void clear(const QJsonValue &id);
    void reportClearedIfReleased();

    void onLoadRequested();
    void onFileChanged();
    void onZoomLevelChanged();
    void reportZoom();
    bool reportKey(const QKeyEvent *event);
    void send(const QJsonObject &event);

    static Options options;
    static EmbedSession *instance;
    static std::shared_ptr<int> fileUseToken;

    QLocalServer *server {nullptr};
    QPointer<QLocalSocket> socket;
    QByteArray receivedData;

    QPointer<MainWindow> window;
    QPointer<QVGraphicsView> graphicsView;
    QWindow *hostWindow {nullptr};
    quintptr nativeHandle {0};
    unsigned int hostThreadId {0};
    bool isQuitting {false};

    // The command that's currently being carried out, if any, and the one that the file that's
    // loading right now belongs to. Null if the user went to that file in qView.
    bool isRunningOpenCommand {false};
    bool wasLoadRequested {false};
    QJsonValue openCommandId;
    QJsonValue loadId;

    // What's being displayed, for a host that connects after the fact
    QJsonObject lastFileEvent;

    struct PendingClear
    {
        QJsonValue id;
        std::weak_ptr<int> fileUse;
    };
    QList<PendingClear> pendingClears;

    QTimer connectTimer;
    QTimer hostTimer;
    QTimer clearTimer;
    QTimer zoomTimer;
};

#endif // EMBEDSESSION_H
