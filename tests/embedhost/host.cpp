#include "host.h"
#include "checks.h"

#include <QApplication>
#include <QBoxLayout>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDir>
#include <QDragEnterEvent>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileDialog>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRandomGenerator>
#include <QTime>
#include <algorithm>

HostArea::HostArea(QWidget *parent) : QWidget(parent)
{
    setAttribute(Qt::WA_NativeWindow);
    setAttribute(Qt::WA_DontCreateNativeAncestors);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setAcceptDrops(true);
    setMinimumSize(160, 120);
}

void HostArea::placeChild()
{
    if (!IsWindow(child))
        return;
    RECT rect {};
    GetClientRect(getHandle(), &rect);
    SetWindowPos(child, nullptr, 0, 0, rect.right, rect.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
}

void HostArea::paintEvent(QPaintEvent *)
{
    // A colour that stands out if qView doesn't cover everything
    QPainter painter(this);
    painter.fillRect(rect(), QColor(255, 0, 255));
}

void HostArea::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasUrls())
        event->acceptProposedAction();
}

void HostArea::dropEvent(QDropEvent *event)
{
    QStringList files;
    const auto urls = event->mimeData()->urls();
    for (const QUrl &url : urls)
        files << QDir::toNativeSeparators(url.toLocalFile());
    event->acceptProposedAction();
    emit dropped(files);
}

bool HostArea::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
    if (static_cast<MSG *>(message)->message == WM_SIZE)
        placeChild();
    return QWidget::nativeEvent(eventType, message, result);
}

QViewLink::QViewLink(HostArea *area, QObject *parent) : QObject(parent), area(area)
{
    connectTimer.setInterval(20);
    connect(&connectTimer, &QTimer::timeout, this, &QViewLink::tryToConnect);
}

QViewLink::~QViewLink()
{
    if (process)
    {
        process->disconnect(this);
        process->kill();
        process->waitForFinished(3000);
    }
}

void QViewLink::start(const QString &program, const int mode, const QString &background, const QString &file, const bool shouldConnect)
{
    if (process)
    {
        process->disconnect(this);
        process->kill();
        process->waitForFinished(3000);
        delete process;
    }
    delete socket;
    events.clear();
    buffer.clear();
    handle = nullptr;
    exitCode = -1;
    crashed = false;
    area->setChild(nullptr);

    pipeName = QString("\\\\.\\pipe\\embedhost-%1-%2").arg(QCoreApplication::applicationPid()).arg(QRandomGenerator::global()->generate());
    QStringList arguments {
        QString("--wid=%1").arg(reinterpret_cast<quintptr>(area->getHandle())),
        "--ipc=" + pipeName
    };
    if (mode != 1)
        arguments << QString("--embed-mode=%1").arg(mode);
    if (!background.isEmpty())
        arguments << "--embed-bg=" + background;
    if (!file.isEmpty())
        arguments << file;

    process = new QProcess(this);
    process->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    connect(process, &QProcess::finished, this, [this](const int code, const QProcess::ExitStatus status) {
        exitCode = code;
        crashed = status == QProcess::CrashExit;
        connectTimer.stop();
        handle = nullptr;
        area->setChild(nullptr);
        area->update();
        emit log(QString("qView 已退出，退出码 %1%2").arg(code).arg(crashed ? "（崩溃）" : ""));
        emit finished();
    });
    connect(process, &QProcess::errorOccurred, this, [this](const QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            emit log("启动不了 qView：" + process->errorString());
    });
    process->start(program, arguments);
    if (shouldConnect)
        connectTimer.start();
}

void QViewLink::tryToConnect()
{
    if (!socket)
    {
        socket = new QLocalSocket(this);
        connect(socket, &QLocalSocket::connected, &connectTimer, &QTimer::stop);
        connect(socket, &QLocalSocket::readyRead, this, &QViewLink::read);
    }
    if (socket->state() == QLocalSocket::UnconnectedState)
        socket->connectToServer(pipeName);
}

void QViewLink::read()
{
    buffer += socket->readAll();
    for (qsizetype end = buffer.indexOf('\n'); end != -1; end = buffer.indexOf('\n'))
    {
        const QByteArray line = buffer.left(end);
        buffer.remove(0, end + 1);
        const QJsonObject event = QJsonDocument::fromJson(line).object();
        events << event;
        if (event.value("event") == "ready")
        {
            handle = reinterpret_cast<HWND>(static_cast<quintptr>(event.value("hwnd").toInteger()));
            area->setChild(handle);
            area->placeChild();
        }
        emit log(QString::fromUtf8(line));
        emit received(event);
    }
}

void QViewLink::send(const QJsonObject &command)
{
    sendRaw(QJsonDocument(command).toJson(QJsonDocument::Compact) + '\n');
}

void QViewLink::sendRaw(const QByteArray &data)
{
    if (!socket)
        return;
    socket->write(data);
    socket->flush();
}

int QViewLink::open(const QString &file)
{
    send({{"cmd", "open"}, {"id", ++lastId}, {"file", QDir::toNativeSeparators(file)}});
    return lastId;
}

int QViewLink::clear()
{
    send({{"cmd", "clear"}, {"id", ++lastId}});
    return lastId;
}

void QViewLink::disconnectPipe()
{
    delete socket;
}

HostWindow::HostWindow(const QString &program)
{
    setWindowTitle("qView 嵌入测试宿主");
    resize(1180, 760);

    area = new HostArea(this);
    link = new QViewLink(area, this);
    connect(link, &QViewLink::log, this, &HostWindow::appendLog);
    connect(link, &QViewLink::received, this, &HostWindow::onReceived);
    connect(area, &HostArea::dropped, this, [this](const QStringList &dropped) {
        appendLog("宿主收到了拖放：" + dropped.join("，"));
    });

    programEdit = new QLineEdit(QDir::toNativeSeparators(program));
    programEdit->setPlaceholderText("qView.exe 的位置");
    auto *browseButton = new QPushButton("选择 qView.exe…");
    auto *firstModeButton = new QRadioButton("嵌法 1");
    firstModeButton->setChecked(true);
    secondModeButton = new QRadioButton("嵌法 2");
    auto *startButton = new QPushButton("启动 qView");
    auto *backgroundBox = new QCheckBox("底色用宿主的（--embed-bg）");
    auto *folderButton = new QPushButton("打开文件夹…");
    files = new QListWidget();
    auto *burstButton = new QPushButton("连发 30 条打开");
    auto *clearButton = new QPushButton("清空");
    auto *renameButton = new QPushButton("清空，再把刚才的文件改名又改回");
    auto *quitButton = new QPushButton("让 qView 退出");
    auto *disconnectButton = new QPushButton("只断开管道");
    auto *killButton = new QPushButton("强行结束这个宿主");
    auto *checkButton = new QPushButton("自动检查（一两分钟，期间别动鼠标键盘）");
    imageLabel = new QLabel();
    focusLabel = new QLabel();
    logEdit = new QPlainTextEdit();
    logEdit->setReadOnly(true);
    logEdit->setMaximumBlockCount(5000);

    auto *modeLayout = new QHBoxLayout();
    modeLayout->addWidget(firstModeButton);
    modeLayout->addWidget(secondModeButton);
    modeLayout->addWidget(startButton, 1);
    auto *left = new QVBoxLayout();
    left->addWidget(programEdit);
    left->addWidget(browseButton);
    left->addLayout(modeLayout);
    left->addWidget(backgroundBox);
    left->addWidget(folderButton);
    left->addWidget(files, 1);
    for (QPushButton *button : {burstButton, clearButton, renameButton, quitButton, disconnectButton, killButton, checkButton})
        left->addWidget(button);

    auto *status = new QHBoxLayout();
    status->addWidget(imageLabel, 1);
    status->addWidget(focusLabel);
    auto *right = new QVBoxLayout();
    right->addWidget(area, 3);
    right->addLayout(status);
    right->addWidget(logEdit, 1);

    auto *layout = new QHBoxLayout(this);
    layout->addLayout(left);
    layout->addLayout(right, 1);
    programEdit->setMinimumWidth(270);

    connect(browseButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, "选择 qView.exe", programEdit->text(), "qView.exe (*.exe)");
        if (!path.isEmpty())
            programEdit->setText(QDir::toNativeSeparators(path));
    });
    connect(startButton, &QPushButton::clicked, this, [this, backgroundBox] {
        link->start(getProgram(), getMode(), backgroundBox->isChecked() ? palette().color(QPalette::Window).name() : QString(), files->currentItem() ? files->currentItem()->data(Qt::UserRole).toString() : QString());
    });
    connect(folderButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getExistingDirectory(this, "打开文件夹");
        if (!path.isEmpty())
            openFolder(path);
    });
    connect(files, &QListWidget::currentItemChanged, this, [this](const QListWidgetItem *item) {
        if (item && !isFollowing)
            link->open(item->data(Qt::UserRole).toString());
    });
    connect(burstButton, &QPushButton::clicked, this, [this] {
        for (int i = 0; i < 30 && files->count() > 0; i++)
            files->setCurrentRow((files->currentRow() + 1) % files->count());
    });
    connect(clearButton, &QPushButton::clicked, link, &QViewLink::clear);
    connect(renameButton, &QPushButton::clicked, this, [this] {
        if (!files->currentItem())
            return;
        const QString path = files->currentItem()->data(Qt::UserRole).toString();
        const int id = link->clear();
        const bool isCleared = waitFor([&] {
            return std::any_of(link->events.cbegin(), link->events.cend(), [id](const QJsonObject &event) {
                return event.value("event") == "cleared" && event.value("id") == id;
            });
        });
        const bool isRenamed = QFile::rename(path, path + ".tmp") && QFile::rename(path + ".tmp", path);
        appendLog(QString("%1，%2").arg(isCleared ? "收到 cleared" : "没有收到 cleared", isRenamed ? "改名成功" : "改名失败"));
        link->open(path);
    });
    connect(quitButton, &QPushButton::clicked, this, [this] { link->send({{"cmd", "quit"}}); });
    connect(disconnectButton, &QPushButton::clicked, link, &QViewLink::disconnectPipe);
    connect(killButton, &QPushButton::clicked, this, [] { TerminateProcess(GetCurrentProcess(), 1); });
    connect(checkButton, &QPushButton::clicked, this, [this] {
        Checks(this).run({getMode()}, {});
    });

    auto *focusTimer = new QTimer(this);
    connect(focusTimer, &QTimer::timeout, this, &HostWindow::updateFocusLabel);
    focusTimer->start(100);
}

QString HostWindow::getProgram() const
{
    return QDir::fromNativeSeparators(programEdit->text());
}

int HostWindow::getMode() const
{
    return secondModeButton->isChecked() ? 2 : 1;
}

void HostWindow::appendLog(const QString &text)
{
    logEdit->appendPlainText(QTime::currentTime().toString("HH:mm:ss.zzz  ") + text);
}

bool HostWindow::waitFor(const std::function<bool()> &condition, const int timeout)
{
    // Messages have to be handled all the time because the windows of both programs depend on each other
    QElapsedTimer timer;
    timer.start();
    while (!condition())
    {
        if (timer.elapsed() >= timeout)
            return false;
        wait(5);
    }
    return true;
}

void HostWindow::wait(const int duration)
{
    QEventLoop loop;
    QTimer::singleShot(duration, &loop, &QEventLoop::quit);
    loop.exec();
}

void HostWindow::closeEvent(QCloseEvent *event)
{
    link->send({{"cmd", "quit"}});
    waitFor([this] { return !link->isRunning(); }, 5000);
    QWidget::closeEvent(event);
}

void HostWindow::onReceived(const QJsonObject &event)
{
    const QString name = event.value("event").toString();
    if (name == "file")
    {
        imageLabel->setText(QString("%1 × %2，%3 帧，第 %4 / %5 个")
            .arg(event.value("width").toInt()).arg(event.value("height").toInt()).arg(event.value("frames").toInt())
            .arg(event.value("index").toInt()).arg(event.value("count").toInt()));
        // Only follow if the user went there in qView, otherwise the selection would jump back and forth
        if (event.value("id").isNull())
        {
            isFollowing = true;
            for (int i = 0; i < files->count(); i++)
            {
                if (files->item(i)->data(Qt::UserRole).toString() == event.value("file").toString())
                    files->setCurrentRow(i);
            }
            isFollowing = false;
        }
    }
    else if (name == "error")
    {
        imageLabel->setText("打不开：" + event.value("message").toString());
    }
    else if (name == "zoom")
    {
        setWindowTitle(QString("qView 嵌入测试宿主 — %1%").arg(event.value("percent").toDouble()));
    }
    else if (name == "open-window" && !isChecking)
    {
        QProcess::startDetached(getProgram(), {event.value("file").toString()});
    }
}

void HostWindow::openFolder(const QString &path)
{
    files->clear();
    const auto entries = QDir(path).entryInfoList(QDir::Files, QDir::Name | QDir::LocaleAware);
    for (const QFileInfo &entry : entries)
    {
        auto *item = new QListWidgetItem(entry.fileName(), files);
        item->setData(Qt::UserRole, QDir::toNativeSeparators(entry.absoluteFilePath()));
    }
}

void HostWindow::updateFocusLabel()
{
    const HWND focus = GetFocus();
    focusLabel->setText(
        focus && focus == link->getHandle() ? "键盘焦点：qView" :
        focus && GetAncestor(focus, GA_ROOT) == reinterpret_cast<HWND>(winId()) ? "键盘焦点：宿主" :
        "键盘焦点：别处");
}
