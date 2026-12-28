#ifndef CHECKS_H
#define CHECKS_H

#include <QColor>
#include <QJsonObject>
#include <QMap>
#include <QStringList>
#include <QVariant>
#include <memory>

class HostWindow;
class QTemporaryDir;
class QViewLink;

// Goes through whatever can be checked without somebody looking at it. The numbers refer to the
// list in docs/embedding.md. Only compares the user's settings and doesn't change them.
class Checks
{
public:
    explicit Checks(HostWindow *window);
    ~Checks();

    // Returns the number of failures. Formats to skip are file extensions.
    int run(const QList<int> &modes, const QStringList &skippedFormats);
    QString getReport() const { return lines.join('\n') + '\n'; }

private:
    void report(const QString &result, const QString &name, const QString &detail = {});
    bool check(bool passed, const QString &name, const QString &detail = {});

    void checkVersionInfo();
    void checkBadParameters();
    void checkStart();
    void checkProtocol();
    void checkFormats(const QStringList &skippedFormats);
    void checkBurst();
    void checkBrokenFile();
    void checkResizing();
    void checkNavigation();
    void checkKeys();
    void checkHostActions();
    void checkClear();
    void checkMissingWindow();
    void checkExits();
    void checkStandaloneStart();

    bool startAndWait(const QString &background = {}, const QString &file = {});
    // Opens a file and returns the resulting event
    QJsonObject open(const QString &file, int timeout = 15000);
    QJsonObject waitForEvent(const QString &name, qsizetype startIndex, int timeout = 10000) const;
    QJsonObject waitForKey(const QString &key, qsizetype startIndex) const;
    int countEvents(const QString &name, qsizetype startIndex) const;
    // Sends a key the way the keyboard does, along with the names of its modifiers
    void press(quint16 virtualKey, const QStringList &modifiers = {}) const;
    void click(QPointF relativePosition, int count = 1) const;
    void drag(const QStringList &modifiers) const;
    bool ensureFocus() const;
    // Relative to the area that qView is in
    QColor getColor(double x, double y) const;
    bool waitForColor(double x, double y, const QColor &color) const;
    QImage grab() const;
    static QStringList getVisibleWindows(qint64 processId);
    static QMap<QString, QVariant> getSettings();
    QString getPath(const QString &name) const;

    HostWindow *window;
    QViewLink *link;
    std::unique_ptr<QTemporaryDir> directory;
    QStringList lines;
    int mode {1};
    int failureCount {0};
};

#endif // CHECKS_H
