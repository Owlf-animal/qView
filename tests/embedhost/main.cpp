#include "checks.h"
#include "host.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <cstdio>

// This is a window for trying things out by hand. qView.exe is looked for in the same folder:
//
//   embedhost [path\to\qView.exe [folder]]
//
// For running the checks only:
//
//   embedhost --auto [--mode 1|2] [--skip heic,avif] [--report file] path\to\qView.exe
//
// The exit code is the number of failed checks.
int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    QCommandLineParser parser;
    const QCommandLineOption autoOption("auto");
    const QCommandLineOption modeOption("mode", QString(), "mode");
    const QCommandLineOption skipOption("skip", QString(), "formats");
    const QCommandLineOption reportOption("report", QString(), "file");
    // Starts qView, tells its process ID and waits for being killed
    const QCommandLineOption victimOption("victim", QString(), "mode");
    parser.addOptions({autoOption, modeOption, skipOption, reportOption, victimOption});
    parser.process(app);

    QString program = parser.positionalArguments().value(0);
    if (program.isEmpty())
        program = QDir(QApplication::applicationDirPath()).filePath("qView.exe");
    program = QFileInfo(program).absoluteFilePath();

    HostWindow window(program);
    if (parser.isSet(victimOption))
        window.setAttribute(Qt::WA_ShowWithoutActivating);
    window.show();

    if (parser.isSet(victimOption))
    {
        QObject::connect(window.getLink(), &QViewLink::received, &window, [&window](const QJsonObject &event) {
            if (event.value("event") != "file")
                return;
            QFile output;
            if (output.open(stdout, QIODevice::WriteOnly))
                output.write(QByteArray::number(window.getLink()->getProcessId()) + '\n');
        });
        window.getLink()->start(program, parser.value(victimOption).toInt(), {}, parser.positionalArguments().value(1));
    }
    else if (parser.isSet(autoOption))
    {
        HostWindow::wait(500);
        Checks checks(&window);
        const QList<int> modes = parser.isSet(modeOption) ? QList<int> {parser.value(modeOption).toInt()} : QList<int> {1, 2};
        const int failureCount = checks.run(modes, parser.value(skipOption).split(',', Qt::SkipEmptyParts));
        QFile report(parser.value(reportOption));
        if (report.open(QIODevice::WriteOnly))
            report.write(checks.getReport().toUtf8());
        return failureCount;
    }
    else if (parser.positionalArguments().size() > 1)
    {
        window.openFolder(parser.positionalArguments().at(1));
    }

    return QApplication::exec();
}
