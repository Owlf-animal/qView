#include "embedsession.h"
#include "customcommand.h"
#include "mainwindow.h"
#include "qvapplication.h"

#include <QCommandLineParser>
#include <QDialog>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLocalServer>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QScreen>
#include <QThread>
#include <QWindow>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <ole2.h>
#include <shellapi.h>

#ifndef WM_DPICHANGED_AFTERPARENT
#define WM_DPICHANGED_AFTERPARENT 0x02E3
#endif
#endif

EmbedSession::Options EmbedSession::options;
EmbedSession *EmbedSession::instance = nullptr;
std::shared_ptr<int> EmbedSession::fileUseToken;

namespace
{
    enum ExitCode
    {
        InvalidParameters = 2,
        PipeUnavailable = 3,
        EmbeddingFailed = 4
    };

    // A line this long isn't a command
    constexpr qsizetype maxCommandLength = 1024 * 1024;

#ifdef Q_OS_WIN
    WNDPROC originalWindowProc = nullptr;
    EmbedSession *windowProcSession = nullptr;

    // What Qt has been told about most recently
    HMONITOR knownMonitor = nullptr;
    UINT knownDpi = 0;

    HWND toHwnd(const quintptr handle)
    {
        return reinterpret_cast<HWND>(handle);
    }

    QRect getRectInParent(const HWND hwnd)
    {
        RECT rect {};
        GetWindowRect(hwnd, &rect);
        MapWindowPoints(HWND_DESKTOP, GetAncestor(hwnd, GA_PARENT), reinterpret_cast<POINT *>(&rect), 2);
        return {rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top};
    }

    void setRectInParent(const HWND hwnd, const QRect &rect)
    {
        SetWindowPos(hwnd, nullptr, rect.x(), rect.y(), rect.width(), rect.height(), SWP_NOZORDER | SWP_NOACTIVATE);
    }

    LRESULT CALLBACK embeddedWindowProc(const HWND hwnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
    {
        if (message == WM_DPICHANGED_AFTERPARENT)
        {
            // Qt scales its window along with the DPI. The host is in charge of the size though and
            // has probably adjusted it already, so go back to that. Qt still needs to go through
            // this because it's what makes it update its idea of the scale factor.
            const QRect rect = getRectInParent(hwnd);
            const LRESULT result = CallWindowProcW(originalWindowProc, hwnd, message, wParam, lParam);
            // If nothing has been scaled, change the size for a moment. Otherwise Qt wouldn't notice
            // that the same number of pixels is a different size now.
            const UINT dpi = GetDpiForWindow(hwnd);
            if (knownDpi != dpi && getRectInParent(hwnd) == rect)
                setRectInParent(hwnd, rect.adjusted(0, 0, 1, 0));
            knownDpi = dpi;
            setRectInParent(hwnd, rect);
            return result;
        }
        if (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN || message == WM_MBUTTONDOWN || message == WM_XBUTTONDOWN || message == WM_POINTERDOWN)
        {
            // Child windows don't get the focus by themselves. Qt would take care of that later, but
            // it also tries to bring its window to the foreground, which is the host's business.
            if (GetFocus() != hwnd)
                SetFocus(hwnd);
        }
        if (message == WM_NCDESTROY)
        {
            // Goes away together with the host's window
            const LRESULT result = CallWindowProcW(originalWindowProc, hwnd, message, wParam, lParam);
            if (windowProcSession)
                QMetaObject::invokeMethod(windowProcSession, "checkHost", Qt::QueuedConnection);
            return result;
        }
        return CallWindowProcW(originalWindowProc, hwnd, message, wParam, lParam);
    }
#endif
}

int EmbedSession::parseCommandLine()
{
#ifdef Q_OS_WIN
    // The arguments passed to main aren't Unicode, and there's no application object yet to ask
    QStringList arguments;
    int argumentCount = 0;
    if (LPWSTR *rawArguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount))
    {
        for (int i = 0; i < argumentCount; i++)
            arguments << QString::fromWCharArray(rawArguments[i]);
        LocalFree(rawArguments);
    }

    const QCommandLineOption hostOption("wid", QString(), "handle");
    const QCommandLineOption pipeOption("ipc", QString(), "name");
    const QCommandLineOption backgroundOption("embed-bg", QString(), "color");
    const QCommandLineOption modeOption("embed-mode", QString(), "mode");
    QCommandLineParser parser;
    parser.addOptions({hostOption, pipeOption, backgroundOption, modeOption});
    // Only fails for unknown options and missing values. If qView is being embedded, the former can
    // be ignored and the latter show below, otherwise the regular parser takes care of them.
    parser.parse(arguments);
    if (!parser.isSet(hostOption) && !parser.isSet(pipeOption))
        return 0;

    bool isNumber = false;
    options.hostHandle = static_cast<quintptr>(parser.value(hostOption).toULongLong(&isNumber));
    options.pipeName = parser.value(pipeOption);
    if (!isNumber || !IsWindow(toHwnd(options.hostHandle)) || options.pipeName.isEmpty())
        return InvalidParameters;

    static const QRegularExpression colorRegex("^#[0-9A-Fa-f]{6}$");
    if (colorRegex.match(parser.value(backgroundOption)).hasMatch())
        options.backgroundColor = QColor(parser.value(backgroundOption));
    if (parser.value(modeOption) == "2")
        options.mode = 2;
    options.filePath = parser.positionalArguments().value(0);
    options.isActive = true;
    fileUseToken = std::make_shared<int>(0);
#endif
    return 0;
}

EmbedSession::EmbedSession()
{
    instance = this;

    // Nobody has connected in time
    connectTimer.setSingleShot(true);
    connectTimer.setInterval(15000);
    connect(&connectTimer, &QTimer::timeout, this, &EmbedSession::quit);

    hostTimer.setInterval(1000);
    connect(&hostTimer, &QTimer::timeout, this, &EmbedSession::checkHost);

    clearTimer.setInterval(10);
    connect(&clearTimer, &QTimer::timeout, this, &EmbedSession::reportClearedIfReleased);

    zoomTimer.setSingleShot(true);
    zoomTimer.setInterval(50);
    connect(&zoomTimer, &QTimer::timeout, this, &EmbedSession::reportZoom);
}

EmbedSession::~EmbedSession()
{
#ifdef Q_OS_WIN
    windowProcSession = nullptr;
#endif
    delete window;
    instance = nullptr;
}

int EmbedSession::run()
{
    // The host's window is what counts, but Qt doesn't know about it and would quit as soon as e.g.
    // the options dialog gets closed
    QApplication::setQuitOnLastWindowClosed(false);

    if (!listen())
        return PipeUnavailable;
    if (!embedWindow())
        return EmbeddingFailed;

    connectTimer.start();
    hostTimer.start();
    if (!options.filePath.isEmpty())
        window->openFile(options.filePath);

    // The host may have connected as soon as the pipe existed, but there was no window to tell it about
    connect(server, &QLocalServer::newConnection, this, &EmbedSession::acceptConnection);
    if (server->hasPendingConnections())
        acceptConnection();

    return QApplication::exec();
}

bool EmbedSession::listen()
{
#ifdef Q_OS_WIN
    // If the pipe exists already, listening would succeed nevertheless and the host might end up
    // connecting to the other one
    if (WaitNamedPipeW(qUtf16Printable(options.pipeName), 1) || GetLastError() != ERROR_FILE_NOT_FOUND)
        return false;
#endif

    server = new QLocalServer(this);
    server->setSocketOptions(QLocalServer::UserAccessOption);
    return server->listen(options.pipeName);
}

bool EmbedSession::embedWindow()
{
    window = new MainWindow();
    graphicsView = window->findChild<QVGraphicsView *>();
    connect(graphicsView, &QVGraphicsView::loadRequested, this, &EmbedSession::onLoadRequested);
    connect(graphicsView, &QVGraphicsView::fileChanged, this, &EmbedSession::onFileChanged);
    connect(graphicsView, &QVGraphicsView::zoomLevelChanged, this, &EmbedSession::onZoomLevelChanged);

    window->setAcceptDrops(false);
    graphicsView->setAcceptDrops(false);
    graphicsView->viewport()->setAcceptDrops(false);

    qvApp->installEventFilter(this);

    window->setAttribute(Qt::WA_ShowWithoutActivating);
    window->setWindowFlag(Qt::FramelessWindowHint);

#ifdef Q_OS_WIN
    const HWND host = toHwnd(options.hostHandle);
    hostThreadId = GetWindowThreadProcessId(host, nullptr);

    if (options.mode == 2)
    {
        const QVariant value = QVariant::fromValue(static_cast<WId>(options.hostHandle));
        window->setProperty("_q_embedded_native_parent_handle", value);
        if (window->windowHandle())
            window->windowHandle()->setProperty("_q_embedded_native_parent_handle", value);
    }
    nativeHandle = window->winId();
    if (options.mode == 1)
    {
        hostWindow = QWindow::fromWinId(options.hostHandle);
        if (!hostWindow)
            return false;
        // Qt does this too, but only after changing the parent. That's too late because the window
        // gets activated by then and takes the focus away from the host.
        const LONG_PTR style = GetWindowLongPtrW(toHwnd(nativeHandle), GWL_STYLE);
        SetWindowLongPtrW(toHwnd(nativeHandle), GWL_STYLE, (style & ~static_cast<LONG_PTR>(WS_POPUP)) | WS_CHILD);
        window->windowHandle()->setParent(hostWindow);
        nativeHandle = window->winId();
    }

    const HWND hwnd = toHwnd(nativeHandle);
    if (GetAncestor(hwnd, GA_PARENT) != host)
        return false;

    windowProcSession = this;
    originalWindowProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(embeddedWindowProc)));

    fillHost();
    window->show();
    fillHost();

    // Qt accepts drops for every window it creates and then just ignores them. Without this, the
    // host wouldn't get to see what's being dropped onto the image.
    RevokeDragDrop(hwnd);

    checkHost();
    return !isQuitting;
#else
    return false;
#endif
}

void EmbedSession::fillHost()
{
#ifdef Q_OS_WIN
    RECT rect {};
    GetClientRect(toHwnd(options.hostHandle), &rect);
    setRectInParent(toHwnd(nativeHandle), {0, 0, static_cast<int>(rect.right), static_cast<int>(rect.bottom)});
#endif
}

bool EmbedSession::isHostAlive() const
{
#ifdef Q_OS_WIN
    // Handles get reused, so make sure that it still belongs to the same program
    return
        IsWindow(toHwnd(nativeHandle)) &&
        IsWindow(toHwnd(options.hostHandle)) &&
        GetWindowThreadProcessId(toHwnd(options.hostHandle), nullptr) == hostThreadId;
#else
    return false;
#endif
}

void EmbedSession::checkHost()
{
    if (!isHostAlive())
    {
        quit();
        return;
    }

#ifdef Q_OS_WIN
    // Windows only tells child windows that they're on a different screen if that changes the DPI, and
    // not at all if the host has been there from the beginning
    const HWND hwnd = toHwnd(nativeHandle);
    const HMONITOR monitor = MonitorFromWindow(GetAncestor(hwnd, GA_ROOT), MONITOR_DEFAULTTONEAREST);
    if (knownMonitor != monitor || knownDpi != GetDpiForWindow(hwnd))
    {
        knownMonitor = monitor;
        SendMessageW(hwnd, WM_DPICHANGED_AFTERPARENT, 0, 0);
    }
#endif
}

void EmbedSession::quit()
{
    if (isQuitting)
        return;
    isQuitting = true;

#ifdef Q_OS_WIN
    // Leaving the regular way can take long if a huge image is still being decoded or if a system
    // dialog is open. There's nothing left to save, so don't stay around for that.
    QThread *watchdog = QThread::create([] {
        QThread::sleep(2);
        TerminateProcess(GetCurrentProcess(), 0);
    });
    watchdog->start();
#endif

    QCoreApplication::exit(0);
}

// From the host

void EmbedSession::acceptConnection()
{
    QLocalSocket *newSocket = server->nextPendingConnection();
    if (!newSocket)
        return;
    if (socket)
    {
        newSocket->abort();
        newSocket->deleteLater();
        return;
    }

    connectTimer.stop();
    socket = newSocket;
    connect(socket, &QLocalSocket::readyRead, this, &EmbedSession::readCommands);
    connect(socket, &QLocalSocket::disconnected, this, &EmbedSession::quit);

    // There's just this one. The connection that has been made isn't affected.
    QMetaObject::invokeMethod(server, &QLocalServer::close, Qt::QueuedConnection);

    send({
        {"event", "ready"},
        {"protocol", protocolVersion},
        {"version", QString::number(VERSION, 'f', 1)},
        {"hwnd", static_cast<qint64>(nativeHandle)}
    });
    if (!lastFileEvent.isEmpty())
    {
        send(lastFileEvent);
        reportZoom();
    }

    if (socket->state() != QLocalSocket::ConnectedState)
        quit();
    else
        readCommands();
}

void EmbedSession::readCommands()
{
    receivedData += socket->readAll();

    QList<QJsonObject> commands;
    for (qsizetype end = receivedData.indexOf('\n'); end != -1; end = receivedData.indexOf('\n'))
    {
        const QJsonObject command = QJsonDocument::fromJson(receivedData.left(end)).object();
        receivedData.remove(0, end + 1);
        if (command.contains("cmd"))
            commands << command;
    }
    if (receivedData.size() > maxCommandLength)
        receivedData.clear();

    for (qsizetype i = 0; i < commands.size(); i++)
    {
        // Only the last one of several files counts, so don't bother with the others
        const bool isOpen = commands.at(i).value("cmd") == "open";
        const bool isNextOpen = commands.value(i + 1).value("cmd") == "open";
        if (!isOpen || !isNextOpen)
            runCommand(commands.at(i));
    }
}

void EmbedSession::runCommand(const QJsonObject &command)
{
    if (isQuitting)
        return;

    const QString name = command.value("cmd").toString();
    const QJsonValue id = command.contains("id") ? command.value("id") : QJsonValue(QJsonValue::Null);
    if (name == "open")
    {
        const QString filePath = command.value("file").toString();
        if (!filePath.isEmpty())
            openFile(id, filePath);
    }
    else if (name == "clear")
    {
        clear(id);
    }
    else if (name == "quit")
    {
        quit();
    }
}

void EmbedSession::openFile(const QJsonValue &id, const QString &filePath)
{
    // Qt adds this prefix by itself where it's needed
    QString adjustedPath = QDir::fromNativeSeparators(filePath);
    if (adjustedPath.startsWith("//?/UNC/", Qt::CaseInsensitive))
        adjustedPath = "//" + adjustedPath.mid(8);
    else if (adjustedPath.startsWith("//?/"))
        adjustedPath = adjustedPath.mid(4);

    // The host's files may have changed since the folder was last looked at. Normally qView does
    // this when it isn't the active program anymore, which can't be told here.
    qvApp->invalidateFolderListings();

    isRunningOpenCommand = true;
    wasLoadRequested = false;
    openCommandId = id;
    window->openFile(adjustedPath);
    isRunningOpenCommand = false;

    if (!wasLoadRequested)
    {
        // It's a folder without any images
        lastFileEvent = {
            {"event", "error"},
            {"id", id},
            {"file", filePath},
            {"message", "No images found"}
        };
        send(lastFileEvent);
    }
}

void EmbedSession::clear(const QJsonValue &id)
{
    window->cancelSlideshow();
    graphicsView->closeImage();
    lastFileEvent = {};
    zoomTimer.stop();

    // Whatever was started before now might still have a file open for a moment
    pendingClears.append({id, fileUseToken});
    fileUseToken = std::make_shared<int>(0);
    reportClearedIfReleased();
}

void EmbedSession::reportClearedIfReleased()
{
    while (!pendingClears.isEmpty() && pendingClears.constFirst().fileUse.expired())
        send({{"event", "cleared"}, {"id", pendingClears.takeFirst().id}});

    if (pendingClears.isEmpty())
        clearTimer.stop();
    else if (!clearTimer.isActive())
        clearTimer.start();
}

// To the host

void EmbedSession::onLoadRequested()
{
    wasLoadRequested = true;
    loadId = isRunningOpenCommand ? openCommandId : QJsonValue(QJsonValue::Null);
}

void EmbedSession::onFileChanged()
{
    const auto &details = window->getCurrentFileDetails();
    const QString filePath = QDir::toNativeSeparators(details.fileInfo.absoluteFilePath());
    if (details.errorData.has_value())
    {
        lastFileEvent = {
            {"event", "error"},
            {"id", loadId},
            {"file", filePath},
            {"message", details.errorData->errorString}
        };
    }
    else if (details.isPixmapLoaded)
    {
        const int frameCount = details.isMovieLoaded ? graphicsView->getLoadedMovie().frameCount() : details.frameCount;
        lastFileEvent = {
            {"event", "file"},
            {"id", loadId},
            {"file", filePath},
            {"width", details.baseImageSize.width()},
            {"height", details.baseImageSize.height()},
            {"frames", qMax(1, frameCount)},
            {"index", details.loadedIndexInFolder + 1},
            {"count", details.folderFileInfoList.size()}
        };
        // Always let the host know about this too, even if it's the same as before
        zoomTimer.start();
    }
    else
    {
        // It has been closed
        lastFileEvent = {};
        return;
    }

    send(lastFileEvent);
    loadId = QJsonValue(QJsonValue::Null);
}

void EmbedSession::onZoomLevelChanged()
{
    if (!zoomTimer.isActive())
        zoomTimer.start();
}

void EmbedSession::reportZoom()
{
    if (window->getIsPixmapLoaded())
        send({{"event", "zoom"}, {"percent", qRound64(graphicsView->getZoomLevel() * 10000.0) / 100.0}});
}

void EmbedSession::reportOpenWindow()
{
    if (window->getIsPixmapLoaded())
        send({{"event", "open-window"}, {"file", QDir::toNativeSeparators(window->getCurrentFileDetails().fileInfo.absoluteFilePath())}});
}

bool EmbedSession::reportKey(const QKeyEvent *event)
{
    switch (event->key())
    {
    case 0:
    case Qt::Key_unknown:
    case Qt::Key_Shift:
    case Qt::Key_Control:
    case Qt::Key_Alt:
    case Qt::Key_AltGr:
    case Qt::Key_Meta:
    case Qt::Key_CapsLock:
    case Qt::Key_NumLock:
    case Qt::Key_ScrollLock:
        return false;
    default:
        break;
    }

    // A key that has been assigned to something may still end up here if that isn't available right
    // now, e.g. pausing something that isn't animated. That doesn't make it the host's.
    const auto &actionLibrary = qvApp->getActionManager().getActionLibrary();
    for (const QAction *action : actionLibrary)
    {
        if (action->isVisible() && ActionManager::wouldTriggerAction(event, action->shortcuts()))
            return false;
    }
    const auto customCommands = qvApp->getSettingsManager().getSetting(CustomCommand::settingKey).toList();
    for (const QVariant &value : customCommands)
    {
        if (ActionManager::wouldTriggerAction(event, ShortcutManager::stringListToKeySequenceList(CustomCommand::fromVariant(value).shortcuts)))
            return false;
    }

    // Qt has a separate name for Shift+Tab, but Shift is listed among the modifiers already
    const int key = event->key() == Qt::Key_Backtab ? Qt::Key_Tab : event->key();
    QJsonArray modifiers;
    if (event->modifiers().testFlag(Qt::ControlModifier))
        modifiers << "ctrl";
    if (event->modifiers().testFlag(Qt::ShiftModifier))
        modifiers << "shift";
    if (event->modifiers().testFlag(Qt::AltModifier))
        modifiers << "alt";
    send({{"event", "key"}, {"key", QKeySequence(key).toString(QKeySequence::PortableText)}, {"mods", modifiers}});
    return true;
}

void EmbedSession::send(const QJsonObject &event)
{
    if (!socket || isQuitting)
        return;

    socket->write(QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n');
    socket->flush();
}

bool EmbedSession::eventFilter(QObject *watched, QEvent *event)
{
    switch (event->type())
    {
    case QEvent::KeyPress:
    {
        // Shortcuts have had their chance already. What the window gets is what the view didn't want,
        // except for Tab which would never get there.
        const auto *keyEvent = static_cast<QKeyEvent *>(event);
        const bool isTab = keyEvent->key() == Qt::Key_Tab || keyEvent->key() == Qt::Key_Backtab;
        if ((watched == window || (watched == graphicsView && isTab)) && reportKey(keyEvent))
            return true;
        break;
    }
    case QEvent::Show:
    {
        // Qt would center dialogs as if the host's window was in the corner of the screen
        auto *dialog = qobject_cast<QDialog *>(watched);
        if (dialog && window && !event->spontaneous() && !dialog->testAttribute(Qt::WA_Moved))
        {
            const QPoint center = window->mapToGlobal(window->rect().center());
            const QScreen *screen = QGuiApplication::screenAt(center);
            QRect rect({}, dialog->size());
            rect.moveCenter(center);
            if (screen)
            {
                const QRect available = screen->availableGeometry();
                rect.moveLeft(qMax(available.left(), qMin(rect.left(), available.right() - rect.width())));
                rect.moveTop(qMax(available.top() + 32, qMin(rect.top(), available.bottom() - rect.height())));
            }
            dialog->move(rect.topLeft());
        }
        break;
    }
    case QEvent::Close:
        if (watched == window)
            quit();
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}
