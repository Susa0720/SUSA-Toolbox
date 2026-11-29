#include <QApplication>
#include <QCryptographicHash>
#include <QEvent>
#include <QFile>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>

#include "shellwindow.h"

// 单实例：同一份 exe 只开一个箱子。名字取自 exe 绝对路径的哈希，
// 所以代码根里的开发版和 dist\ 里装的正式版各占一条管道、互不排挤。
static QString ipcName()
{
    const QByteArray h = QCryptographicHash::hash(
        QCoreApplication::applicationFilePath().toUtf8(), QCryptographicHash::Sha1)
                             .toHex().left(12);
    return QStringLiteral("SUSA-Toolbox-") + QString::fromLatin1(h);
}

// 全局吞 ToolTip：无边框窗口 + WebEngine 下，鼠标停在窗口上时 Qt 会用窗口标题
// 弹一条原生白条，最小化还原后它会粘在窗口左上角不再消失。逐控件装过滤器漏得多，
// 这里在应用层统一拦掉。
class ToolTipBlocker : public QObject
{
protected:
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (e->type() == QEvent::ToolTip)
            return true;
        return QObject::eventFilter(o, e);
    }
};

int main(int argc, char *argv[])
{
    // 高 DPI 125% 时不让 0.5px / 1px 细边丢失
    QApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    // WebEngine 内部有 Qt Quick，必须先声明共享 GL 上下文
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);

    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("SUSA Toolbox"));
    // 不设 applicationDisplayName / windowTitle：无边框窗口下系统会用它们
    // 在窗口左上角画一小块标题条，最小化还原后残留。任务栏按钮仍显示图标。
    app.setApplicationVersion(QStringLiteral("0.1.0-alpha.3"));
    // 任务栏/Alt-Tab 图标：exe 资源里的 ICO 供系统用，这里给 Qt 窗口用同一张图
    app.setWindowIcon(QIcon(QStringLiteral(":/app.png")));

    // 上次更新时更新器没法覆盖自己（正在运行），新版被留在 updates\ 下；
    // 系统排的「重启后替换」不一定跑得到，这里开机第一件事补一刀。
    {
        const QString dir = QCoreApplication::applicationDirPath();
        const QString fresh = dir + QStringLiteral("/updates/SusaUpdater.new.exe");
        if (QFile::exists(fresh)) {
            const QString live = dir + QStringLiteral("/SusaUpdater.exe");
            if (QFile::exists(live)) QFile::remove(live);
            QFile::rename(fresh, live);
        }
    }

    ToolTipBlocker blocker;
    app.installEventFilter(&blocker);

    // 已经有同一个 exe 在跑？把它的窗口叫到前台，自己静默退出
    const QString ipc = ipcName();
    {
        QLocalSocket probe;
        probe.connectToServer(ipc);
        if (probe.waitForConnected(300)) {
            probe.write("activate\n");
            probe.flush();
            probe.waitForBytesWritten(300);
            probe.disconnectFromServer();
            return 0;
        }
    }

    // 占坑；占不到说明上个实例崩溃留了死管道，清掉再试一次
    QLocalServer server;
    if (!server.listen(ipc)) {
        QLocalServer::removeServer(ipc);
        if (!server.listen(ipc))
            return 0;
    }

    // 透明由 WA_TranslucentBackground 的逐像素 alpha 达成（本机实测
    // LWA flags=1/alpha=255，ColorKey 会被 Qt 覆盖，故不再设 ColorKey）
    ShellWindow w;
    QObject::connect(&server, &QLocalServer::newConnection, &w, [&server, &w] {
        while (QLocalSocket *s = server.nextPendingConnection()) {
            QObject::connect(s, &QLocalSocket::disconnected, s, &QLocalSocket::deleteLater);
            if (w.isMinimized())
                w.setWindowState(w.windowState() & ~Qt::WindowMinimized);
            w.show();
            w.raise();
            w.activateWindow();
            w.writeLog(QStringLiteral("normal"), QStringLiteral("single instance: activate existing"));
        }
    });
    w.show();

    return app.exec();
}
