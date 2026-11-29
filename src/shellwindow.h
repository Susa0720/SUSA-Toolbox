#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPoint>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QPointer>
#include <QTimer>
#include <QVariant>
#include <QWebEngineView>
#include <QWidget>

class QCryptographicHash;
class QFile;
class QGraphicsOpacityEffect;
class QLabel;
class QMimeData;
class QNetworkAccessManager;
class QNetworkReply;
class QProcess;
class QStackedLayout;
class ToolLibrary;
class ToolRunner;

// 能接住本地文件拖放的网页视图：外壳页与工具页都用它。
// 拖文件夹 / .zip 进窗口任意位置都算导入（§7.1 通道③）。
class DropView : public QWebEngineView
{
    Q_OBJECT

public:
    explicit DropView(QWidget *parent = nullptr);

signals:
    void pathsDropped(const QStringList &paths);

protected:
    void dragEnterEvent(QDragEnterEvent *ev) override;
    void dragMoveEvent(QDragMoveEvent *ev) override;
    void dropEvent(QDropEvent *ev) override;
    void showEvent(QShowEvent *ev) override;   // 子 widget 出来后再把内部的 drop 目标关掉

private:
    static QStringList localPaths(const QMimeData *mime);
};

// 箱子主窗口：无边框 + 逐像素透明 + 内嵌外壳网页。
// 不含业务逻辑，只做「窗口」该做的事：透明、拖动、最小化、关闭。
// 顶部小提示的绘制体：自绘圆角底色 + 居中文字。
// 不用 QLabel + QSS —— 在 WA_TranslucentBackground 的置顶窗口里，
// QSS 的 background 不绘制，屏幕上只剩一行孤立的字。
class ToastBox : public QWidget
{
public:
    explicit ToastBox(QWidget *parent = nullptr) : QWidget(parent) {}
    QString text;
    QColor bg, fg, edge;
    void setLook(const QColor &b, const QColor &f, const QColor &e);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *ev) override;
};

class ShellWindow : public QWidget
{
    Q_OBJECT

public:
    explicit ShellWindow(QWidget *parent = nullptr);
    ~ShellWindow() override;

    ToolLibrary *library() const { return m_lib; }
    ToolRunner *runner() const { return m_runner; }

    void showTool(const QString &id);      // 只显示该工具的 view（不拉进程，可重复调用）
    void startTool(const QString &id);     // 用户点了工具：ghost/err 才拉一次进程
    void hideTools();                      // 回主页/开覆盖层时藏起来
    void stopTool(const QString &id);
    QString toolStatesJson() const;

    void beginDrag();                      // 网页里按下可拖区域时调用
    void minimizeWindow();
    void closeWindow();
    void showToast(const QString &msg);    // 顶部小提示（网页侧 toast 的宿主实现）
    void setTheme(const QString &theme);   // light / dark / system，落盘到 shell.json
    QString themeName() const { return m_theme; }       // 实际生效的 light / dark
    QString themeMode() const { return m_themeMode; }   // 设置里存的原值（可能是 system）
    void openUrl(const QString &url);

    // P6：设置
    QJsonObject settings() const;          // 转发 ToolLibrary::settings()
    void applyProxyToToolEnv();            // 代理写进本进程环境，工具进程构造时继承
    void writeLog(const QString &level, const QString &msg);   // level: normal / detailed
    QString testProxy();                   // 同步测一次连通性：{ok, ms, error}

    // P4 保活与资源
    void setHomeVisible(bool on);          // 只有主页可见时才每 2s 推内存
    void setBgThrottle(bool on);           // 后台工具降频（D-BG）
    QString memoryJson() const;

    // P5：关箱确认后的真正退出 + 导入 / 移除
    void confirmQuit();                    // 停光所有工具再退出（关箱弹窗的主按钮）
    void importPaths(const QStringList &paths);   // 拖放下来的路径，一次一个处理
    void requestRemove(const QString &id);        // 移除：在跑就先停，退干净再移目录

signals:
    void toolStateChanged(const QString &id, const QString &state);
    void toolViewReady(const QString &id);   // 视图内容已就绪、也已经露脸：网页可以切过去了
    void memoryChanged(const QString &json);
    void closeRequested();                 // 还有工具在跑：让网页弹关箱确认
    void importDone(const QString &json);  // importPath 的异步结果，转给网页
    void pathsGiven(const QStringList &paths);   // 网页没接住拖放时的兜底入口
    void themeApplied(const QString &theme);     // 主题实际生效值（含「跟随系统」解析后的结果）

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override;   // 吞掉网页递上来的 ToolTip
    bool event(QEvent *ev) override;                       // 吞掉窗口自己会弹的原生白条
    void changeEvent(QEvent *ev) override;                 // 最小化时收起工具视图
    void paintEvent(QPaintEvent *ev) override;             // 整窗擦成透明，清掉陈旧像素
    void closeEvent(QCloseEvent *ev) override;             // 有工具在跑：先问，别直接关
    void dragEnterEvent(QDragEnterEvent *ev) override;     // 拖放兜底（视图没接住时落到窗口）
    void dragMoveEvent(QDragMoveEvent *ev) override;
    void dropEvent(QDropEvent *ev) override;
private slots:
    void onDragTick();
    void onToolState(const QString &id, const QString &state, int port);
    void pushMemory();

private:
    friend class ShellBridge;   // 回执 shellSwapped 要直接落到露脸流程里

    QWebEngineView *ensureView(const QString &id);
    void removeToolNow(const QString &id);   // 进程已退：目录移进 data\trash
    void applyThemeToViews();
    void applyToastStyle();                  // 顶部小提示：按主题刷 QSS
    void ensureDesktopShortcut();            // 首次运行：桌面生成快捷方式
    void applyChrome();                      // 把面板色 + 圆角注入每个工具页
    void applyPageChrome(QWebEngineView *v); // 单个工具页：html 透明 + body 面板色圆角
    void fadeInView(QWebEngineView *v);      // 让工具页自己 400ms 淡入（不产生任何窗口）
    void fadeOutView(QWebEngineView *v);     // 对称的 400ms 淡出：收起宿主前先让视图自己退场
    void finishViewSwitch();                 // 工具页→工具页：旧视图退完后换页 + 淡入
    QColor panelColor() const;
    void applyThrottle();                    // 按 m_bgThrottle 冻结/唤醒非当前视图
    void markViewReady(const QString &id);   // 视图已露脸：通知网页可以切页（只算一次）
    void revealView(QWebEngineView *v, const QString &id);   // 先置透明再 show + 淡入（唯一露脸入口）
    void showViewNow(QWebEngineView *v);     // 露脸动作本体：show + raise + 淡入
    void onShellSwapped(const QString &id);  // 网页「贴」到目标页时的回执 → 才让视图露脸
    QString themeScriptSource() const;       // 首帧前注入的换肤脚本（DocumentCreation）
    void installThemeScript(QWebEngineView *v);
    QString resolveTheme(const QString &mode) const;   // system → 按系统配色判定 light/dark

    QWebEngineView *m_view = nullptr;
    ToolLibrary *m_lib = nullptr;
    ToolRunner *m_runner = nullptr;
    QWidget *m_toolHost = nullptr;
    QStackedLayout *m_toolStack = nullptr;
    QHash<QString, QWebEngineView *> m_toolViews;
    QString m_currentTool;
    QTimer m_dragTimer;
    QTimer m_memTimer;
    QTimer m_hideTimer;                      // 淡出结束后收宿主（420ms 单发）
    QTimer m_viewReadyTimer;                 // 兜底：内容迟迟不就绪也放行网页切页（1500ms 单发）
    QTimer m_revealTimer;                    // 兜底：网页迟迟不回执也要让视图露脸（1500ms 单发）
    QPointer<QWebEngineView> m_revealView;   // 等回执期间「该露脸的那个视图」
    QString m_revealId;                      // 等回执期间对应的工具 id（空＝没在等）
    QString m_shellReadyId;                  // 最近一次「壳已让出位置」回执对应的工具 id
    qint64 m_shellReadyMs = 0;               // 上面那条回执的时刻（毫秒），过期就不认
    QString m_readyPending;                  // 正在等视图就绪的工具 id（空＝没在等）
    QSet<QString> m_viewLoaded;              // 已经 loadFinished 过的工具页（二次打开可立刻露脸）
    QTimer m_switchTimer;                    // 工具页→工具页：等旧视图淡出再换页（400ms 单发）
    QWebEngineView *m_switchTo = nullptr;    // m_switchTimer 到点时切到哪个视图
    QWebEngineView *m_pendingView = nullptr; // 露脸流程里「该显示哪个视图」
    QPoint m_dragOffset;
    bool m_dragging = false;
    bool m_homeVisible = false;
    bool m_bgThrottle = false;
    bool m_quitting = false;                 // 关箱确认已通过，正在等工具收尾
    QString m_removingId;                    // 正在移除的工具：等它退出再动目录
    QStringList m_dropQueue;                 // 一次拖进来的多个路径，排队处理
    QTimer m_quitTimer;                      // 收尾兜底（3.3s）
    QTimer m_removeTimer;                    // 移除前等退出（4s 兜底）
    ToastBox *m_toast = nullptr;             // 顶部小提示：独立置顶窗口，压在工具视图之上
    QTimer m_toastTimer;                     // 停留结束后开始淡出（3s 单发）
    QTimer m_toastOutTimer;                  // 淡出结束后隐藏（240ms 单发）
    QString m_theme = QStringLiteral("dark");   // 实际生效值：light / dark
    QString m_themeMode = QStringLiteral("light");   // 设置里存的原值：light / dark / system
};

// QWebChannel 挂载对象名 "shell"。刻意只是 QObject：
// 直接挂 ShellWindow 会让 QtWebChannel 把 QWidget 的几百个属性都当可绑定属性发布，刷一屏告警。
class ShellBridge : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString theme READ theme NOTIFY themeChanged)

public:
    explicit ShellBridge(ShellWindow *win, QObject *parent = nullptr);

    // 网页启动时先读这个（同步属性），避免「localStorage 没来得及落盘」导致主题丢失
    QString theme() const;

public slots:
    void beginDrag();
    void minimizeWindow();
    void closeWindow();
    void setTheme(const QString &theme);
    void openUrl(const QString &url);

    // 工具清单（P2）
    QString toolsJson();
    void saveOrder(const QString &idsJson);
    void saveColor(const QString &id, const QString &color);
    void rescan();

    // 工具进程与视图（P3）
    void showTool(const QString &id);
    void startTool(const QString &id);
    void hideTools();
    void stopTool(const QString &id);
    QString toolStatesJson();
    // 外壳把目标页「贴」回台前的那一刻回执（armSwap 里 add('on') 之后立刻调）
    void shellSwapped(const QString &id);

    // 保活与资源（P4）
    void setHomeVisible(bool on);
    void setBgThrottle(bool on);
    QString memoryJson();

    // 关箱与导入（P5）
    void confirmQuit();                          // 关箱弹窗主按钮：全停后退出
    QString pickImportFolder();                  // 系统选择框：文件夹
    QString pickImportZip();                     // 系统选择框：.zip
    QString importPath(const QString &path, bool overwrite);   // 结果 JSON：{ok|conflict|error}
    void removeTool(const QString &id);          // 先优雅退出，再移进 data\trash
    QString pickColor(const QString &id, const QString &current);   // 系统取色器；空串＝没改
    QString pendingJson();
    void adoptPending(const QString &idsJson);
    void toast(const QString &msg);              // 顶部小提示：拖入不认识的、移除成功等

    // 设置（P6）
    QString settingsJson();                      // {settings:{...}, version, dirs:{data,tools,trash,logs}}
    void setSetting(const QString &key, const QVariant &value);
    void resetSettings();
    QString testProxy();                         // {ok, ms, error}
    QString openDir(const QString &which);      // data / tools / trash / logs
    QString checkUpdate();                      // {ok, latest, current, url, error}
    void downloadUpdate(const QString &tag, const QString &url, const QString &sha);   // P7 下载
    void installUpdate();                       // P7 交接 SusaUpdater.exe 并退出
    QString verifyToken();                      // {ok, remaining, limit, error}
    void copyText(const QString &text);         // 写系统剪贴板

signals:
    void toolsChanged(const QString &json);
    void toolState(const QString &id, const QString &state);
    void toolViewReady(const QString &id);       // 视图就绪：网页这时才把 base 切到 tool
    void themeChanged(const QString &theme);
    void memory(const QString &json);
    void closeAsked();                           // 有工具在跑：网页弹关箱确认
    void importResult(const QString &json);      // 拖放进来的那批结果
    void pendingChanged(const QString &json);
    void updateEvent(const QString &json);       // P7 下载进度 / 就绪 / 失败

private:
    void onDownloadPoll();                       // 轮询 curl 下了多少，推给网页
    void onDownloadDone(int code, int status);   // 收尾：校验 / 报错 / 就绪

private:
    ShellWindow *m_win = nullptr;

    // 更新包下载：交给系统 curl.exe（QNAM 走这种代理会间歇卡死；curl 自带断点续传）
    QProcess *m_dlProc = nullptr;
    QTimer *m_dlPoll = nullptr;
    QString m_dlTag;
    QString m_dlPath;
    QString m_dlSha;
    QString m_dlUrl;
    qint64 m_dlGot = 0;
    qint64 m_dlTotal = 0;
};
