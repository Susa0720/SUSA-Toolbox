#include <QApplication>
#include <QEvent>

#include "shellwindow.h"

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
    app.setApplicationVersion(QStringLiteral("0.1.0-alpha.2"));

    ToolTipBlocker blocker;
    app.installEventFilter(&blocker);

    // 透明由 WA_TranslucentBackground 的逐像素 alpha 达成（本机实测
    // LWA flags=1/alpha=255，ColorKey 会被 Qt 覆盖，故不再设 ColorKey）
    ShellWindow w;
    w.show();

    return app.exec();
}
