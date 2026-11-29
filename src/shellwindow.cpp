#include "shellwindow.h"

#include "toollist.h"
#include "toolprocess.h"

#include <QColorDialog>
#include <QClipboard>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QCursor>
#include <QDesktopServices>
#include <QDir>
#include <QDateTime>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkProxy>
#include <QEventLoop>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDebug>
#include <QDropEvent>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QStyleHints>
#include <QTimer>
#include <QElapsedTimer>
#include <QGraphicsOpacityEffect>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMimeData>
#include <QPainter>
#include <QPointer>
#include <QProcess>
#include <QStandardPaths>
#include <QPropertyAnimation>
#include <QQuickWidget>
#include <QScreen>
#include <QStackedLayout>
#include <QToolTip>
#include <QUrl>

#ifdef Q_OS_WIN
#include <dwmapi.h>
#include <shlobj.h>
#include <windows.h>
#endif
#include <QVBoxLayout>
#include <QWebChannel>
#include <QWebEnginePage>
#include <QWebEngineScript>
#include <QWebEngineScriptCollection>
#include <QWebEngineView>

#ifdef Q_OS_WIN
#  include <windows.h>
#endif

// 外壳切页一拍：web/style.css 的 .page transition 是 .4s，与 shell.js 的 HALF 同值。
// 跨层切换要求工具视图跟外壳对齐，用同一个数，改一处就得三处一起改。
static constexpr int kShellHalf = 400;

// ---------- 桌面快捷方式（首次解压运行后自动生成） ----------
// 只做两件事：拿真实桌面目录、用 IShellLink 写 .lnk。
// 不用 %USERPROFILE%\Desktop，OneDrive 重定向过的机器上那是错的。

#ifdef Q_OS_WIN
static QString desktopDirectory()
{
    PWSTR raw = nullptr;
    QString dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &raw))) {
        dir = QString::fromWCharArray(raw);
        CoTaskMemFree(raw);
    }
    return dir;
}

// 读 .lnk 指向的 exe 路径；读不到返回空
static QString shortcutTarget(const QString &lnkPath)
{
    IShellLinkW *link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, reinterpret_cast<void **>(&link))))
        return QString();

    QString target;
    IPersistFile *file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, reinterpret_cast<void **>(&file)))) {
        if (SUCCEEDED(file->Load(reinterpret_cast<LPCOLESTR>(QDir::toNativeSeparators(lnkPath).utf16()),
                                 STGM_READ))) {
            wchar_t buf[MAX_PATH] = {};
            if (SUCCEEDED(link->GetPath(buf, MAX_PATH, nullptr, SLGP_UNCPRIORITY)))
                target = QString::fromWCharArray(buf);
        }
        file->Release();
    }
    link->Release();
    return target;
}

static bool writeShortcut(const QString &lnkPath, const QString &exe)
{
    IShellLinkW *link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, reinterpret_cast<void **>(&link))))
        return false;

    const QString native = QDir::toNativeSeparators(exe);
    link->SetPath(reinterpret_cast<LPCWSTR>(native.utf16()));
    link->SetWorkingDirectory(
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(QFileInfo(exe).absolutePath()).utf16()));
    link->SetIconLocation(reinterpret_cast<LPCWSTR>(native.utf16()), 0);
    link->SetDescription(L"SUSA Toolbox");

    bool ok = false;
    IPersistFile *file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, reinterpret_cast<void **>(&file)))) {
        ok = SUCCEEDED(file->Save(
            reinterpret_cast<LPCOLESTR>(QDir::toNativeSeparators(lnkPath).utf16()), TRUE));
        file->Release();
    }
    link->Release();
    return ok;
}
#endif // Q_OS_WIN

// ---------- DropView：本地文件拖放的接收端（§7.1 通道③） ----------
// WebEngine 内部还有一层渲染子 widget，拖放事件可能先落到它头上；
// showEvent 里把子 widget 的 acceptDrops 关掉，事件就会冒到这一层。

DropView::DropView(QWidget *parent)
    : QWebEngineView(parent)
{
    setAcceptDrops(true);
}

QStringList DropView::localPaths(const QMimeData *mime)
{
    QStringList out;
    if (!mime || !mime->hasUrls())
        return out;
    for (const QUrl &u : mime->urls()) {
        if (u.isLocalFile())
            out.append(u.toLocalFile());
    }
    return out;
}

void DropView::dragEnterEvent(QDragEnterEvent *ev)
{
    if (!localPaths(ev->mimeData()).isEmpty()) {
        ev->acceptProposedAction();
        return;
    }
    QWebEngineView::dragEnterEvent(ev);
}

void DropView::dragMoveEvent(QDragMoveEvent *ev)
{
    if (!localPaths(ev->mimeData()).isEmpty()) {
        ev->acceptProposedAction();
        return;
    }
    QWebEngineView::dragMoveEvent(ev);
}

void DropView::dropEvent(QDropEvent *ev)
{
    const QStringList paths = localPaths(ev->mimeData());
    if (!paths.isEmpty()) {
        ev->acceptProposedAction();
        emit pathsDropped(paths);
        return;
    }
    QWebEngineView::dropEvent(ev);
}

void DropView::showEvent(QShowEvent *ev)
{
    QWebEngineView::showEvent(ev);
    const QList<QWidget *> kids = findChildren<QWidget *>();
    for (QWidget *w : kids) {
        if (w != this)
            w->setAcceptDrops(false);
    }
}

ShellWindow::ShellWindow(QWidget *parent)
    : QWidget(parent)
{
    setWindowTitle(QString());
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
    // 鹰角同款观感：窗口走 layered 透明，14px 留白露出桌面，页面在边缘叠一圈雾面高光。
    // （Win11 无边框窗口拿不到系统级模糊，环带用页面 CSS 近似玻璃。）
    setAttribute(Qt::WA_TranslucentBackground);
    setWindowFlags(windowFlags() | Qt::NoDropShadowWindowHint);
    setFixedSize(1200, 700);   // D-WIN：固定尺寸，含 14px 洞边距
    setAcceptDrops(true);      // 视图没接住时拖放会冒到窗口这一层

    m_view = new DropView(this);
    connect(qobject_cast<DropView *>(m_view), &DropView::pathsDropped,
            this, &ShellWindow::importPaths);
    m_view->setAttribute(Qt::WA_TranslucentBackground);
    m_view->setStyleSheet(QStringLiteral("QWebEngineView{background:transparent;}"));
    m_view->page()->setBackgroundColor(Qt::transparent);
    // 页面透明：面板色与圆角由 #susa-chrome-bg 垫层画，环带处透出桌面。
    // 工具页 view 同理：透明 + 面板色由页面自绘。
    m_view->setContextMenuPolicy(Qt::NoContextMenu);
    if (auto *qw = m_view->findChild<QQuickWidget*>())

    // 外壳不做 hover 提示：吞掉 Chromium 递上来的 ToolTip 事件，
    // 否则鼠标悬停时会在窗口左上角浮出一块原生白条（内容＝页面标题）。
    m_view->installEventFilter(this);
    // 外壳页的 <title> 会被系统拿去在窗口左上角画一条小白块（最小化还原后不消失），
    // 页面的标题照旧留着，但视图层的标题一律清空并锁死。
    m_view->setWindowTitle(QString());
    connect(m_view->page(), &QWebEnginePage::titleChanged, m_view, [this] {
        m_view->setWindowTitle(QString());
    });

#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(winId());

    // 关掉 DWM 的非客户区渲染：无边框 + 半透明窗口下 DWM 仍会在左上角画一小块
    // 标题条（最小化还原后它不消失），这里直接让它不画。
    const int ncOff = DWMNCRP_DISABLED;   // 1
    DwmSetWindowAttribute(hwnd, 2 /*DWMWA_NCRENDERING_POLICY*/, &ncOff, sizeof(ncOff));

    // 圆角交给页面自己画（抗锯齿），系统层不要再裁一刀。
    const int cornerNone = 1;             // DWMWCP_DONOTROUND
    DwmSetWindowAttribute(hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/,
                          &cornerNone, sizeof(cornerNone));

    // 鹰角启动器同款：圆角与阴影画在透明边距里，毛玻璃交给 DWM 合成。
    // DwmEnableBlurBehindWindow 在 Win8+ 实际已不模糊，真正的模糊走 SetWindowCompositionAttribute。
    DWM_BLURBEHIND bb = {};
    bb.dwFlags = DWM_BB_ENABLE | DWM_BB_BLURREGION;
    bb.fEnable = TRUE;
    bb.hRgnBlur = CreateRectRgn(0, 0, -1, -1);
    DwmEnableBlurBehindWindow(hwnd, &bb);
    if (bb.hRgnBlur)
        DeleteObject(bb.hRgnBlur);

    {
        struct ACCENTPOLICY { int state; int flags; int color; int anim; };
        struct WINCOMPATTRDATA { int attr; PVOID data; ULONG size; };
        if (HMODULE u32 = LoadLibraryW(L"user32.dll")) {
            typedef BOOL(WINAPI * SetWCA)(HWND, WINCOMPATTRDATA *);
            auto setWca = reinterpret_cast<SetWCA>(
                reinterpret_cast<void *>(GetProcAddress(u32, "SetWindowCompositionAttribute")));
            if (setWca) {
                ACCENTPOLICY ap = {3 /*ACCENT_ENABLE_BLURBEHIND*/, 0, 0, 0};
                WINCOMPATTRDATA d = {19 /*WCA_ACCENT_POLICY*/, &ap, sizeof(ap)};
                setWca(hwnd, &d);
            }
            FreeLibrary(u32);
        }
    }
#endif

    auto *lay = new QVBoxLayout(this);
    // WebEngine 只覆盖面板区（窗口内缩 14px），四周 14px 环带留给窗口层：
    // 那块由 DWM 毛玻璃垫底，也顺带不在 WebEngine 画布里留下任何陈旧像素。
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);
    lay->addWidget(m_view);

    // 工具清单：启动就扫一次 tools\（P2）
    m_lib = new ToolLibrary(QCoreApplication::applicationDirPath(), this);
    m_lib->scan();
    m_themeMode = m_lib->theme();          // light / dark / system
    m_theme = resolveTheme(m_themeMode);   // 实际生效值：上次关掉时的主题（首次＝light）

    // P6：把设置里的代理落到本进程环境，工具进程构造时继承（D-TOOLPROXY）
    applyProxyToToolEnv();

    // 跟随系统：系统日夜变了要跟着换（Qt 6.5+ 才有这个信号）
    if (auto *hints = QGuiApplication::styleHints()) {
        connect(hints, &QStyleHints::colorSchemeChanged, this, [this] {
            if (m_themeMode == QLatin1String("system"))
                setTheme(QStringLiteral("system"));
        });
    }

    // 外壳页面一建好就先套上主题，避免深色用户开屏闪一下白
    {
        QWebEngineScript s;
        s.setName(QStringLiteral("susa-theme"));
        s.setInjectionPoint(QWebEngineScript::DocumentReady);
        s.setWorldId(QWebEngineScript::MainWorld);
        s.setRunsOnSubFrames(false);
        s.setSourceCode(QStringLiteral("document.documentElement.dataset.theme='%1';").arg(m_theme));
        m_view->page()->scripts().insert(s);
    }

    // 工具视图容器：叠在内容区上方（页头 56px 之下），每个工具一个 QWebEngineView。
    // 宿主本身透明、不填底色：面板色与底部圆角由每个工具页的 CSS 自己画，
    // 这样圆角是抗锯齿的，箱子里也不需要任何遮罩窗口或窗口区域裁剪。
    m_toolHost = new QWidget(this);
    m_toolHost->setObjectName(QStringLiteral("toolHost"));
    m_toolHost->setGeometry(242, 14 + 56, 944, 672 - 56);
    m_toolStack = new QStackedLayout(m_toolHost);
    m_toolStack->setContentsMargins(0, 0, 0, 0);
    m_toolHost->hide();

    m_runner = new ToolRunner(this);
    connect(m_runner, &ToolRunner::stateChanged, this, &ShellWindow::onToolState);
    // detailed 级别才落盘（writeLog 自己按 logLevel 过滤）
    connect(m_runner, &ToolRunner::output, this, [this](const QString &id, const QString &line) {
        writeLog(QStringLiteral("detailed"), QStringLiteral("[%1] %2").arg(id, line));
    });

    // QWebChannel：网页里通过 objects.shell 调到 ShellBridge 的槽
    auto *channel = new QWebChannel(m_view->page());
    channel->registerObject(QStringLiteral("shell"), new ShellBridge(this, this));
    m_view->page()->setWebChannel(channel);

    m_view->load(QUrl(QStringLiteral("qrc:/web/index.html")));
    if (auto *scr = QGuiApplication::primaryScreen())
        move(scr->availableGeometry().center() - QPoint(width() / 2, height() / 2));

    m_dragTimer.setInterval(8);   // 约 120Hz，跟手
    connect(&m_dragTimer, &QTimer::timeout, this, &ShellWindow::onDragTick);

    // 视图先自己淡出（fadeOutView），退完了才收宿主：否则占满内容区的原生视图会一帧消失。
    m_hideTimer.setSingleShot(true);
    m_hideTimer.setInterval(420);
    connect(&m_hideTimer, &QTimer::timeout, this, [this] {
        // 退场完成后：已离开工具页（空），或当前工具根本没在跑（崩了 / 起不来）→ 收宿主，
        // 让底下的外壳工具页占位文案露出来。
        const QString s = m_currentTool.isEmpty() ? QString() : m_runner->stateName(m_currentTool);
        const bool live = (s == QLatin1String("run") || s == QLatin1String("start")
                           || s == QLatin1String("stopping"));
        if (!live)
            m_toolHost->hide();
    });

    // 兜底放行：内容迟迟不就绪（起不来 / 一直不 loadFinished）也不能把用户晾在主页，
    // 1.5s 后照样让网页切进去看故障页。正常路径由 loadFinished 提前收掉这条定时器。
    m_viewReadyTimer.setSingleShot(true);
    m_viewReadyTimer.setInterval(1500);
    connect(&m_viewReadyTimer, &QTimer::timeout, this, [this] {
        const QString id = m_readyPending;
        if (id.isEmpty())
            return;
        // 到这一刻还没等来 loadFinished：只放行网页切页，**不要 show 宿主**。
        // 宿主一露脸盖住的就是一张空视图：工具还在起 / 已经崩了的时候，
        // 用户看到的是纯白一片，连外壳里那张故障页都被压在下面。
        markViewReady(id);
    });

    // 兜底露脸：网页那边若没回执（脚本异常、切页被连点打断），也不能让视图永远藏着。
    m_revealTimer.setSingleShot(true);
    m_revealTimer.setInterval(1500);
    connect(&m_revealTimer, &QTimer::timeout, this, [this] { onShellSwapped(m_revealId); });

    // 工具页 → 工具页：旧视图先按 400ms 退场，到点再换页并让新视图淡入，
    // 正好和外壳页「400 出 / 400 入」对齐（第 39 条的单层可见规则）。
    m_switchTimer.setSingleShot(true);
    m_switchTimer.setInterval(400);
    connect(&m_switchTimer, &QTimer::timeout, this, &ShellWindow::finishViewSwitch);

    m_bgThrottle = m_lib->bgThrottle();
    connect(&m_memTimer, &QTimer::timeout, this, &ShellWindow::pushMemory);

    // 关箱收尾兜底：工具赖着不退也照样退出
    m_quitTimer.setSingleShot(true);
    m_quitTimer.setInterval(3300);
    connect(&m_quitTimer, &QTimer::timeout, this, [] { QCoreApplication::quit(); });

    // 移除前等退出：进程没退干净就 rename 目录，Windows 会直接拒
    m_removeTimer.setSingleShot(true);
    m_removeTimer.setInterval(4000);
    connect(&m_removeTimer, &QTimer::timeout, this, [this] {
        if (m_removingId.isEmpty())
            return;
        const QString id = m_removingId;
        m_removingId.clear();
        removeToolNow(id);
    });

    // 顶部小提示：独立置顶窗口（Qt::ToolTip），不是 ShellWindow 的子控件。
    // 为什么要独立窗口：外壳的 QWebEngineView 带原生图层，普通子控件 raise() 压不过它，
    // 提示会被整块吞掉；而提示要落在控件栏下方（y≈52），那里正被工具视图/网页占着。
    m_toast = new ToastBox(nullptr);
    m_toast->setWindowFlags(Qt::ToolTip | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
    m_toast->setAttribute(Qt::WA_TransparentForMouseEvents, true);   // 出现期间不吃鼠标
    m_toast->setAttribute(Qt::WA_ShowWithoutActivating, true);
    m_toast->setAttribute(Qt::WA_TranslucentBackground, true);
    m_toast->setWindowOpacity(0.0);
    m_toast->hide();

    m_toastTimer.setSingleShot(true);
    m_toastTimer.setInterval(3000);              // 停留 3s 后开始淡出
    connect(&m_toastTimer, &QTimer::timeout, this, [this] {
        if (!m_toast || !m_toast->isVisible())
            return;
        auto *anim = new QPropertyAnimation(m_toast, "windowOpacity", m_toast);
        anim->setDuration(240);
        anim->setStartValue(m_toast->windowOpacity());
        anim->setEndValue(0.0);
        anim->setEasingCurve(QEasingCurve::InCubic);
        anim->start(QAbstractAnimation::DeleteWhenStopped);
        m_toastOutTimer.start();
    });
    m_toastOutTimer.setSingleShot(true);
    m_toastOutTimer.setInterval(280);
    connect(&m_toastOutTimer, &QTimer::timeout, this, [this] {
        if (m_toast && m_toast->windowOpacity() <= 0.01)
            m_toast->hide();
    });

    applyToastStyle();

    // 首次解压运行：桌面放一个快捷方式（D-SHORTCUT）
    ensureDesktopShortcut();
}

// 首次运行在桌面放一个快捷方式。规则：
//   没建过（shortcutDone=false）→ 建；桌面已有且指向本 exe → 只打标记，不重写；
//   建过之后用户自己删了 → 不复活；快捷方式指向别的 exe（安装目录搬了）→ 重写。
void ShellWindow::ensureDesktopShortcut()
{
#ifdef Q_OS_WIN
    const QString exe = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
    const QString dir = desktopDirectory();
    if (exe.isEmpty() || dir.isEmpty())
        return;

    const QString lnk = QDir(dir).filePath(QStringLiteral("SUSA Toolbox.lnk"));
    const bool done = m_lib->settings().value(QStringLiteral("shortcutDone")).toBool();
    const bool exists = QFile::exists(lnk);

    if (exists) {
        const QString target = shortcutTarget(lnk);
        const bool self = !target.isEmpty()
            && QFileInfo(target).canonicalFilePath().compare(exe, Qt::CaseInsensitive) == 0;
        if (self) {                       // 已经是我们的：只补标记
            if (!done)
                m_lib->setSetting(QStringLiteral("shortcutDone"), true);
            return;
        }
        if (done)                         // 用户自己改指别处了，不动它
            return;
    } else if (done) {
        return;                           // 用户删过：不复活
    }

    if (writeShortcut(lnk, exe)) {
        m_lib->setSetting(QStringLiteral("shortcutDone"), true);
        writeLog(QStringLiteral("normal"), QStringLiteral("desktop shortcut: created %1").arg(lnk));
    } else {
        writeLog(QStringLiteral("normal"), QStringLiteral("desktop shortcut: failed %1").arg(lnk));
    }
#endif
}

// 顶部小提示：文字自适应宽度，水平居中于右窗口（242 ~ 1186），纵向落在控件栏下方。
// 交互、时序见设计决议 §56。
void ShellWindow::showToast(const QString &msg)
{
    if (!m_toast || msg.isEmpty())
        return;

    m_toast->text = msg;
    m_toast->adjustSize();

    const int w = qMin(m_toast->width(), 560);
    m_toast->resize(w, m_toast->height());
    const int x = 242 + (944 - w) / 2;
    m_toast->move(mapToGlobal(QPoint(x, 52)));   // 独立窗口用屏幕坐标

    m_toast->show();
    m_toast->raise();                            // 压在工具视图与网页之上

    m_toastTimer.stop();
    m_toastOutTimer.stop();
    auto *anim = new QPropertyAnimation(m_toast, "windowOpacity", m_toast);
    anim->setDuration(160);
    anim->setStartValue(m_toast->windowOpacity());
    anim->setEndValue(1.0);
    anim->setEasingCurve(QEasingCurve::OutCubic);
    anim->start(QAbstractAnimation::DeleteWhenStopped);

    m_toastTimer.start();
}

void ShellWindow::applyToastStyle()
{
    if (!m_toast)
        return;
    const bool dark = (m_theme != QLatin1String("light"));
    m_toast->setLook(dark ? QColor(0x2f, 0x2e, 0x37) : QColor(0xff, 0xff, 0xff),
                     dark ? QColor(0xf2, 0xf2, 0xf5) : QColor(0x2b, 0x2b, 0x31),
                     dark ? QColor(255, 255, 255, 42) : QColor(0, 0, 0, 28));
    QFont f(QStringLiteral("Microsoft YaHei UI"), 9);
    f.setStyleStrategy(QFont::PreferAntialias);
    m_toast->setFont(f);
    m_toast->adjustSize();
}

void ToastBox::setLook(const QColor &b, const QColor &f, const QColor &e)
{
    bg = b;
    fg = f;
    edge = e;
    update();
}

QSize ToastBox::sizeHint() const
{
    const QFontMetrics fm(font());
    return QSize(fm.horizontalAdvance(text) + 40, fm.height() + 22);
}

void ToastBox::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF r(0.5, 0.5, width() - 1.0, height() - 1.0);
    p.setPen(QPen(edge, 1.0));
    p.setBrush(bg);
    p.drawRoundedRect(r, 10.0, 10.0);
    p.setPen(fg);
    p.setFont(font());
    p.drawText(r, Qt::AlignCenter, text);
}

ShellWindow::~ShellWindow()
{
    // m_toast 没有父对象（独立置顶窗口），得自己收
    delete m_toast;
    m_toast = nullptr;
}

bool ShellWindow::eventFilter(QObject *obj, QEvent *ev)
{
    if (ev->type() == QEvent::ToolTip)
        return true;            // 直接吞掉，不弹原生白条
    return QWidget::eventFilter(obj, ev);
}

// 窗口自己也要吞 ToolTip：鼠标停在无边框窗口上时，Qt 会用窗口标题弹一条原生白条，
// 最小化还原后它会留在窗口左上角不消失（eventFilter 管不到发给自己事件）。
bool ShellWindow::event(QEvent *ev)
{
    if (ev->type() == QEvent::ToolTip)
        return true;
    return QWidget::event(ev);
}

void ShellWindow::beginDrag()
{
    if (m_dragging)
        return;
    m_dragging = true;
    m_dragOffset = QCursor::pos() - frameGeometry().topLeft();
    m_dragTimer.start();
}

void ShellWindow::onDragTick()
{
#ifdef Q_OS_WIN
    if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
        m_dragging = false;
        m_dragTimer.stop();
        return;
    }
#endif
    move(QCursor::pos() - m_dragOffset);
}

void ShellWindow::minimizeWindow()
{
    showMinimized();
}

void ShellWindow::closeWindow()
{
    close();   // 统一走 closeEvent：有工具在跑会先问（D-QUIT）
}

void ShellWindow::closeEvent(QCloseEvent *ev)
{
    if (m_quitting) {
        ev->accept();
        return;
    }
    const bool running = m_runner && !m_runner->runningIds().isEmpty();
    if (running && settings().value(QStringLiteral("closeConfirm")).toBool(true)) {
        ev->ignore();
        emit closeRequested();      // 网页弹关箱确认
        return;
    }
    if (running) {
        // 「关闭时先确认」关掉了：不弹窗，但工具仍要停干净再退，不能连着子进程一起强杀
        ev->ignore();
        confirmQuit();
        return;
    }
    ev->accept();
}

// 关箱弹窗的主按钮：所有工具停干净了才真退出。
// 退出链本身最多 3s（§7），这里再兜 3.3s——工具卡死也不能让箱子关不掉。
void ShellWindow::confirmQuit()
{
    if (m_quitting)
        return;
    m_quitting = true;
    if (m_runner && !m_runner->runningIds().isEmpty()) {
        m_runner->stopAll();
        if (!m_quitTimer.isActive())
            m_quitTimer.start();
        return;                     // 收尾在 onToolState 里接
    }
    QCoreApplication::quit();
}

// ---------- 导入 / 移除（P5） ----------

void ShellWindow::importPaths(const QStringList &paths)
{
    for (const QString &p : paths) {
        const QFileInfo fi(p);
        const bool zip = fi.isFile()
                         && fi.suffix().compare(QLatin1String("zip"), Qt::CaseInsensitive) == 0;
        QJsonObject r;
        if (!fi.exists()) {
            r.insert(QStringLiteral("error"), QStringLiteral("路径不存在：") + fi.fileName());
        } else if (!fi.isDir() && !zip) {
            r.insert(QStringLiteral("error"), QStringLiteral("只支持文件夹或 .zip：") + fi.fileName());
        } else {
            r = m_lib->importFrom(p, false);
        }
        r.insert(QStringLiteral("path"), p);
        r.insert(QStringLiteral("via"), QStringLiteral("drop"));
        emit importDone(QString::fromUtf8(QJsonDocument(r).toJson(QJsonDocument::Compact)));
    }
}

void ShellWindow::requestRemove(const QString &id)
{
    const QString s = m_runner ? m_runner->stateName(id) : QString();
    if (s == QLatin1String("run") || s == QLatin1String("start")) {
        m_removingId = id;
        m_runner->stop(id);
        if (!m_removeTimer.isActive())
            m_removeTimer.start();  // 兜底 4s：万一进程赖着不退也照移
        return;
    }
    removeToolNow(id);
}

void ShellWindow::removeToolNow(const QString &id)
{
    const QJsonObject r = m_lib->removeTool(id);

    // 工具已不在清单里：它的视图也一起收掉，别留着占内存
    if (QWebEngineView *v = m_toolViews.take(id)) {
        m_toolStack->removeWidget(v);
        v->deleteLater();
    }
    if (m_currentTool == id) {
        m_currentTool.clear();
        m_pendingView = nullptr;
        m_toolHost->hide();
    }

    if (!r.value(QStringLiteral("ok")).toBool()) {
        QJsonObject out = r;
        out.insert(QStringLiteral("via"), QStringLiteral("remove"));
        out.insert(QStringLiteral("id"), id);
        emit importDone(QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact)));
    }
}

void ShellWindow::dragEnterEvent(QDragEnterEvent *ev)
{
    if (ev->mimeData() && ev->mimeData()->hasUrls()) {
        ev->acceptProposedAction();
        return;
    }
    QWidget::dragEnterEvent(ev);
}

void ShellWindow::dragMoveEvent(QDragMoveEvent *ev)
{
    if (ev->mimeData() && ev->mimeData()->hasUrls()) {
        ev->acceptProposedAction();
        return;
    }
    QWidget::dragMoveEvent(ev);
}

void ShellWindow::dropEvent(QDropEvent *ev)
{
    QStringList paths;
    if (ev->mimeData()) {
        for (const QUrl &u : ev->mimeData()->urls()) {
            if (u.isLocalFile())
                paths.append(u.toLocalFile());
        }
    }
    if (paths.isEmpty()) {
        QWidget::dropEvent(ev);
        return;
    }
    ev->acceptProposedAction();
    importPaths(paths);
}

void ShellWindow::setTheme(const QString &theme)
{
    const QString mode = (theme == QLatin1String("dark") || theme == QLatin1String("light")
                          || theme == QLatin1String("system"))
                             ? theme
                             : QStringLiteral("light");
    m_themeMode = mode;
    m_theme = resolveTheme(mode);
    if (m_lib)
        m_lib->setTheme(mode);        // 落盘 shell.json：存原值，system 也照存
    applyThemeToViews();
    applyToastStyle();
    emit themeApplied(m_theme);
}

// 「跟随系统」：Windows「应用」配色是深色就 dark，否则 light
QString ShellWindow::resolveTheme(const QString &mode) const
{
    if (mode != QLatin1String("system"))
        return mode == QLatin1String("dark") ? QStringLiteral("dark") : QStringLiteral("light");
    if (auto *hints = QGuiApplication::styleHints()) {
        if (hints->colorScheme() == Qt::ColorScheme::Dark)
            return QStringLiteral("dark");
    }
    return QStringLiteral("light");
}

QJsonObject ShellWindow::settings() const
{
    return m_lib ? m_lib->settings() : QJsonObject();
}

// D-TOOLPROXY：只给工具 SUSA_PROXY / SUSA_PROXY_MODE 两个变量，// 不碰 HTTP_PROXY 系，也不读 tool.json 的 env/proxyEnv。qputenv 到本进程，子进程继承。
void ShellWindow::applyProxyToToolEnv()
{
    const QJsonObject s = settings();
    const QString type = s.value(QStringLiteral("proxyType")).toString();
    const QString addr = s.value(QStringLiteral("proxyAddr")).toString().trimmed();

    QString mode = QStringLiteral("system");
    QString proxy;
    if (type == QLatin1String("http") || type == QLatin1String("socks5")) {
        if (addr.isEmpty()) {
            mode = QStringLiteral("none");   // 选了代理却没填地址：等同不用，别把坏地址丢给工具
        } else {
            mode = type;
            proxy = type + QStringLiteral("://") + addr;
        }
    } else if (type == QLatin1String("none")) {
        mode = QStringLiteral("none");
    }
    qputenv("SUSA_PROXY", proxy.toUtf8());
    qputenv("SUSA_PROXY_MODE", mode.toUtf8());
    writeLog(QStringLiteral("normal"),
             QStringLiteral("proxy env: mode=%1 addr=%2")
                 .arg(mode, proxy.isEmpty() ? QStringLiteral("-") : proxy));
}

// P6 日志：data\logs\shell-YYYYMMDD.log 只追加。off 不写；detailed 才收详细级别。
void ShellWindow::writeLog(const QString &level, const QString &msg)
{
    if (!m_lib)
        return;
    const QString lv = settings().value(QStringLiteral("logLevel")).toString();
    if (lv == QLatin1String("off"))
        return;
    if (level == QLatin1String("detailed") && lv != QLatin1String("detailed"))
        return;
    QDir().mkpath(m_lib->logDir());
    QFile f(m_lib->logDir() + QStringLiteral("/shell-")
            + QDate::currentDate().toString(QStringLiteral("yyyyMMdd")) + QStringLiteral(".log"));
    if (!f.open(QIODevice::Append | QIODevice::Text))
        return;
    f.write((QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"))
             + QLatin1String(" [") + level + QLatin1String("] ") + msg + QLatin1Char('\n'))
                .toUtf8());
}

// 设置页「测试连接」：按当前代理设置访问一次 api.github.com，超时 4s。
// 同步实现——点按钮时用户本来就在等结果，QEventLoop 让网页那边一句回调拿到答案。
QString ShellWindow::testProxy()
{
    const QJsonObject s = settings();
    const QString type = s.value(QStringLiteral("proxyType")).toString();
    const QString addr = s.value(QStringLiteral("proxyAddr")).toString().trimmed();

    QNetworkAccessManager nam;
    if (type == QLatin1String("http") || type == QLatin1String("socks5")) {
        if (addr.isEmpty())
            return QStringLiteral("{\"ok\":false,\"error\":\"代理地址是空的\"}");
        const int c = addr.lastIndexOf(QLatin1Char(':'));
        if (c <= 0 || c == addr.size() - 1)
            return QStringLiteral("{\"ok\":false,\"error\":\"代理地址要写成 host:port\"}");
        QNetworkProxy p(type == QLatin1String("socks5") ? QNetworkProxy::Socks5Proxy
                                                        : QNetworkProxy::HttpProxy);
        p.setHostName(addr.left(c));
        p.setPort(addr.mid(c + 1).toUShort());
        nam.setProxy(p);
    } else if (type == QLatin1String("none")) {
        nam.setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    }

    QNetworkRequest req(QUrl(QStringLiteral("https://api.github.com/")));
    req.setRawHeader("User-Agent", "SUSA Toolbox");
    QNetworkReply *r = nam.get(req);

    QEventLoop loop;
    QTimer t;
    t.setSingleShot(true);
    connect(&t, &QTimer::timeout, &loop, &QEventLoop::quit);
    connect(r, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QElapsedTimer et;
    et.start();
    t.start(4000);
    loop.exec();

    QJsonObject out;
    if (!r->isFinished()) {
        r->abort();
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), QStringLiteral("连接超时（4 秒）"));
    } else if (r->error() != QNetworkReply::NoError) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), r->errorString());
    } else {
        out.insert(QStringLiteral("ok"), true);
    }
    out.insert(QStringLiteral("ms"), int(et.elapsed()));
    r->deleteLater();
    writeLog(QStringLiteral("normal"),
             QStringLiteral("proxy test: %1")
                 .arg(QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact))));
    return QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact));
}

void ShellWindow::applyThemeToViews()
{
    // 工具页要跟着箱子日夜切。除了 data-theme 属性，还给页面补两份东西：
    //   1) `--susa-*` 三个 CSS 变量（工具作者想精细配色时直接用，不必自己判断主题）
    //   2) 一条兜底样式：`html { color: … }`
    // 为什么要有 2)：工具页是独立文档，颜色不会自动跟着面板走。页面只写
    // `background: transparent` 时，底色透出了宿主面板，但文字若靠继承（或没写 color），
    // 拿的是浏览器默认色 #000 —— 夜间就变成黑字压深底。兜底样式优先级最低，
    // 工具自己写了 color 的地方一律不受影响。
    const bool dark = (m_theme == QLatin1String("dark"));
    const QString txt   = dark ? QStringLiteral("#e8e8ea") : QStringLiteral("#2b2b31");
    const QString txt2  = dark ? QStringLiteral("#8a8a95") : QStringLiteral("#70707a");
    const QString panel = dark ? QStringLiteral("#18171a") : QStringLiteral("#f5f4f2");
    const QString js = themeScriptSource();
    for (QWebEngineView *v : m_toolViews) {
        installThemeScript(v);          // 源码跟着主题变，下一次导航从首帧起就是对的
        v->page()->runJavaScript(js);   // 已经加载好的文档当场改
    }
    applyChrome();          // 面板色底也跟着走
}

// 首帧前的换肤脚本：DocumentCreation 注入时 <html> 往往还没解析出来，
// 所以先试一次，失败就挂 MutationObserver 等它出现——赶在首次绘制之前落到属性上，
// 否则工具页会先用自己的（深色）主题画一帧，再被 loadFinished 后的注入改成浅色，看着就是闪一下。
QString ShellWindow::themeScriptSource() const
{
    const bool dark = (m_theme == QLatin1String("dark"));
    const QString txt   = dark ? QStringLiteral("#e8e8ea") : QStringLiteral("#2b2b31");
    const QString txt2  = dark ? QStringLiteral("#8a8a95") : QStringLiteral("#70707a");
    const QString panel = dark ? QStringLiteral("#18171a") : QStringLiteral("#f5f4f2");
    return QStringLiteral(
        "(function(){"
        "  function apply(){"
        "    var d=document.documentElement;"
        "    if(!d) return false;"
        "    d.dataset.theme='%1';"
        "    d.style.setProperty('--susa-txt','%2');"
        "    d.style.setProperty('--susa-txt2','%3');"
        "    d.style.setProperty('--susa-panel','%4');"
        "    var s=document.getElementById('susa-base');"
        "    if(!s){s=document.createElement('style');s.id='susa-base';"
        "      (document.head||d).appendChild(s);}"
        "    s.textContent='html{color:%2}';"
        "    return true;"
        "  }"
        "  if(apply()) return;"
        "  var mo=new MutationObserver(function(){ if(apply()) mo.disconnect(); });"
        "  mo.observe(document,{childList:true,subtree:true});"
        "})();")
        .arg(m_theme, txt, txt2, panel);
}

void ShellWindow::installThemeScript(QWebEngineView *v)
{
    QWebEngineScriptCollection &col = v->page()->scripts();
    const QString name = QStringLiteral("susa-theme");
    const QList<QWebEngineScript> old = col.find(name);
    for (const QWebEngineScript &s : old)
        col.remove(s);
    QWebEngineScript sc;
    sc.setName(name);
    sc.setInjectionPoint(QWebEngineScript::DocumentCreation);
    sc.setWorldId(QWebEngineScript::MainWorld);
    sc.setRunsOnSubFrames(false);
    sc.setSourceCode(themeScriptSource());
    col.insert(sc);
}

void ShellWindow::openUrl(const QString &url)
{
    QDesktopServices::openUrl(QUrl(url));
}

// ---------- 工具进程 + 视图（P3） ----------

QWebEngineView *ShellWindow::ensureView(const QString &id)
{
    if (QWebEngineView *v = m_toolViews.value(id))
        return v;

    // 工具视图保持透明：圆角由页面里的 #susa-chrome-bg 画（12px），视图一旦不透明
    // 就会铺出一个矩形，四角立刻变尖。首开闪不闪由「没就绪不 show」保证，不靠改底色。
    auto *v = new DropView(m_toolHost);
    connect(v, &DropView::pathsDropped, this, &ShellWindow::importPaths);
    v->setAttribute(Qt::WA_TranslucentBackground);
    v->setStyleSheet(QStringLiteral("QWebEngineView{background:transparent;}"));
    v->page()->setBackgroundColor(Qt::transparent);
    v->setContextMenuPolicy(Qt::NoContextMenu);
    // 工具页也不许弹原生 ToolTip：Chromium 递上来的 ToolTip 会让窗口左上角浮出
    // 一块白条（内容＝页面标题），和外壳页同一个坑。
    v->installEventFilter(this);
    // 视图自己的窗口标题也会被系统拿去画左上角那条白块，一律清空并锁死。
    v->setWindowTitle(QString());
    connect(v->page(), &QWebEnginePage::titleChanged, v, [] {});
    connect(v->page(), &QWebEnginePage::titleChanged, v, [v] { v->setWindowTitle(QString()); });
    if (auto *qw = v->findChild<QQuickWidget*>())
        qw->setClearColor(Qt::transparent);

    m_toolViews.insert(id, v);
    m_toolStack->addWidget(v);
    installThemeScript(v);      // 每次导航都从首帧起就是箱子当前主题
    connect(v, &QWebEngineView::loadFinished, this, [this, v, id](bool ok) {
        writeLog(QStringLiteral("normal"),
                 QStringLiteral("view loadFinished: %1 ok=%2").arg(id).arg(ok ? 1 : 0));
        if (!ok)
            return;
        v->setWindowTitle(QString());   // 页面加载后 Qt 会再把 title 灌回来
        applyThemeToViews();
        m_viewLoaded.insert(id);
        if (v != m_toolStack->currentWidget() || m_currentTool != id)
            return;                     // 后台页自己加载完，不露脸
        // 内容已经出来了才露脸：这一刻起宿主可见，第一帧就是成品，不会再有空面板
        if (!m_hideTimer.isActive() && !m_switchTimer.isActive()) {
            revealView(v, id);   // 先置透明再 show + 淡入
            return;
        }
        markViewReady(id);
    });
    applyChrome();
    return v;
}

// 只负责"把该工具的视图放到台前"。可被 syncChrome 反复调用，必须幂等：
// 不拉进程、不重复显示、不产生任何窗口。
void ShellWindow::showTool(const QString &id)
{
    ToolInfo t;
    if (!m_lib->toolInfo(id, &t) || !t.valid)
        return;

    QWebEngineView *v = ensureView(id);
    QWebEngineView *old = qobject_cast<QWebEngineView *>(m_toolStack->currentWidget());
    m_currentTool = id;
    m_pendingView = v;
    writeLog(QStringLiteral("normal"),
             QStringLiteral("showTool %1 host=%2 loaded=%3 hide=%4 switch=%5")
                 .arg(id)
                 .arg(m_toolHost->isVisible() ? 1 : 0)
                 .arg(m_viewLoaded.contains(id) ? 1 : 0)
                 .arg(m_hideTimer.isActive() ? 1 : 0)
                 .arg(m_switchTimer.isActive() ? 1 : 0));

    if (m_hideTimer.isActive()) {
        // 刚被判「离开」但还没真收起：直接换页、把淡出接回淡入，不重做整段 400ms 入场
        m_hideTimer.stop();
        m_switchTimer.stop();
        m_switchTo = nullptr;
        m_toolStack->setCurrentWidget(v);
        revealView(v, id);
        applyThrottle();
        return;
    }

    if (!m_toolHost->isVisible()) {
        m_toolStack->setCurrentWidget(v);
        // 推迟露脸：宿主一旦 show，底下那片网页就全看见了。等页面内容真的出来再 show，
        // 用户看到的第一帧就是工具本身，而不是一帧空面板。
        if (m_viewLoaded.contains(id)) {
            revealView(v, id);           // 已加载过的工具：内容现成，等外壳撕完这一拍再淡入
        } else {
            // 兜底计时器必须保证在跑：上次的 pending 没清干净时单发定时器可能早已停掉，
            // 只判 m_readyPending != id 会漏掉重启，工具起得慢就永远等不到放行。
            m_readyPending = id;         // 等 loadFinished 或 1.5s 兜底
            m_viewReadyTimer.start();
        }
        applyThrottle();
        return;
    }

    m_toolHost->show();
    m_toolHost->raise();

    if (old && old != v) {
        // 工具页 → 工具页：旧视图淡出 400ms，到点再换页、新视图淡入。
        // 绝不能在这里 setCurrentWidget —— 那样旧内容会一帧消失，和外壳页的 400ms 出/入完全脱节。
        if (!m_switchTimer.isActive()) {
            fadeOutView(old);
            m_switchTimer.start();
        }
        m_switchTo = v;
        return;   // 冻结留到换页之后（applyThrottle 在 finishViewSwitch 里），别冻住正在淡出的旧视图
    }

    m_switchTimer.stop();
    m_switchTo = nullptr;
    m_toolStack->setCurrentWidget(v);
    markViewReady(id);
    applyThrottle();
}

// 只有"用户点了某个工具"才走这里：ghost / err 时拉一次进程。
// 放在 showTool 里会让「启动即退出」的工具形成 状态变化→同步→再启动 的死循环。
void ShellWindow::startTool(const QString &id)
{
    ToolInfo t;
    if (!m_lib->toolInfo(id, &t) || !t.valid)
        return;

    const QString state = m_runner->stateName(id);
    if (state != QLatin1String("ghost") && state != QLatin1String("err"))
        return;

    const QString dir = m_lib->toolsDir() + QLatin1Char('/') + t.dir;
    const QString workdir = t.workdir.isEmpty() ? dir : (dir + QLatin1Char('/') + t.workdir);
    applyProxyToToolEnv();          // 起进程前刷新一次：设置里刚改的代理要立刻生效
    writeLog(QStringLiteral("normal"), QStringLiteral("start tool: %1 (%2)").arg(id, t.entry));
    m_runner->start(id, dir + QLatin1Char('/') + t.entry, t.args, workdir);
}

void ShellWindow::hideTools()
{
    const QString leaving = m_currentTool;
    m_currentTool.clear();
    m_pendingView = nullptr;
    m_viewReadyTimer.stop();          // 还没露脸就被切走：兜底放行也一并取消
    m_readyPending.clear();
    m_switchTimer.stop();             // 工具页→工具页的换页也一并取消
    m_switchTo = nullptr;

    if (!m_toolHost->isVisible()) {
        applyThrottle();
        return;
    }

    QWebEngineView *v = m_toolViews.value(leaving);
    if (!v) {
        m_toolHost->hide();
        applyThrottle();
        return;
    }
    // 让工具页自己 400ms 淡出，底下已经到齐的新页同时被揭出来
    fadeOutView(v);
    m_hideTimer.start();
    applyThrottle();
}

QColor ShellWindow::panelColor() const
{
    return m_theme == QLatin1String("dark") ? QColor(0x18, 0x17, 0x1a)
                                            : QColor(0xf5, 0xf4, 0xf2);
}

// 视图已露脸：告诉网页"可以切过去了"。只对还在等的那一个生效，重复调用无副作用。
// 唯一的「露脸」入口：先让文档全透明，再 show + 400ms 淡入。
// QWebEngineView 一 show 就参与合成，紧跟着再调 fadeInView 会先露出 1~2 帧实心内容，
// 观感就是「工具界面啪一下直接出现、没有渐变」，和外壳那 400ms 过渡完全对不上。
//
// 注意必须先 animation='none' 再设 opacity：上一次的 `susa-fadein ... both` 还挂在
// documentElement 上，animation-fill-mode:both 会把它钉在终态 opacity:1，
// **动画的优先级高于内联 style** —— 只写 opacity:'0' 是无效的，show 那一帧依旧是实心。
void ShellWindow::revealView(QWebEngineView *v, const QString &id)
{
    if (!v)
        return;
    // 同一只在等这一拍的视图重复进来（showTool 与 toolViewReady 会各调一次），
    // 再排一遍会把刚被回执清掉的状态又设回去，1500ms 兜底到点再 show 一次 → 重播淡入。
    if (v == m_revealView && id == m_revealId)
        return;
    QPointer<QWebEngineView> guard(v);
    // 跨层（外壳页 ↔ 工具视图）两段对齐：
    //   0–400ms   外壳「撕」旧页；工具视图此时不可见，没有可撕的东西
    //   400–800ms 外壳「贴」工具页，工具视图同一时刻淡入，两边各 400ms
    // 但「同一时刻」不能靠两边各数一个 400ms 来对——起点不同（一次 WebChannel 往返的差），
    // 实测页头会先到、内容后到。所以这里只发令（markViewReady），视图露脸交给
    // onShellSwapped：网页把目标页贴回台前的那一帧回调过来，两边才算真正同一起点。
    // 工具页里换工具也走同一条握手（用户定的节奏：通道 3 在 400–800ms 淡入）：
    // 网页先把旧页头/旧内容淡出 400ms，到点换内容并回执，视图才 show + 淡入。
    v->page()->runJavaScript(
        QStringLiteral(
            "(function(){var d=document.documentElement;if(!d)return;"
            "d.style.animation='none';"      // 先摘掉 fill:both 留下的终态
            "d.style.opacity='0';"
            "void d.offsetWidth;})();"),     // 强制重算，确保这一帧就是透明的
        [this, guard, id](const QVariant &) {
            if (!guard || guard != m_toolStack->currentWidget())
                return;
            // 回执先到、视图后到（工具起得慢）：壳已经让出位置，视图一就绪就露脸。
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (m_shellReadyId == id && m_shellReadyMs > 0 && now - m_shellReadyMs < 3000) {
                showViewNow(guard);
                markViewReady(id);       // 兜底：网页若还没落页，这一发让它落
                return;
            }
            // 否则排队等回执。两条计时器各数各的会差一次 WebChannel 往返，
            // 页头先到、内容后到——那正是「标题先跳一下」。时钟交给网页。
            // 先挂好待露脸的视图再发令：发令之后网页随时可能立刻回执。
            m_revealView = guard;
            m_revealId = id;
            m_revealTimer.start();           // 网页万一不回执（脚本异常/切页被打断）也要露脸
            markViewReady(id);               // 发令：外壳开始撕旧页（跨层）或淡出旧内容（页内）
        });
}

void ShellWindow::showViewNow(QWebEngineView *v)
{
    if (!v || v != m_toolStack->currentWidget())
        return;
    m_toolHost->show();
    m_toolHost->raise();
    fadeInView(v);
    writeLog(QStringLiteral("normal"), QStringLiteral("view show: %1").arg(m_currentTool));
}

// 网页把目标页「贴」回台前（`.page.on` 加上的那一帧）时的回执：
// 只有这一刻才让视图露脸，页头与内容同帧起跑。
void ShellWindow::onShellSwapped(const QString &id)
{
    writeLog(QStringLiteral("normal"),
             QStringLiteral("shell swapped: %1 (reveal=%2)").arg(id, m_revealId));
    if (!id.isEmpty()) {
        // 记一笔「壳已为这个工具让出位置」：视图若晚到，就绪时凭这条立即露脸，
        // 不必再等一次回执（页内换工具时这就是常态）。
        m_shellReadyId = id;
        m_shellReadyMs = QDateTime::currentMSecsSinceEpoch();
    }
    if (m_revealId.isEmpty() || id != m_revealId)
        return;
    m_revealTimer.stop();
    QWebEngineView *v = m_revealView;
    m_revealView = nullptr;
    m_revealId.clear();
    showViewNow(v);
}

void ShellWindow::markViewReady(const QString &id)
{
    if (id.isEmpty())
        return;
    writeLog(QStringLiteral("normal"),
             QStringLiteral("view ready: %1 (pending=%2, current=%3)").arg(id, m_readyPending, m_currentTool));
    // 迟到的 ready 会带着别的工具的名义进来（日志里见过 view ready: bilidown 而 pending=demo-crash）。
    // 网页侧靠判等挡住了，源头也堵掉：只对当前工具报就绪。
    if (id != m_currentTool)
        return;
    if (m_readyPending == id) {
        m_viewReadyTimer.stop();
        m_readyPending.clear();
    }
    emit toolViewReady(id);
}

// 圆角交给页面自己画（CSS border-radius，抗锯齿），不用窗口区域裁剪：
// setMask / SetWindowRgn 是 1 位的，12px 圆角会被栅格成一圈硬锯齿，看着像把角削平了。
// 宿主因此保持透明、不填底色，页面圆角外的四个角透出的就是外壳页 .stage 的圆角。
void ShellWindow::applyChrome()
{
    for (QWebEngineView *v : m_toolViews)
        applyPageChrome(v);
}

void ShellWindow::applyPageChrome(QWebEngineView *v)
{
    if (!v)
        return;
    // 面板色底不能画在 body 上：html 背景为 transparent 时，body 的背景会"传播"成画布背景，
    // 从而绕过 body 的 border-radius（圆角就没了）。改用一个 fixed 铺满的垫底层来画底 + 圆角。
    const QString js = QStringLiteral(
        "(function(){"
        "var st=document.getElementById('susa-chrome-css');"
        "if(!st){st=document.createElement('style');st.id='susa-chrome-css';"
        "(document.head||document.documentElement).appendChild(st);}"
        "st.textContent='html{background:transparent!important;}"
        "body{background:transparent!important;margin:0;}';"
        "var bg=document.getElementById('susa-chrome-bg');"
        "if(!bg){bg=document.createElement('div');bg.id='susa-chrome-bg';"
        "bg.style.cssText='position:fixed;left:14px;top:14px;right:14px;bottom:14px;"
        "z-index:-1;pointer-events:none;border-radius:12px;"
        "box-shadow:0 0 0 1px rgba(255,255,255,.22),0 0 20px rgba(255,255,255,.10),"
        "0 16px 36px rgba(0,0,0,.20);';"
        "(document.body||document.documentElement).appendChild(bg);}"
        "bg.style.background='%1';"
        "var ring=document.getElementById('susa-ring');"
        "if(!ring){ring=document.createElement('div');ring.id='susa-ring';"
        "ring.style.cssText='position:fixed;left:0;top:0;right:0;bottom:0;z-index:60;"
        "pointer-events:none;border-radius:12px;"
        "box-shadow:inset 0 0 0 1px rgba(255,255,255,.20),"
        "inset 0 0 18px rgba(255,255,255,.13),"
        "inset 0 0 42px rgba(0,0,0,.10);';"
        "(document.body||document.documentElement).appendChild(ring);}"
        "})();").arg(panelColor().name());
    v->page()->runJavaScript(js);
}

// 工具页自己淡入 400ms：过渡全部发生在页面内部，箱子不需要任何遮罩窗口。
// 用 CSS 动画而不是 rAF 改 opacity——页面在后台（宿主隐藏）时 rAF 会被节流，
// 起始的 opacity:0 可能永远等不到归 1，页面就再也显示不出来。
void ShellWindow::fadeInView(QWebEngineView *v)
{
    if (!v)
        return;
    static const char *kJs =
        "(function(){var d=document.documentElement;if(!d)return;"
        "if(!document.head){d.style.opacity='1';return;}"   // 兜底：别把页面永远留在全透明
        "var id='susa-fadein-style';"
        "if(!document.getElementById(id)){"
        "var s=document.createElement('style');s.id=id;"
        "s.textContent='@keyframes susa-fadein{from{opacity:0}to{opacity:1}}';"
        "document.head.appendChild(s);}"
        "d.style.animation='none';void d.offsetWidth;"
        "d.style.animation='susa-fadein .4s cubic-bezier(.4,0,.2,1) both';})();";
    v->page()->runJavaScript(QString::fromLatin1(kJs));
}

// 和 fadeInView 对称：视图自己 400ms 退场，退完由 m_hideTimer 收起宿主。
// 这样"出工具页"不再是硬切，底下已经到齐的外壳页会被这段淡出揭开。
void ShellWindow::fadeOutView(QWebEngineView *v)
{
    if (!v)
        return;
    static const char *kJs =
        "(function(){var d=document.documentElement;if(!d||!document.head)return;"
        "var id='susa-fadeout-style';"
        "if(!document.getElementById(id)){"
        "var s=document.createElement('style');s.id=id;"
        "s.textContent='@keyframes susa-fadeout{from{opacity:1}to{opacity:0}}';"
        "document.head.appendChild(s);}"
        "d.style.animation='none';void d.offsetWidth;"
        "d.style.animation='susa-fadeout .4s cubic-bezier(.4,0,.2,1) both';})();";
    v->page()->runJavaScript(QString::fromLatin1(kJs));
}

// 工具页 → 工具页：旧视图已经退完，这里才真正换页，再让新视图 400ms 淡入。
void ShellWindow::finishViewSwitch()
{
    if (!m_switchTo)
        return;
    QWebEngineView *v = m_switchTo;
    m_switchTo = nullptr;
    if (m_toolStack->indexOf(v) < 0)
        return;
    m_toolStack->setCurrentWidget(v);

    const QString s = m_currentTool.isEmpty() ? QString() : m_runner->stateName(m_currentTool);
    const bool live = (s == QLatin1String("run") || s == QLatin1String("start")
                       || s == QLatin1String("stopping"));
    if (live) {
        revealView(v, m_currentTool);   // 先置透明再淡入，别让新页实心抢一帧
    } else {
        // 新工具没在跑：视图是空页，别让它压住外壳页的占位文案。
        // 但网页那边还在等 toolViewReady，不放行就永远卡在旧页面。
        m_toolHost->hide();
        markViewReady(m_currentTool);
    }
    applyThrottle();
}

// 最小化期间不允许有任何可见残留；还原后把工具页接回来。
void ShellWindow::paintEvent(QPaintEvent *ev)
{
    // layered 窗口下 Qt 只上传脏区；用 Source 合成把整窗真正擦成透明，不留残影。
    QPainter p(this);
    p.setCompositionMode(QPainter::CompositionMode_Source);
    p.fillRect(ev->rect(), Qt::transparent);
}

void ShellWindow::changeEvent(QEvent *ev)
{
    QWidget::changeEvent(ev);
    if (ev->type() != QEvent::WindowStateChange)
        return;

    if (isMinimized()) {
        QToolTip::hideText();
        return;
    }
    QToolTip::hideText();
    // WebEngine 在 layered 窗口里被最小化后，还原时会把一块页面 tile 合成到 (0,0)，
    // 留下左上角那条白底旧标题。切换一次页面底色即可逼它重建整块 surface。

    update();               // 让 paintEvent 把整窗擦一遍
}

// D-BG：开启后把「不是当前显示」的工具页冻结，省下它们的渲染与定时器开销。
void ShellWindow::applyThrottle()
{
    for (auto it = m_toolViews.cbegin(); it != m_toolViews.cend(); ++it) {
        QWebEngineView *v = it.value();
        // 是否"当前页"只看指到谁：宿主还没 show 的那几百毫秒里，当前页不能被冻掉，
        // 否则首帧要等到解冻后才渲染，露脸时又是一片空白。
        const bool isCurrent = (it.key() == m_currentTool);
        if (!m_bgThrottle || isCurrent) {
            v->page()->setLifecycleState(QWebEnginePage::LifecycleState::Active);
        } else {
            v->page()->setLifecycleState(QWebEnginePage::LifecycleState::Frozen);
        }
    }
}

void ShellWindow::setHomeVisible(bool on)
{
    m_homeVisible = on;
    if (on) {
        pushMemory();
        m_memTimer.start(2000);
    } else {
        m_memTimer.stop();
    }
}

void ShellWindow::setBgThrottle(bool on)
{
    m_bgThrottle = on;
    applyThrottle();
}

QString ShellWindow::memoryJson() const
{
    return m_runner->memoryJson();
}

void ShellWindow::pushMemory()
{
    if (!m_homeVisible)
        return;
    emit memoryChanged(m_runner->memoryJson());
}


void ShellWindow::stopTool(const QString &id)
{
    m_runner->stop(id);
}

QString ShellWindow::toolStatesJson() const
{
    QJsonObject o;
    for (const ToolInfo &t : m_lib->tools())
        o.insert(t.id, m_runner->stateName(t.id));
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void ShellWindow::onToolState(const QString &id, const QString &state, int port)
{
    // 关箱收尾：最后一个工具退掉才真正退出（closeEvent 已经拦过一次）
    if (m_quitting && m_runner->runningIds().isEmpty()) {
        m_quitTimer.stop();
        QCoreApplication::quit();
        return;
    }

    // 移除收尾：进程真退了才动目录
    if (!m_removingId.isEmpty() && id == m_removingId
        && (state == QLatin1String("ghost") || state == QLatin1String("err"))) {
        m_removeTimer.stop();
        const QString rid = m_removingId;
        m_removingId.clear();
        removeToolNow(rid);
    }

    if (QWebEngineView *v = m_toolViews.value(id)) {
        if (state == QLatin1String("run") && port > 0) {
            const QUrl url(QStringLiteral("http://127.0.0.1:%1/").arg(port));
            if (v->url() != url) {
                m_viewLoaded.remove(id);   // 换新端口＝新文档：等它 loadFinished 再露脸
                v->load(url);
            }
        }
    }

    if (id == m_currentTool) {
        const bool live = (state == QLatin1String("run") || state == QLatin1String("start")
                           || state == QLatin1String("stopping"));
        if (live) {
            m_pendingView = m_toolViews.value(id);
            // 同一端口重开不会再有 loadFinished（url 没变、不重新 load）：内容现成，统一走露脸入口
            if (QWebEngineView *v = m_pendingView) {
                if (!m_toolHost->isVisible() && m_viewLoaded.contains(id)
                    && v == m_toolStack->currentWidget()) {
                    revealView(v, id);
                }
            }
        } else {
            if (m_readyPending == id)
                markViewReady(id);         // 起不来 / 已停：照样放行，让网页进去看故障页
            // 工具页→工具页的换页仍在进行（旧视图正淡出）：交给 finishViewSwitch 收尾，
            // 这里直接 hide 会把还在淡出的旧内容一帧砍掉。
            if (m_toolHost->isVisible() && !m_switchTimer.isActive()) {
                // 工具没跑起来：先把当前视图淡出，再收起宿主，露出外壳工具页的占位文案。
                if (auto *cur = qobject_cast<QWebEngineView *>(m_toolStack->currentWidget())) {
                    fadeOutView(cur);
                    m_hideTimer.start();
                } else {
                    m_toolHost->hide();
                }
            }
        }
        applyThrottle();
    }

    emit toolStateChanged(id, state);
    if (m_homeVisible)
        pushMemory();
}


// ---------- ShellBridge ----------

ShellBridge::ShellBridge(ShellWindow *win, QObject *parent)
    : QObject(parent), m_win(win)
{
    if (auto *lib = win->library())
        connect(lib, &ToolLibrary::changed, this,
                [this, lib] { emit toolsChanged(lib->toolsJson()); });
    connect(win, &ShellWindow::toolStateChanged, this, &ShellBridge::toolState);
    connect(win, &ShellWindow::toolViewReady, this, &ShellBridge::toolViewReady);
    connect(win, &ShellWindow::memoryChanged, this, &ShellBridge::memory);
    connect(win, &ShellWindow::closeRequested, this, &ShellBridge::closeAsked);
    connect(win, &ShellWindow::importDone, this, &ShellBridge::importResult);
    connect(win, &ShellWindow::themeApplied, this, &ShellBridge::themeChanged);
    if (auto *lib = win->library())
        connect(lib, &ToolLibrary::changed, this, [this, lib] {
            emit pendingChanged(lib->pendingJson());
        });
}

QString ShellBridge::theme() const { return m_win->themeName(); }

void ShellBridge::setHomeVisible(bool on) { m_win->setHomeVisible(on); }
void ShellBridge::setBgThrottle(bool on)
{
    m_win->setBgThrottle(on);
    if (auto *lib = m_win->library())
        lib->setBgThrottle(on);
}
QString ShellBridge::memoryJson() { return m_win->memoryJson(); }

void ShellBridge::beginDrag()      { m_win->beginDrag(); }
void ShellBridge::minimizeWindow() { m_win->minimizeWindow(); }
void ShellBridge::closeWindow()    { m_win->closeWindow(); }
void ShellBridge::setTheme(const QString &theme)
{
    m_win->setTheme(theme);
    emit themeChanged(m_win->themeName());
}
void ShellBridge::openUrl(const QString &url)    { m_win->openUrl(url); }

QString ShellBridge::toolsJson()
{
    return m_win->library() ? m_win->library()->toolsJson() : QStringLiteral("[]");
}

void ShellBridge::saveOrder(const QString &idsJson)
{
    const QJsonDocument doc = QJsonDocument::fromJson(idsJson.toUtf8());
    QStringList ids;
    for (const QJsonValue &v : doc.array())
        ids.append(v.toString());
    if (m_win->library())
        m_win->library()->saveOrder(ids);
}

void ShellBridge::saveColor(const QString &id, const QString &color)
{
    if (m_win->library())
        m_win->library()->setColor(id, color);
}

void ShellBridge::rescan()
{
    if (m_win->library())
        m_win->library()->scan();
}

void ShellBridge::showTool(const QString &id) { m_win->showTool(id); }
void ShellBridge::startTool(const QString &id) { m_win->startTool(id); }
void ShellBridge::hideTools()                 { m_win->hideTools(); }
void ShellBridge::stopTool(const QString &id) { m_win->stopTool(id); }
void ShellBridge::shellSwapped(const QString &id) { m_win->onShellSwapped(id); }
QString ShellBridge::toolStatesJson()         { return m_win->toolStatesJson(); }

// ---------- P5：关箱 / 导入 / 移除 / 颜色 ----------

namespace {

// 导入结果统一带上发起方式（pick / drop）与原始路径：
// 冲突时网页拿 path 回来重试「覆盖安装」，拖放失败时网页只弹一句 toast。
QString importResultJson(const QJsonObject &r, const QString &path, const char *via)
{
    QJsonObject o = r;
    o.insert(QStringLiteral("path"), path);
    o.insert(QStringLiteral("via"), QString::fromLatin1(via));
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

} // namespace

void ShellBridge::confirmQuit() { m_win->confirmQuit(); }

// 只负责选路径：真正的导入交给 importPath，
// 这样网页可以先弹「正在导入」，再发起会阻塞的复制。
QString ShellBridge::pickImportFolder()
{
    const QString dir = QFileDialog::getExistingDirectory(
        m_win, QStringLiteral("选择工具文件夹"), QString(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (dir.isEmpty())
        return QStringLiteral("{\"cancel\":true}");
    QJsonObject o;
    o.insert(QStringLiteral("path"), dir);
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QString ShellBridge::pickImportZip()
{
    const QString zip = QFileDialog::getOpenFileName(
        m_win, QStringLiteral("选择工具压缩包"), QString(),
        QStringLiteral("Zip 压缩包 (*.zip)"));
    if (zip.isEmpty())
        return QStringLiteral("{\"cancel\":true}");
    QJsonObject o;
    o.insert(QStringLiteral("path"), zip);
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QString ShellBridge::importPath(const QString &path, bool overwrite)
{
    auto *lib = m_win->library();
    if (!lib)
        return QStringLiteral("{\"error\":\"本地库没准备好\"}");
    if (path.isEmpty())
        return QStringLiteral("{\"cancel\":true}");
    return importResultJson(lib->importFrom(path, overwrite), path, "pick");
}

void ShellBridge::removeTool(const QString &id) { m_win->requestRemove(id); }

QString ShellBridge::pickColor(const QString &id, const QString &current)
{
    QColor init(current);
    if (!init.isValid())
        init = QColor(0xe0, 0x52, 0x4e);
    const QColor c = QColorDialog::getColor(init, m_win, QStringLiteral("卡片颜色"));
    if (!c.isValid())
        return QString();
    const QString hex = c.name(QColor::HexRgb);
    if (auto *lib = m_win->library())
        lib->setColor(id, hex);
    return hex;
}

QString ShellBridge::pendingJson()
{
    auto *lib = m_win->library();
    return lib ? lib->pendingJson() : QStringLiteral("[]");
}

void ShellBridge::adoptPending(const QString &idsJson)
{
    auto *lib = m_win->library();
    if (!lib)
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(idsJson.toUtf8());
    QStringList ids;
    for (const QJsonValue &v : doc.array())
        ids.append(v.toString());
    lib->adoptPending(ids);
    emit pendingChanged(lib->pendingJson());
}

// 顶部小提示：网页只负责说要显示什么，尺寸/位置/淡入淡出都在 Qt 侧
void ShellBridge::toast(const QString &msg)
{
    m_win->showToast(msg);
}

// ---------- P6：设置 ----------

QString ShellBridge::settingsJson()
{
    QJsonObject o;
    o.insert(QStringLiteral("settings"), m_win->settings());
    if (auto *lib = m_win->library()) {
        o.insert(QStringLiteral("version"), ToolLibrary::shellVersion());
        QJsonObject dirs;
        dirs.insert(QStringLiteral("data"),
                    QCoreApplication::applicationDirPath() + QStringLiteral("/data"));
        dirs.insert(QStringLiteral("tools"), lib->toolsDir());
        dirs.insert(QStringLiteral("trash"), lib->trashDir());
        dirs.insert(QStringLiteral("logs"), lib->logDir());
        o.insert(QStringLiteral("dirs"), dirs);
    }
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void ShellBridge::setSetting(const QString &key, const QVariant &value)
{
    auto *lib = m_win->library();
    if (!lib)
        return;
    lib->setSetting(key, value);        // 先落盘
    // 三个要立刻见效的键：主题重刷、后台降频、代理刷新进程环境
    if (key == QLatin1String("theme")) {
        m_win->setTheme(value.toString());
    } else if (key == QLatin1String("bgThrottle")) {
        m_win->setBgThrottle(value.toBool());
    } else if (key == QLatin1String("proxyType") || key == QLatin1String("proxyAddr")) {
        m_win->applyProxyToToolEnv();
    }
    m_win->writeLog(QStringLiteral("normal"),
                    QStringLiteral("setting %1 = %2").arg(key, value.toString()));
}

void ShellBridge::resetSettings()
{
    auto *lib = m_win->library();
    if (!lib)
        return;
    lib->resetSettings();
    const QJsonObject s = lib->settings();
    m_win->setBgThrottle(s.value(QStringLiteral("bgThrottle")).toBool());
    m_win->setTheme(s.value(QStringLiteral("theme")).toString());
    m_win->applyProxyToToolEnv();
    m_win->writeLog(QStringLiteral("normal"), QStringLiteral("settings reset"));
}

QString ShellBridge::testProxy()
{
    return m_win->testProxy();
}

QString ShellBridge::openDir(const QString &which)
{
    auto *lib = m_win->library();
    if (!lib)
        return QStringLiteral("{\"ok\":false}");
    QString p;
    if (which == QLatin1String("tools"))
        p = lib->toolsDir();
    else if (which == QLatin1String("trash"))
        p = lib->trashDir();
    else if (which == QLatin1String("logs"))
        p = lib->logDir();
    else
        p = QCoreApplication::applicationDirPath() + QStringLiteral("/data");
    QDir().mkpath(p);
    const bool ok = QDesktopServices::openUrl(QUrl::fromLocalFile(p));
    if (!ok)
        m_win->showToast(QStringLiteral("打不开这个目录"));
    QJsonObject o;
    o.insert(QStringLiteral("ok"), ok);
    o.insert(QStringLiteral("path"), p);
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

namespace {

// 补一位数字版本：a > b 返回 1，相等 0，小 -1。按 semver 2.0：先比主版本，
// 再比预发布标识；有预发布后缀的小于同号正式版（0.1.0-alpha.1 < 0.1.0）。
int semverCmp(const QString &lhs, const QString &rhs)
{
    auto split = [](QString v) {
        v = v.trimmed();
        if (v.startsWith(QLatin1Char('v'), Qt::CaseInsensitive))
            v.remove(0, 1);
        const int dash = v.indexOf(QLatin1Char('-'));
        const QStringList nums = (dash < 0 ? v : v.left(dash)).split(QLatin1Char('.'));
        const QStringList pre =
            dash < 0 ? QStringList() : v.mid(dash + 1).split(QLatin1Char('.'));
        return qMakePair(nums, pre);
    };
    const auto a = split(lhs);
    const auto b = split(rhs);
    for (int i = 0; i < qMax(a.first.size(), b.first.size()); ++i) {
        const int x = i < a.first.size() ? a.first.at(i).toInt() : 0;
        const int y = i < b.first.size() ? b.first.at(i).toInt() : 0;
        if (x != y)
            return x < y ? -1 : 1;
    }
    if (a.second.isEmpty() && b.second.isEmpty())
        return 0;
    if (a.second.isEmpty())
        return 1;    // 正式版 > 同号预发布
    if (b.second.isEmpty())
        return -1;
    for (int i = 0; i < qMax(a.second.size(), b.second.size()); ++i) {
        if (i >= a.second.size())
            return -1;    // 短的预发布更小（alpha < alpha.1）
        if (i >= b.second.size())
            return 1;
        const QString x = a.second.at(i);
        const QString y = b.second.at(i);
        bool xNum = false;
        bool yNum = false;
        const int xi = x.toInt(&xNum);
        const int yi = y.toInt(&yNum);
        if (xNum && yNum) {
            if (xi != yi)
                return xi < yi ? -1 : 1;
        } else if (xNum != yNum) {
            return xNum ? -1 : 1;    // 数字标识 < 字母标识
        } else if (x != y) {
            return x.compare(y) < 0 ? -1 : 1;
        }
    }
    return 0;
}

}   // namespace

namespace {

// 把设置里的代理翻成 QNetworkProxy：none 就是不代理（直连）
QNetworkProxy proxyFromSettings(const QJsonObject &s)
{
    const QString type = s.value(QStringLiteral("proxyType")).toString();
    const QString addr = s.value(QStringLiteral("proxyAddr")).toString().trimmed();
    if ((type == QLatin1String("http") || type == QLatin1String("socks5")) && !addr.isEmpty()) {
        const int c = addr.lastIndexOf(QLatin1Char(':'));
        if (c > 0 && c < addr.size() - 1) {
            QNetworkProxy p(type == QLatin1String("socks5") ? QNetworkProxy::Socks5Proxy
                                                            : QNetworkProxy::HttpProxy);
            p.setHostName(addr.left(c));
            p.setPort(addr.mid(c + 1).toUShort());
            return p;
        }
    }
    return QNetworkProxy(QNetworkProxy::NoProxy);
}

}   // namespace

// 查 GitHub Releases（P7）：列表接口默认含 pre-release，/releases/latest 会跳过它们
QString ShellBridge::checkUpdate()
{
    const QJsonObject s = m_win->settings();
    const QString token = s.value(QStringLiteral("ghToken")).toString().trimmed();

    QNetworkAccessManager nam;
    nam.setProxy(proxyFromSettings(s));   // 系统代理开关关着，必须按设置自己接，否则 github.com 直连超时
    QNetworkRequest req(QUrl(QStringLiteral(
        "https://api.github.com/repos/Susa0720/SUSA-Toolbox/releases?per_page=5")));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("SUSA Toolbox"));
    req.setRawHeader("Accept", "application/vnd.github+json");
    if (!token.isEmpty())
        req.setRawHeader("Authorization", "Bearer " + token.toUtf8());

    QNetworkReply *reply = nam.get(req);
    QEventLoop loop;
    QTimer tick;
    tick.setSingleShot(true);
    QObject::connect(&tick, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    tick.start(8000);
    loop.exec();
    if (!reply->isFinished())
        reply->abort();

    QJsonObject o;
    const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();

    if (code == 200) {
        QJsonObject rel;
        const QJsonArray list = QJsonDocument::fromJson(body).array();
        for (const QJsonValue &v : list) {
            const QJsonObject r = v.toObject();
            if (!r.value(QStringLiteral("draft")).toBool()) {   // 草稿不算发布
                rel = r;
                break;
            }
        }
        if (rel.isEmpty()) {
            o.insert(QStringLiteral("ok"), false);
            o.insert(QStringLiteral("error"), QStringLiteral("仓库里还没有发布"));
        } else {
            QString tag = rel.value(QStringLiteral("tag_name")).toString();
            if (tag.startsWith(QLatin1Char('v'), Qt::CaseInsensitive))
                tag.remove(0, 1);
            // 只认 win64 包；同一 Release 里可能还有源码包
            QJsonObject asset;
            const QJsonArray assets = rel.value(QStringLiteral("assets")).toArray();
            for (const QJsonValue &av : assets) {
                const QJsonObject a = av.toObject();
                if (a.value(QStringLiteral("name")).toString().endsWith(
                        QStringLiteral("-win64.zip"))) {
                    asset = a;
                    break;
                }
            }
            QString sha;
            const QString digest = asset.value(QStringLiteral("digest")).toString();
            if (digest.startsWith(QStringLiteral("sha256:")))
                sha = digest.mid(7);

            const QString current = QCoreApplication::applicationVersion();
            o.insert(QStringLiteral("ok"), true);
            o.insert(QStringLiteral("latest"), tag);
            o.insert(QStringLiteral("current"), current);
            o.insert(QStringLiteral("hasUpdate"), semverCmp(tag, current) > 0);
            o.insert(QStringLiteral("url"), rel.value(QStringLiteral("html_url")).toString());
            o.insert(QStringLiteral("notes"), rel.value(QStringLiteral("body")).toString());
            o.insert(QStringLiteral("published"),
                     rel.value(QStringLiteral("published_at")).toString());
            o.insert(QStringLiteral("prerelease"), rel.value(QStringLiteral("prerelease")).toBool());
            o.insert(QStringLiteral("assetName"), asset.value(QStringLiteral("name")).toString());
            o.insert(QStringLiteral("assetSize"), asset.value(QStringLiteral("size")).toDouble());
            o.insert(QStringLiteral("assetUrl"),
                     asset.value(QStringLiteral("browser_download_url")).toString());
            o.insert(QStringLiteral("assetSha"), sha);
            setSetting(QStringLiteral("lastCheck"),
                       QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")));
        }
    } else {
        const QString msg = QString::fromUtf8(body);
        o.insert(QStringLiteral("ok"), false);
        if (code == 404)
            o.insert(QStringLiteral("error"), QStringLiteral("仓库或 Release 还没建"));
        else if (code == 401)
            o.insert(QStringLiteral("error"),
                     QStringLiteral("Token 无效或无权限，把设置里的 Token 清空再试"));
        else if (code == 403 || code == 429)
            o.insert(QStringLiteral("error"),
                     msg.contains(QStringLiteral("rate limit"), Qt::CaseInsensitive)
                         ? QStringLiteral("GitHub 接口限流（匿名每小时 60 次），填个 Token 或稍后再试")
                         : QStringLiteral("Token 无效或无权限"));
        else if (reply->error() != QNetworkReply::NoError)
            o.insert(QStringLiteral("error"), reply->errorString());
        else
            o.insert(QStringLiteral("error"), QStringLiteral("HTTP %1").arg(code));
    }
    m_win->writeLog(QStringLiteral("normal"),
                    QStringLiteral("update check: %1")
                        .arg(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact))));
    reply->deleteLater();
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

namespace {

// 发给网页的更新事件：phase = start / progress / ready / error / busy / blocked
QString updateEventJson(const char *phase, const QJsonObject &extra = QJsonObject())
{
    QJsonObject o = extra;
    o.insert(QStringLiteral("phase"), QString::fromLatin1(phase));
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

}   // namespace

// P7 第二段：交系统 curl.exe 下新版本包到 updates\<tag>\
// （QNetworkAccessManager 走用户这种 HTTP 代理会间歇卡死，curl 稳、还自带断点续传）
void ShellBridge::downloadUpdate(const QString &tag, const QString &url, const QString &sha)
{
    if (m_dlProc) {
        emit updateEvent(updateEventJson("busy"));
        return;
    }
    if (tag.isEmpty() || url.isEmpty()) {
        emit updateEvent(updateEventJson("error", {{QStringLiteral("error"), QStringLiteral("缺少下载地址")}}));
        return;
    }

    QString curl = QStandardPaths::findExecutable(QStringLiteral("curl"));
    if (curl.isEmpty())
        curl = QStringLiteral("C:/Windows/System32/curl.exe");
    if (!QFile::exists(curl)) {
        emit updateEvent(updateEventJson("error", {{QStringLiteral("error"), QStringLiteral("系统里找不到 curl，下载更新用不了")}}));
        return;
    }

    const QString dir = QCoreApplication::applicationDirPath() + QStringLiteral("/updates/") + tag;
    QDir().mkpath(dir);
    const QString name = QFileInfo(QUrl(url).path()).fileName();
    m_dlTag = tag;
    m_dlSha = sha.trimmed().toLower();
    m_dlUrl = url;
    m_dlPath = dir + QLatin1Char('/') + (name.isEmpty() ? QStringLiteral("update.zip") : name);
    m_dlGot = 0;
    m_dlTotal = 0;

    QStringList args{QStringLiteral("-L"), QStringLiteral("--fail"), QStringLiteral("--silent"),
                     QStringLiteral("--show-error"), QStringLiteral("-C"), QStringLiteral("-"),
                     QStringLiteral("-o"), m_dlPath};
    const QJsonObject s = m_win->settings();
    const QString type = s.value(QStringLiteral("proxyType")).toString();
    const QString addr = s.value(QStringLiteral("proxyAddr")).toString().trimmed();
    if ((type == QLatin1String("http") || type == QLatin1String("socks5")) && !addr.isEmpty()) {
        const QString scheme = type == QLatin1String("socks5") ? QStringLiteral("socks5h")
                                                               : QStringLiteral("http");
        args << QStringLiteral("--proxy")
             << (addr.contains(QStringLiteral("://")) ? addr : scheme + QStringLiteral("://") + addr);
    } else {
        args << QStringLiteral("--noproxy") << QStringLiteral("*");   // 设置里没开代理就别被环境变量带走
    }
    args << url;

    m_dlProc = new QProcess(this);
    QObject::connect(m_dlProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                     [this](int code, QProcess::ExitStatus st) { onDownloadDone(code, st); });

    if (!m_dlPoll) {
        m_dlPoll = new QTimer(this);
        QObject::connect(m_dlPoll, &QTimer::timeout, this, &ShellBridge::onDownloadPoll);
    }
    m_dlPoll->start(500);

    emit updateEvent(updateEventJson("start", {{QStringLiteral("tag"), tag},
                                              {QStringLiteral("path"), m_dlPath}}));
    m_dlProc->start(curl, args);
}

// 每 0.5 秒看一次文件长了多少：curl 自己不报进度，看文件最实在
void ShellBridge::onDownloadPoll()
{
    QFileInfo fi(m_dlPath);
    const qint64 got = fi.exists() ? fi.size() : 0;
    if (got == m_dlGot)
        return;
    m_dlGot = got;
    emit updateEvent(updateEventJson(
        "progress", {{QStringLiteral("got"), static_cast<double>(m_dlGot)},
                     {QStringLiteral("total"), static_cast<double>(m_dlTotal)}}));
}

void ShellBridge::onDownloadDone(int code, int status)
{
    if (m_dlPoll)
        m_dlPoll->stop();
    const QString err = m_dlProc
                            ? QString::fromLocal8Bit(m_dlProc->readAllStandardError()).trimmed()
                            : QString();
    if (m_dlProc) {
        m_dlProc->deleteLater();
        m_dlProc = nullptr;
    }
    const QFileInfo fi(m_dlPath);
    const qint64 size = fi.exists() ? fi.size() : 0;

    QString failed;
    if (code != 0 || (status != QProcess::NormalExit && status != QProcess::CrashExit))
        failed = err.isEmpty() ? QStringLiteral("下载中断（curl 退出码 %1）").arg(code) : err;
    else if (status == QProcess::CrashExit || !fi.exists())
        failed = QStringLiteral("下载失败：文件没落盘");
    else if (!m_dlSha.isEmpty()) {
        QFile file(m_dlPath);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        if (!file.open(QIODevice::ReadOnly)) {
            failed = QStringLiteral("校验时读不到下载的文件");
        } else {
            while (!file.atEnd())
                hash.addData(file.read(1 << 20));
            file.close();
            if (QString::fromLatin1(hash.result().toHex()) != m_dlSha)
                failed = QStringLiteral("下载的文件校验不通过（可能被截断或网络换过内容）");
        }
    }

    if (!failed.isEmpty()) {
        QFile::remove(m_dlPath);             // 坏包不留在 updates 里
        m_win->writeLog(QStringLiteral("normal"), QStringLiteral("update download failed: ") + failed);
        emit updateEvent(updateEventJson("error", {{QStringLiteral("error"), failed}}));
        return;
    }

    m_dlGot = size;
    m_win->writeLog(QStringLiteral("normal"),
                    QStringLiteral("update downloaded: %1 (%2 bytes)").arg(m_dlPath).arg(size));
    emit updateEvent(updateEventJson("ready", {{QStringLiteral("tag"), m_dlTag},
                                               {QStringLiteral("path"), m_dlPath},
                                               {QStringLiteral("size"), static_cast<double>(size)}}));
}
// P7 第三段：把更新交给 SusaUpdater.exe（等本进程退出后覆盖），然后自己退
void ShellBridge::installUpdate()
{
    const QString root = QCoreApplication::applicationDirPath();
    const QString exe = root + QStringLiteral("/SusaUpdater.exe");
    if (m_dlPath.isEmpty() || !QFile::exists(m_dlPath)) {
        emit updateEvent(updateEventJson("error", {{QStringLiteral("error"), QStringLiteral("更新包不在了，重新下载一次")}}));
        return;
    }
    if (!QFile::exists(exe)) {
        emit updateEvent(updateEventJson("error", {{QStringLiteral("error"), QStringLiteral("缺 SusaUpdater.exe，装不了")}}));
        return;
    }
    // 有工具在跑就先别动：交接后它们会被强杀
    const QString states = m_win->toolStatesJson();
    if (states.contains(QStringLiteral("\"run\""))) {
        emit updateEvent(updateEventJson("blocked"));
        m_win->showToast(QStringLiteral("先关掉正在运行的工具，再装更新"));
        return;
    }
    QStringList args{
        QStringLiteral("--root"), root,
        QStringLiteral("--package"), m_dlPath,
        QStringLiteral("--tag"), m_dlTag,
        // 当前版本：更新器用它拦「下载到的包比现在还旧」的情况
        QStringLiteral("--current"), QCoreApplication::applicationVersion(),
        QStringLiteral("--wait-pid"), QString::number(QCoreApplication::applicationPid()),
        QStringLiteral("--relaunch"), QStringLiteral("SUSA Toolbox.exe"),
    };
    const bool started = QProcess::startDetached(exe, args, root);
    m_win->writeLog(QStringLiteral("normal"),
                    QStringLiteral("update handoff: %1 → %2").arg(started ? "ok" : "fail", m_dlPath));
    if (!started) {
        emit updateEvent(updateEventJson("error", {{QStringLiteral("error"), QStringLiteral("起不了 SusaUpdater.exe")}}));
        return;
    }
    emit updateEvent(updateEventJson("installing", {{QStringLiteral("tag"), m_dlTag}}));
    QTimer::singleShot(200, qApp, &QCoreApplication::quit);
}

// 验一次 Token：查 rate_limit 拿配额（匿名 60/h，带 Token 5000/h）
QString ShellBridge::verifyToken(){
    const QString token = m_win->settings().value(QStringLiteral("ghToken")).toString().trimmed();
    QJsonObject o;
    if (token.isEmpty()) {
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("error"), QStringLiteral("还没填 Token"));
        return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
    }

    QNetworkAccessManager nam;
    QNetworkRequest req(QUrl(QStringLiteral("https://api.github.com/rate_limit")));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("SUSA Toolbox"));
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setRawHeader("Authorization", "Bearer " + token.toUtf8());

    QNetworkReply *reply = nam.get(req);
    QEventLoop loop;
    QTimer tick;
    tick.setSingleShot(true);
    QObject::connect(&tick, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    tick.start(8000);
    loop.exec();
    if (!reply->isFinished())
        reply->abort();

    const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    if (code == 200) {
        const QJsonObject core =
            QJsonDocument::fromJson(body).object().value(QStringLiteral("resources"))
                .toObject().value(QStringLiteral("core")).toObject();
        o.insert(QStringLiteral("ok"), true);
        o.insert(QStringLiteral("remaining"), core.value(QStringLiteral("remaining")).toInt());
        o.insert(QStringLiteral("limit"), core.value(QStringLiteral("limit")).toInt());
    } else {
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("error"),
                 code == 401 ? QStringLiteral("Token 无效")
                             : QStringLiteral("验证失败（HTTP %1）").arg(code));
    }
    reply->deleteLater();
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void ShellBridge::copyText(const QString &text)
{
    QGuiApplication::clipboard()->setText(text);
    m_win->writeLog(QStringLiteral("normal"),
                    QStringLiteral("token copied to clipboard (%1 chars)").arg(text.size()));
}

