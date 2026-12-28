#include "checks.h"
#include "host.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QLineEdit>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPainter>
#include <QProcess>
#include <QScreen>
#include <QSet>
#include <QSettings>
#include <QSysInfo>
#include <QTemporaryDir>
#include <algorithm>

namespace
{
    const QColor sampleColor(40, 140, 200);
    const QColor sampleLeftColor(230, 120, 30);
    const QColor sampleRightColor(60, 160, 60);
    const QColor hostColor(255, 0, 255);
    const QString background = "#123456";

    bool isSimilar(const QColor &a, const QColor &b, const int tolerance = 14)
    {
        return qAbs(a.red() - b.red()) <= tolerance && qAbs(a.green() - b.green()) <= tolerance && qAbs(a.blue() - b.blue()) <= tolerance;
    }

    QString toString(const QJsonObject &object)
    {
        return object.isEmpty() ? QString("没有收到") : QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
    }

    bool isProcessRunning(const qint64 processId)
    {
        const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(processId));
        if (!process)
            return false;
        const bool isRunning = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
        CloseHandle(process);
        return isRunning;
    }

    void sendKey(const WORD virtualKey, const bool isDown)
    {
        INPUT input {};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = virtualKey;
        input.ki.wScan = static_cast<WORD>(MapVirtualKeyW(virtualKey, MAPVK_VK_TO_VSC));
        const bool isExtended = (virtualKey >= VK_PRIOR && virtualKey <= VK_DOWN) || virtualKey == VK_DELETE || virtualKey == VK_INSERT;
        input.ki.dwFlags = (isDown ? 0 : KEYEVENTF_KEYUP) | (isExtended ? KEYEVENTF_EXTENDEDKEY : 0);
        SendInput(1, &input, sizeof(INPUT));
    }

    void sendModifiers(const QStringList &modifiers, const bool isDown)
    {
        if (modifiers.contains("ctrl"))
            sendKey(VK_CONTROL, isDown);
        if (modifiers.contains("shift"))
            sendKey(VK_SHIFT, isDown);
        if (modifiers.contains("alt"))
            sendKey(VK_MENU, isDown);
    }

    void sendMouse(const DWORD flags)
    {
        INPUT input {};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = flags;
        SendInput(1, &input, sizeof(INPUT));
    }
}

Checks::Checks(HostWindow *window) : window(window), link(window->getLink())
{
}

Checks::~Checks()
{
}

int Checks::run(const QList<int> &modes, const QStringList &skippedFormats)
{
    window->setIsChecking(true);
    lines.clear();
    failureCount = 0;

    lines << QString("%1，屏幕 %2 个，缩放 %3%").arg(QSysInfo::prettyProductName()).arg(QGuiApplication::screens().size()).arg(window->devicePixelRatio() * 100);
    lines << QDir::toNativeSeparators(window->getProgram());

    directory = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/嵌入 测试-XXXXXX");
    const auto samples = QDir(":/samples").entryInfoList(QDir::Files);
    QDir(directory->path()).mkdir("图片");
    for (const QFileInfo &sample : samples)
    {
        QFile::copy(sample.filePath(), getPath(sample.fileName()));
        QFile::setPermissions(getPath(sample.fileName()), QFile::ReadOwner | QFile::WriteOwner);
    }

    const auto oldSettings = getSettings();

    checkVersionInfo();
    for (const int value : modes)
    {
        mode = value;
        lines << QString() << QString("【嵌法 %1】").arg(mode);
        checkBadParameters();
        checkStart();
        if (link->getHandle())
        {
            checkProtocol();
            checkFormats(skippedFormats);
            checkBurst();
            checkBrokenFile();
            checkResizing();
            checkNavigation();
            checkKeys();
            checkHostActions();
            checkClear();
            checkMissingWindow();
        }
        checkExits();
    }

    lines << QString();
    const auto newSettings = getSettings();
    QStringList changes;
    for (const QString &key : QSet<QString>(oldSettings.keyBegin(), oldSettings.keyEnd()) + QSet<QString>(newSettings.keyBegin(), newSettings.keyEnd()))
    {
        if (oldSettings.value(key) != newSettings.value(key))
            changes << key;
    }
    check(changes.isEmpty(), "12 内嵌用过以后，设置没有变（窗口位置、最近打开、欢迎窗口等）", changes.join("，"));
    checkStandaloneStart();

    lines << QString() << (failureCount == 0 ? QString("全部通过") : QString("%1 项没通过").arg(failureCount));
    window->appendLog("\n" + getReport());
    window->setIsChecking(false);
    return failureCount;
}

void Checks::report(const QString &result, const QString &name, const QString &detail)
{
    lines << QString("[%1] %2%3").arg(result, name, detail.isEmpty() ? QString() : "  —— " + detail);
    window->appendLog(lines.constLast());
}

bool Checks::check(const bool passed, const QString &name, const QString &detail)
{
    if (!passed)
        failureCount++;
    report(passed ? "通过" : "没过", name, passed ? QString() : detail);
    return passed;
}

void Checks::checkVersionInfo()
{
    const std::wstring path = QDir::toNativeSeparators(window->getProgram()).toStdWString();
    QByteArray data(static_cast<qsizetype>(GetFileVersionInfoSizeW(path.c_str(), nullptr)), 0);
    QString comments;
    if (!data.isEmpty() && GetFileVersionInfoW(path.c_str(), 0, static_cast<DWORD>(data.size()), data.data()))
    {
        struct Translation { WORD language; WORD codePage; } *translation = nullptr;
        UINT size = 0;
        if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<LPVOID *>(&translation), &size) && size >= sizeof(Translation))
        {
            const QString key = QString("\\StringFileInfo\\%1%2\\Comments").arg(translation->language, 4, 16, QChar('0')).arg(translation->codePage, 4, 16, QChar('0'));
            wchar_t *value = nullptr;
            if (VerQueryValueW(data.data(), key.toStdWString().c_str(), reinterpret_cast<LPVOID *>(&value), &size) && value)
                comments = QString::fromWCharArray(value);
        }
    }
    check(comments == "embed-protocol=1", "六 版本信息里有 embed-protocol=1", "读到的是「" + comments + "」");
}

void Checks::checkBadParameters()
{
    const QString hostArgument = QString("--wid=%1").arg(reinterpret_cast<quintptr>(window->getArea()->getHandle()));
    const QString pipeName = "\\\\.\\pipe\\embedhost-taken-" + QString::number(QCoreApplication::applicationPid());
    QLocalServer takenServer;
    takenServer.listen(pipeName);

    const QList<QPair<QString, QStringList>> cases {
        {"只给 --wid", {hostArgument}},
        {"只给 --ipc", {"--ipc=" + pipeName + "-free"}},
        {"窗口句柄无效", {"--wid=4294967280", "--ipc=" + pipeName + "-free"}},
        {"窗口句柄不是数字", {"--wid=abc", "--ipc=" + pipeName + "-free"}},
        {"管道名已经有人用了", {hostArgument, "--ipc=" + pipeName}}
    };
    for (const auto &[name, arguments] : cases)
    {
        QProcess process;
        process.start(window->getProgram(), arguments);
        QStringList windows;
        const bool isFinished = HostWindow::waitFor([&] {
            windows += getVisibleWindows(process.processId());
            return process.state() == QProcess::NotRunning;
        });
        if (!isFinished)
            process.kill();
        check(isFinished && windows.isEmpty() && process.exitStatus() == QProcess::NormalExit && process.exitCode() != 0,
            QString("一 %1：直接退出，不弹框，退出码不是 0").arg(name),
            QString("退出码 %1，窗口 %2").arg(process.exitCode()).arg(windows.join("，")));
        process.waitForFinished(3000);
    }
}

bool Checks::startAndWait(const QString &backgroundColor, const QString &file)
{
    link->start(window->getProgram(), mode, backgroundColor, file);
    return HostWindow::waitFor([this] { return link->getHandle() || !link->isRunning(); }, 20000) && link->getHandle();
}

void Checks::checkStart()
{
    window->activateWindow();
    window->getFocusField()->setFocus();
    HostWindow::wait(300);
    const HWND oldFocus = GetFocus();
    const HWND oldForeground = GetForegroundWindow();

    link->start(window->getProgram(), mode, background);
    QStringList windows;
    HostWindow::waitFor([&] {
        windows += getVisibleWindows(link->getProcessId());
        return link->getHandle() || !link->isRunning();
    }, 20000);
    if (!check(link->getHandle(), "2 内嵌启动，连上管道"))
        return;

    const QJsonObject ready = link->events.constFirst();
    check(ready.value("event") == "ready" && ready.value("protocol") == 1 && ready.value("version") == "8.0", "四 第一条是 ready", toString(ready));

    const HWND handle = link->getHandle();
    const auto style = static_cast<DWORD>(GetWindowLongPtrW(handle, GWL_STYLE));
    check(GetAncestor(handle, GA_PARENT) == window->getArea()->getHandle() && (style & WS_CHILD) && !(style & (WS_CAPTION | WS_THICKFRAME | WS_SYSMENU)),
        "2 是宿主的子窗口，没有标题栏和边框", QString("样式 %1").arg(style, 8, 16));
    check(windows.isEmpty(), "2 启动时没有闪出单独的窗口，任务栏里没有它", windows.join("，"));
    check(waitForColor(0.5, 0.5, QColor(background)), "一 --embed-bg 的底色", getColor(0.5, 0.5).name());

    open(getPath("photo.jpg"));
    // Also while something like the title might only be shown for a moment
    QColor unexpectedColor;
    for (int i = 0; i < 10; i++)
    {
        HostWindow::wait(30);
        const QImage image = grab();
        for (int y = 0; y < qMin(60, image.height()) && i > 5; y++)
        {
            for (int x = 0; x < image.width(); x++)
            {
                // The edges between the areas of the image are mixtures of the colours
                const QColor color = image.pixelColor(x, y);
                const bool isUniform = x > 1 && isSimilar(color, image.pixelColor(x - 2, y), 3);
                if (isUniform && !isSimilar(color, QColor(background)) && !isSimilar(color, sampleColor) && !isSimilar(color, sampleLeftColor) && !isSimilar(color, sampleRightColor))
                    unexpectedColor = color;
            }
        }
    }
    check(!unexpectedColor.isValid(), "2 上边只有图和底色，没有菜单栏和标题", unexpectedColor.name());
    check(GetFocus() == oldFocus && GetForegroundWindow() == oldForeground, "2 启动和换图以后，键盘焦点还在宿主里",
        QString("焦点 %1 → %2，前台 %3 → %4，qView %5").arg(quintptr(oldFocus), 0, 16).arg(quintptr(GetFocus()), 0, 16)
            .arg(quintptr(oldForeground), 0, 16).arg(quintptr(GetForegroundWindow()), 0, 16).arg(quintptr(handle), 0, 16));
    check(getVisibleWindows(link->getProcessId()).isEmpty(), "2 换图以后也没有别的窗口");
    check(!GetPropW(handle, L"OleDropTargetInterface"), "二 拖放留给宿主（qView 没有登记成拖放目标）");
}

void Checks::checkProtocol()
{
    qsizetype start = link->events.size();
    link->sendRaw("这不是 JSON\n{\"cmd\":\"no-such-command\"}\n[1,2]\n\n{\"cmd\":\"open\"}\n");
    HostWindow::wait(200);
    check(link->isRunning() && link->events.size() == start, "四 看不懂的行直接忽略");

    // In pieces, in the middle of a character too
    const QByteArray line = QJsonDocument(QJsonObject {{"cmd", "open"}, {"id", 5001}, {"file", getPath("transparent.png")}}).toJson(QJsonDocument::Compact) + '\n';
    for (qsizetype i = 0; i < line.size(); i += 7)
    {
        link->sendRaw(line.mid(i, 7));
        HostWindow::wait(5);
    }
    const QJsonObject event = waitForEvent("file", start);
    check(event.value("id") == 5001, "四 一条命令分好几次收到", toString(event));

    start = link->events.size();
    const auto toLine = [this](const int id, const QString &name) {
        return QJsonDocument(QJsonObject {{"cmd", "open"}, {"id", id}, {"file", getPath(name)}}).toJson(QJsonDocument::Compact) + '\n';
    };
    link->sendRaw(toLine(5002, "photo.jpg") + "{\"cmd\":\"clear\",\"id\":5003}\n" + toLine(5004, "transparent.png"));
    HostWindow::waitFor([&] { return countEvents("file", start) > 0 && countEvents("cleared", start) > 0; });
    HostWindow::wait(200);
    check(countEvents("file", start) == 1 && waitForEvent("file", start).value("id") == 5004 && waitForEvent("cleared", start).value("id") == 5003,
        "四 一次收到好几条命令");

    QLocalSocket second;
    second.connectToServer(link->getPipeName());
    check(!second.waitForConnected(1000), "四 只接一个连接");

    start = link->events.size();
    open(getPath("photo.jpg"));
    const QJsonObject zoom = waitForEvent("zoom", start);
    check(zoom.value("percent").toDouble() > 0, "四 换图以后报缩放", toString(zoom));

    // The same file again, after it has changed
    const QString path = getPath("changing.png");
    QImage image(120, 90, QImage::Format_RGB32);
    image.fill(sampleColor);
    image.save(path);
    const QJsonObject before = open(path);
    QImage biggerImage(240, 150, QImage::Format_RGB32);
    biggerImage.fill(sampleRightColor);
    biggerImage.save(path);
    const QJsonObject after = open(path);
    check(before.value("width") == 120 && after.value("width") == 240 && waitForColor(0.5, 0.5, sampleRightColor), "四 文件改过以后再打开一次，会重新读", toString(after));
    QFile::remove(path);
}

void Checks::checkFormats(const QStringList &skippedFormats)
{
    const QList<QPair<QString, int>> samples {
        {"photo.jpg", 1}, {"transparent.png", 1}, {"vector.svg", 1}, {"animated.gif", 4}, {"pages.tif", 3},
        {"photo.psd", 1}, {"photo.webp", 1}, {"photo.heic", 1}, {"photo.avif", 1}, {"photo.exr", 1}
    };
    for (const auto &[name, frames] : samples)
    {
        if (skippedFormats.contains(QFileInfo(name).suffix()))
        {
            report("没试", "4 打开 " + name, "按参数跳过");
            continue;
        }
        const QJsonObject event = open(getPath(name));
        const bool isReported = event.value("event") == "file" && event.value("width") == 300 && event.value("height") == 200 && event.value("frames") == frames;
        const bool isShown = isReported && waitForColor(0.5, 0.5, sampleColor);
        check(isShown, "4 打开 " + name, toString(event) + "，中间的颜色 " + getColor(0.5, 0.5).name());
    }

    QString longFolder = directory->path();
    while (longFolder.size() < 300)
        longFolder += "/很长很长的文件夹名字-0123456789-0123456789-0123456789";
    QDir().mkpath(longFolder);
    QStringList paths;
    for (const QString &name : {QString("中文 名字.jpg"), QString("a#b.jpg"), QString("100%.jpg"), QString("%41%20x.jpg"), QString("&'(),;=[]{}~`!@$^+.jpg"), QString("表情😀.jpg")})
        paths << getPath(name);
    paths << longFolder + "/很深.jpg";
    for (const QString &path : std::as_const(paths))
    {
        const bool isCopied = QFile::exists(path) || QFile::copy(":/samples/photo.jpg", path);
        const QJsonObject event = open(path);
        check(isCopied && event.value("event") == "file" && event.value("file").toString() == QDir::toNativeSeparators(path),
            QString("4 文件名「%1」（路径 %2 个字）").arg(QFileInfo(path).fileName()).arg(path.size()), toString(event));
        link->clear();
        HostWindow::wait(50);
    }

    const QString prefixedPath = "\\\\?\\" + QDir::toNativeSeparators(paths.constLast());
    const QJsonObject prefixed = open(prefixedPath);
    check(prefixed.value("event") == "file", "4 带 \\\\?\\ 前缀的长路径", toString(prefixed));
}

void Checks::checkBurst()
{
    QStringList paths;
    for (int i = 0; i < 30; i++)
    {
        QImage image(200 + i, 100, QImage::Format_RGB32);
        image.fill(sampleColor);
        paths << getPath(QString("连发/%1.png").arg(i, 2, 10, QChar('0')));
        QDir().mkpath(QFileInfo(paths.constLast()).path());
        image.save(paths.constLast());
    }

    // Once all at the same time, and once at the pace of somebody holding down a key
    for (const int delay : {0, 15})
    {
        const qsizetype start = link->events.size();
        QStringList windows;
        int id = 0;
        for (const QString &path : std::as_const(paths))
        {
            id = link->open(path);
            windows += getVisibleWindows(link->getProcessId());
            if (delay)
                HostWindow::wait(delay);
        }
        const bool isReported = HostWindow::waitFor([&] {
            return std::any_of(link->events.cbegin() + start, link->events.cend(), [id](const QJsonObject &event) { return event.value("id") == id; });
        });
        for (int i = 0; i < 20; i++)
        {
            HostWindow::wait(25);
            windows += getVisibleWindows(link->getProcessId());
        }
        QJsonObject lastFile;
        bool isInOrder = true;
        for (const QJsonObject &event : link->events.mid(start))
        {
            if (event.value("event") != "file")
                continue;
            isInOrder = isInOrder && event.value("id").toInt() > lastFile.value("id").toInt();
            lastFile = event;
        }
        check(isReported && isInOrder && windows.isEmpty() && lastFile.value("id") == id && lastFile.value("width") == 229,
            QString("3 连发 30 条 open（间隔 %1 毫秒）：停在最后一张，没有闪出窗口").arg(delay), toString(lastFile) + windows.join("，"));
    }
}

void Checks::checkBrokenFile()
{
    const QJsonObject broken = open(getPath("broken.jpg"));
    check(broken.value("event") == "error" && !broken.value("message").toString().isEmpty() && broken.value("file").toString() == getPath("broken.jpg"),
        "5 损坏的图片报 error", toString(broken));

    HostWindow::wait(300);
    const QImage image = grab();
    bool isUniform = !image.isNull();
    for (int y = 0; y < image.height() && isUniform; y++)
    {
        for (int x = 0; x < image.width() && isUniform; x++)
            isUniform = isSimilar(image.pixelColor(x, y), QColor(background), 3);
    }
    check(isUniform, "5 不画报错的文字");
    check(getVisibleWindows(link->getProcessId()).isEmpty(), "5 不弹框", getVisibleWindows(link->getProcessId()).join("，"));

    const QJsonObject missing = open(getPath("不存在.jpg"));
    check(missing.value("event") == "error", "5 不存在的文件报 error", toString(missing));

    QDir(directory->path()).mkdir("空文件夹");
    const QJsonObject empty = open(directory->path() + "/空文件夹");
    check(empty.value("event") == "error", "5 空文件夹报 error", toString(empty));

    const QJsonObject good = open(getPath("photo.jpg"));
    check(good.value("event") == "file" && waitForColor(0.5, 0.5, sampleColor), "5 接着开一张好的", toString(good));
}

void Checks::checkResizing()
{
    open(getPath("photo.jpg"));
    const HWND handle = link->getHandle();
    const QSize oldSize = window->size();
    bool isAlwaysCovered = true;
    for (int i = 0; i < 40; i++)
    {
        window->resize(oldSize - QSize((i * 37) % 300, (i * 23) % 200));
        HostWindow::wait(10);
        RECT parentRect {};
        RECT childRect {};
        GetWindowRect(window->getArea()->getHandle(), &parentRect);
        GetWindowRect(handle, &childRect);
        isAlwaysCovered = isAlwaysCovered && EqualRect(&parentRect, &childRect);
    }
    check(isAlwaysCovered, "6 反复改 40 次大小，qView 一直和宿主那块一样大");

    // Zoom to fit is the default, so the image reaches two opposite edges and is centered
    HostWindow::wait(300);
    const bool isFitted = isSimilar(getColor(0.5, 0.5), sampleColor) && !isSimilar(getColor(0.002, 0.004), hostColor) && !isSimilar(getColor(0.997, 0.995), hostColor);
    check(isFitted, "6 改完以后图还在中间，边上没有漏出宿主的颜色", getColor(0.5, 0.5).name());
    window->resize(oldSize);
    HostWindow::wait(200);

    // This is what Windows sends when moving to a screen with another scale factor. It isn't really
    // another one here, but at least the size has to stay the way it is.
    RECT parentRect {};
    RECT childRect {};
    SendMessageW(handle, 0x02E3 /* WM_DPICHANGED_AFTERPARENT */, 0, 0);
    HostWindow::wait(200);
    GetWindowRect(window->getArea()->getHandle(), &parentRect);
    GetWindowRect(handle, &childRect);
    check(EqualRect(&parentRect, &childRect) && waitForColor(0.5, 0.5, sampleColor), "7 收到换屏的消息以后，大小不变（只模拟了消息，两块屏要自己拖一下）");
}

void Checks::checkNavigation()
{
    const int id = open(getPath("pages.tif")).value("id").toInt();
    check(ensureFocus(), "二 鼠标点到图上，焦点到 qView");
    const HWND root = reinterpret_cast<HWND>(window->winId());
    check(GetForegroundWindow() == root, "二 点图以后，前台还是宿主的窗口",
        QString("前台 %1，宿主 %2，qView %3").arg(quintptr(GetForegroundWindow()), 0, 16).arg(quintptr(root), 0, 16).arg(quintptr(link->getHandle()), 0, 16));

    qsizetype start = link->events.size();
    press(VK_RIGHT);
    QJsonObject event = waitForEvent("file", start, 5000);
    check(!event.isEmpty() && event.value("id").isNull() && event.contains("id"), "8 按右方向键翻到下一张：id 是 null（改过快捷键的话这条不算）", toString(event));
    const int index = event.value("index").toInt();

    start = link->events.size();
    press(VK_LEFT);
    event = waitForEvent("file", start, 5000);
    check(event.contains("id") && event.value("id").isNull() && event.value("index").toInt() == index - 1 && event.value("file").toString() == getPath("pages.tif"),
        "8 按左方向键翻回来，index 和 count 对得上", toString(event));

    start = link->events.size();
    event = open(getPath("photo.jpg"));
    check(event.value("id").toInt() > id, "8 接着再用命令打开，id 又是命令的", toString(event));

    start = link->events.size();
    press(VK_OEM_PLUS, {"ctrl"});
    event = waitForEvent("zoom", start, 5000);
    check(event.value("percent").toDouble() > 0, "四 按 Ctrl 加号放大，报 zoom", toString(event));
}

void Checks::checkKeys()
{
    open(getPath("photo.jpg"));
    if (!check(ensureFocus(), "四 键盘焦点在 qView 里"))
        return;

    struct Case { quint16 virtualKey; QStringList modifiers; QString name; };
    const QList<Case> cases {
        {VK_ESCAPE, {}, "Esc"}, {VK_TAB, {}, "Tab"}, {VK_TAB, {"shift"}, "Tab"}, {VK_TAB, {"ctrl"}, "Tab"}, {'Q', {}, "Q"}, {'5', {}, "5"},
        {VK_F6, {}, "F6"}, {VK_F1, {}, "F1"}, {'K', {"ctrl"}, "K"}, {'K', {"ctrl", "shift"}, "K"}, {VK_F9, {"alt"}, "F9"},
        {VK_PRIOR, {}, "PgUp"}, {VK_RETURN, {}, "Return"}, {VK_SPACE, {}, "Space"}
    };
    for (const Case &item : cases)
    {
        const qsizetype start = link->events.size();
        press(item.virtualKey, item.modifiers);
        const QJsonObject event = waitForKey(item.name, start);
        QStringList modifiers;
        const auto values = event.value("mods").toArray();
        for (const QJsonValue &value : values)
            modifiers << value.toString();
        check(event.value("key").toString() == item.name && event.value("mods").isArray() && modifiers == item.modifiers && countEvents("key", start) == 1,
            QString("四 %1 报给宿主").arg((item.modifiers + QStringList {item.name}).join('+')), toString(event));
    }

    // P pauses an animation, so it's taken even though this image isn't one
    const qsizetype start = link->events.size();
    press('P');
    press('Z');
    press('Z');
    HostWindow::wait(300);
    check(countEvents("key", start) == 0, "四 qView 自己有用的键（P、Z）不报", toString(waitForEvent("key", start, 0)));
    check(GetFocus() == link->getHandle(), "四 按过 Tab 以后焦点没有跑掉");
}

void Checks::checkHostActions()
{
    open(getPath("photo.jpg"));
    ensureFocus();

    qsizetype start = link->events.size();
    press(VK_F11);
    QJsonObject event = waitForEvent("open-window", start, 5000);
    check(event.value("file").toString() == getPath("photo.jpg"), "9 按 F11 报 open-window", toString(event));

    start = link->events.size();
    click({0.5, 0.5}, 2);
    event = waitForEvent("open-window", start, 5000);
    check(event.value("file").toString() == getPath("photo.jpg"), "9 双击报 open-window", toString(event));

    RECT parentRect {};
    RECT childRect {};
    GetWindowRect(window->getArea()->getHandle(), &parentRect);
    GetWindowRect(link->getHandle(), &childRect);
    check(EqualRect(&parentRect, &childRect), "9 没有全屏");

    const QPoint oldPosition = window->pos();
    drag({"ctrl"});
    GetWindowRect(link->getHandle(), &childRect);
    check(window->pos() == oldPosition && EqualRect(&parentRect, &childRect), "9 按住 Ctrl 拖动，宿主窗口和图的位置都不动");

    // Everything that would open, close, rename or delete something
    struct Case { quint16 virtualKey; QStringList modifiers; QString name; };
    const QList<Case> cases {
        {'O', {"ctrl"}, "O"}, {'O', {"ctrl", "shift"}, "O"}, {'V', {"ctrl"}, "V"}, {'W', {"ctrl"}, "W"}, {'Q', {"ctrl"}, "Q"},
        {'Z', {"ctrl"}, "Z"}, {VK_F2, {}, "F2"}, {'R', {"ctrl"}, "R"}, {VK_DELETE, {}, "Del"}, {VK_DELETE, {"shift"}, "Del"}
    };
    ensureFocus();
    for (const Case &item : cases)
    {
        start = link->events.size();
        press(item.virtualKey, item.modifiers);
        event = waitForKey(item.name, start);
        check(!event.isEmpty() && link->isRunning() && getVisibleWindows(link->getProcessId()).isEmpty(),
            QString("三 停用的 %1 没有反应，报给宿主").arg((item.modifiers + QStringList {item.name}).join('+')), toString(event) + getVisibleWindows(link->getProcessId()).join("，"));
    }
    check(QFile::exists(getPath("photo.jpg")), "三 图片文件还在");
}

void Checks::checkClear()
{
    for (const QString &name : {QString("animated.gif"), QString("pages.tif"), QString("vector.svg"), QString("photo.jpg")})
    {
        const QString path = getPath("清空-" + name);
        QFile::copy(":/samples/" + name, path);
        QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
        open(path);
        const qsizetype start = link->events.size();
        const int id = link->clear();
        const QJsonObject event = waitForEvent("cleared", start);
        // DELETE access without sharing fails if anybody else has the file open
        const HANDLE file = CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()), DELETE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        const bool isReleased = file != INVALID_HANDLE_VALUE;
        if (isReleased)
            CloseHandle(file);
        const bool isRemoved = QFile::rename(path, path + ".tmp") && QFile::remove(path + ".tmp");
        HostWindow::wait(100);
        const bool isEmpty = waitForColor(0.5, 0.5, QColor(background));
        check(event.value("id") == id && isReleased && isRemoved && countEvents("file", start) == 0 && isEmpty,
            QString("10 clear 以后能马上改名、删除（%1）").arg(name),
            QString("%1，文件%2放开，改名删除%3，多报 %4 条，现在的颜色 %5").arg(toString(event), isReleased ? "已" : "没有", isRemoved ? "成功" : "失败")
                .arg(countEvents("file", start)).arg(getColor(0.5, 0.5).name()));
    }

    // Before it has even been loaded
    const qsizetype start = link->events.size();
    link->open(getPath("photo.jpg"));
    link->clear();
    waitForEvent("cleared", start);
    HostWindow::wait(300);
    check(countEvents("file", start) == 0 && countEvents("cleared", start) == 1, "10 还没读完就 clear：不再报那个文件");

    // The folder can be moved away as well
    const QString folder = QString("要改名的 %1").arg(mode);
    QDir(directory->path()).mkdir(folder);
    QFile::copy(":/samples/animated.gif", directory->path() + "/" + folder + "/a.gif");
    open(directory->path() + "/" + folder + "/a.gif");
    const qsizetype folderStart = link->events.size();
    link->clear();
    waitForEvent("cleared", folderStart);
    check(QDir(directory->path()).rename(folder, folder + " 改好了"), "10 clear 以后，图所在的文件夹也能改名");
}

void Checks::checkMissingWindow()
{
    // qView's window could get closed or destroyed on its own
    PostMessageW(link->getHandle(), WM_CLOSE, 0, 0);
    check(HostWindow::waitFor([this] { return !link->isRunning(); }) && !link->hasCrashed(), "五 子窗口被关掉：进程退出");
}

void Checks::checkExits()
{
    QElapsedTimer timer;

    startAndWait(background, getPath("animated.gif"));
    const QJsonObject event = waitForEvent("file", 0);
    check(event.contains("id") && event.value("id").isNull(), "一 启动时带的文件：报 file，id 是 null", toString(event));
    timer.start();
    link->send({{"cmd", "quit"}});
    check(HostWindow::waitFor([this] { return !link->isRunning(); }, 5000) && !link->hasCrashed() && link->getExitCode() == 0,
        QString("11 quit（%1 毫秒）").arg(timer.elapsed()), QString("退出码 %1").arg(link->getExitCode()));

    startAndWait(background, getPath("photo.jpg"));
    waitForEvent("file", 0);
    timer.start();
    link->disconnectPipe();
    check(HostWindow::waitFor([this] { return !link->isRunning(); }, 5000) && !link->hasCrashed(), QString("11 只断开管道（%1 毫秒）").arg(timer.elapsed()));

    // A separate host that gets killed
    QProcess host;
    host.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    host.start(QCoreApplication::applicationFilePath(), {"--victim", QString::number(mode), window->getProgram(), getPath("animated.gif")});
    QByteArray output;
    HostWindow::waitFor([&] {
        output += host.readAllStandardOutput();
        return output.contains('\n') || host.state() == QProcess::NotRunning;
    }, 30000);
    const qint64 processId = output.trimmed().toLongLong();
    const bool wasRunning = processId && isProcessRunning(processId);
    host.kill();
    timer.start();
    QStringList windows;
    const bool isGone = HostWindow::waitFor([&] {
        windows += getVisibleWindows(processId);
        return !isProcessRunning(processId);
    }, 6000);
    check(wasRunning && isGone && windows.isEmpty(), QString("11 强行结束宿主（%1 毫秒）").arg(timer.elapsed()),
        !wasRunning ? QString("宿主没有启动起来") : !isGone ? QString("6 秒以后还在") : windows.join("，"));
    host.waitForFinished(3000);

    // The host's window goes away while its program and the pipe stay
    {
        HostArea area;
        area.setWindowTitle("临时宿主");
        area.resize(400, 300);
        area.setAttribute(Qt::WA_ShowWithoutActivating);
        area.show();
        QViewLink otherLink(&area);
        otherLink.start(window->getProgram(), mode, background, getPath("photo.jpg"));
        const bool isStarted = HostWindow::waitFor([&] { return std::any_of(otherLink.events.cbegin(), otherLink.events.cend(), [](const QJsonObject &e) { return e.value("event") == "file"; }); }, 20000);
        DestroyWindow(area.getHandle());
        timer.start();
        const bool isFinished = HostWindow::waitFor([&] { return !otherLink.isRunning(); }, 6000);
        check(isStarted && isFinished && !otherLink.hasCrashed() && otherLink.getExitCode() == 0, QString("五 宿主窗口被销毁（%1 毫秒），没有崩溃").arg(timer.elapsed()),
            QString("启动 %1，退出 %2，退出码 %3").arg(isStarted).arg(isFinished).arg(otherLink.getExitCode()));
    }

    link->start(window->getProgram(), mode, background, {}, false);
    timer.start();
    HostWindow::waitFor([this] { return !link->isRunning(); }, 25000);
    check(!link->isRunning() && timer.elapsed() > 13000 && timer.elapsed() < 22000, QString("五 一直没人连管道，自己退出（%1 毫秒）").arg(timer.elapsed()));
}

void Checks::checkStandaloneStart()
{
    // Just that it still comes up as a regular window. Then it's killed so that it doesn't save anything.
    QProcess process;
    process.start(window->getProgram(), {QDir::toNativeSeparators(getPath("photo.jpg"))});
    const bool isShown = HostWindow::waitFor([&] { return !getVisibleWindows(process.processId()).isEmpty(); }, 20000);
    HWND found = nullptr;
    if (isShown)
    {
        HostWindow::wait(1500);
        for (HWND hwnd = GetTopWindow(nullptr); hwnd; hwnd = GetWindow(hwnd, GW_HWNDNEXT))
        {
            DWORD processId = 0;
            GetWindowThreadProcessId(hwnd, &processId);
            if (processId == process.processId() && IsWindowVisible(hwnd) && (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION)
                found = hwnd;
        }
    }
    check(found, "1 不带参数启动：照常是独立的窗口，有标题栏");
    process.kill();
    process.waitForFinished(3000);
}

QJsonObject Checks::open(const QString &file, const int timeout)
{
    const qsizetype start = link->events.size();
    const int id = link->open(file);
    QJsonObject result;
    HostWindow::waitFor([&] {
        for (qsizetype i = start; i < link->events.size(); i++)
        {
            if (link->events.at(i).value("id") == id)
                result = link->events.at(i);
        }
        return !result.isEmpty() || !link->isRunning();
    }, timeout);
    return result;
}

QJsonObject Checks::waitForEvent(const QString &name, const qsizetype startIndex, const int timeout) const
{
    QJsonObject result;
    HostWindow::waitFor([&] {
        for (qsizetype i = startIndex; i < link->events.size() && result.isEmpty(); i++)
        {
            if (link->events.at(i).value("event") == name)
                result = link->events.at(i);
        }
        return !result.isEmpty() || !link->isRunning();
    }, timeout);
    return result;
}

QJsonObject Checks::waitForKey(const QString &key, const qsizetype startIndex) const
{
    const QJsonObject event = waitForEvent("key", startIndex, 3000);
    return event.value("key") == key ? event : QJsonObject();
}

int Checks::countEvents(const QString &name, const qsizetype startIndex) const
{
    int count = 0;
    for (qsizetype i = startIndex; i < link->events.size(); i++)
        count += link->events.at(i).value("event") == name;
    return count;
}

void Checks::press(const quint16 virtualKey, const QStringList &modifiers) const
{
    sendModifiers(modifiers, true);
    sendKey(virtualKey, true);
    sendKey(virtualKey, false);
    sendModifiers(modifiers, false);
    HostWindow::wait(30);
}

void Checks::click(const QPointF relativePosition, const int count) const
{
    RECT rect {};
    GetWindowRect(link->getHandle(), &rect);
    SetCursorPos(
        qRound(rect.left + (rect.right - rect.left) * relativePosition.x()),
        qRound(rect.top + (rect.bottom - rect.top) * relativePosition.y()));
    HostWindow::wait(50);
    for (int i = 0; i < count; i++)
    {
        sendMouse(MOUSEEVENTF_LEFTDOWN);
        sendMouse(MOUSEEVENTF_LEFTUP);
        HostWindow::wait(30);
    }
}

void Checks::drag(const QStringList &modifiers) const
{
    RECT rect {};
    GetWindowRect(link->getHandle(), &rect);
    const int x = (rect.left + rect.right) / 2;
    const int y = (rect.top + rect.bottom) / 2;
    SetCursorPos(x, y);
    // Not a double click along with whatever has been clicked before
    HostWindow::wait(static_cast<int>(GetDoubleClickTime()) + 100);
    sendModifiers(modifiers, true);
    sendMouse(MOUSEEVENTF_LEFTDOWN);
    for (int i = 1; i <= 10; i++)
    {
        SetCursorPos(x + i * 6, y + i * 4);
        HostWindow::wait(20);
    }
    sendMouse(MOUSEEVENTF_LEFTUP);
    sendModifiers(modifiers, false);
    HostWindow::wait(100);
}

bool Checks::ensureFocus() const
{
    HostWindow::wait(static_cast<int>(GetDoubleClickTime()) + 100);
    click({0.5, 0.5});
    return HostWindow::waitFor([this] { return GetFocus() == link->getHandle(); }, 2000);
}

QImage Checks::grab() const
{
    RECT rect {};
    GetWindowRect(window->getArea()->getHandle(), &rect);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    const HDC screen = GetDC(nullptr);
    const HDC memory = CreateCompatibleDC(screen);
    const HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
    const HGDIOBJ previous = SelectObject(memory, bitmap);
    BitBlt(memory, 0, 0, width, height, screen, rect.left, rect.top, SRCCOPY);
    SelectObject(memory, previous);
    const QImage image = QImage::fromHBITMAP(bitmap);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return image;
}

QColor Checks::getColor(const double x, const double y) const
{
    const QImage image = grab();
    return image.isNull() ? QColor() : image.pixelColor(static_cast<int>(image.width() * x), static_cast<int>(image.height() * y));
}

bool Checks::waitForColor(const double x, const double y, const QColor &color) const
{
    return HostWindow::waitFor([&] { return isSimilar(getColor(x, y), color); }, 3000);
}

QStringList Checks::getVisibleWindows(const qint64 processId)
{
    QStringList result;
    if (!processId)
        return result;
    for (HWND hwnd = GetTopWindow(nullptr); hwnd; hwnd = GetWindow(hwnd, GW_HWNDNEXT))
    {
        DWORD windowProcessId = 0;
        GetWindowThreadProcessId(hwnd, &windowProcessId);
        if (windowProcessId != processId || !IsWindowVisible(hwnd))
            continue;
        wchar_t title[200] {};
        wchar_t className[200] {};
        GetWindowTextW(hwnd, title, 200);
        GetClassNameW(hwnd, className, 200);
        result << QString("%1（%2）").arg(QString::fromWCharArray(title), QString::fromWCharArray(className));
    }
    return result;
}

QMap<QString, QVariant> Checks::getSettings()
{
    QMap<QString, QVariant> result;
    const QSettings settings("qView", "qView-JDP");
    const auto keys = settings.allKeys();
    for (const QString &key : keys)
        result.insert(key, settings.value(key));
    return result;
}

QString Checks::getPath(const QString &name) const
{
    return QDir::toNativeSeparators(directory->path() + "/图片/" + name);
}
