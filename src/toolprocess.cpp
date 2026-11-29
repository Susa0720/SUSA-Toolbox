#include "toolprocess.h"

#include <QCoreApplication>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>
#include <QtDebug>

#ifdef Q_OS_WIN
#  include <windows.h>
#  include <psapi.h>
#endif

namespace {

#ifdef Q_OS_WIN
// 每个工具一个 Job：①KILL_ON_JOB_CLOSE 让箱子被强杀时整棵树一起死；
// ②TerminateJobObject 是唯一能一次杀掉「cmd.exe + 它拉起的 python」的手段。
HANDLE makeJob()
{
    HANDLE h = CreateJobObjectW(nullptr, nullptr);
    if (!h) {
        qWarning("createJob: failed err=%lu", GetLastError());
        return nullptr;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(h, JobObjectExtendedLimitInformation, &info, sizeof(info));
    return h;
}

void assignJob(HANDLE job, qint64 pid)
{
    if (!job)
        return;
    HANDLE proc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!proc) {
        qWarning("assignJob: OpenProcess(%lld) failed err=%lu", static_cast<long long>(pid), GetLastError());
        return;
    }
    if (!AssignProcessToJobObject(job, proc))
        qWarning("assignJob: Assign failed err=%lu", GetLastError());
    CloseHandle(proc);
}
#endif

} // namespace

ToolProcess::ToolProcess(const QString &id, QObject *parent)
    : QObject(parent), m_id(id)
{
    m_probeTimer = new QTimer(this);
    m_probeTimer->setInterval(250);
    connect(m_probeTimer, &QTimer::timeout, this, &ToolProcess::onProbeTimeout);

    m_killTimer = new QTimer(this);
    m_killTimer->setSingleShot(true);
    connect(m_killTimer, &QTimer::timeout, this, &ToolProcess::onKillTimeout);

    m_net = new QNetworkAccessManager(this);

    m_proxy = qEnvironmentVariable("SUSA_PROXY");
}

ToolProcess::~ToolProcess()
{
    killTree();
}

void ToolProcess::killTree()
{
    if (m_proc && m_proc->state() != QProcess::NotRunning) {
        m_proc->kill();
        m_proc->waitForFinished(1000);
    }
#ifdef Q_OS_WIN
    if (m_job) {
        TerminateJobObject(static_cast<HANDLE>(m_job), 1);   // 连 cmd.exe 拉起的孙子进程一起收
        CloseHandle(static_cast<HANDLE>(m_job));
        m_job = nullptr;
    }
#endif
}

// 整棵树的常驻内存：枚举 Job 里的所有 pid，逐个取 WorkingSetSize 再求和。
// 必须走 Job 而不是只看 m_proc——run.bat 拉起的 python 是 cmd.exe 的子进程。
qint64 ToolProcess::memoryBytes() const
{
#ifdef Q_OS_WIN
    if (!m_job)
        return 0;
    // JOBOBJECT_BASIC_PROCESS_ID_LIST 是变长结构，要自己按 N 个 pid 开缓冲
    char buf[sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 63 * sizeof(ULONG_PTR)] = {};
    auto *ids = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST *>(buf);
    ids->NumberOfAssignedProcesses = 64;
    if (!QueryInformationJobObject(static_cast<HANDLE>(m_job), JobObjectBasicProcessIdList,
                                   ids, sizeof(buf), nullptr))
        return 0;
    const DWORD n = qMin<DWORD>(ids->NumberOfProcessIdsInList, 64);

    qint64 total = 0;
    for (DWORD i = 0; i < n; ++i) {
        const ULONG_PTR pid = ids->ProcessIdList[i];
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
        if (!h)
            continue;
        PROCESS_MEMORY_COUNTERS_EX pmc = {};
        DWORD need = 0;
        if (K32GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc),
                                    sizeof(pmc))) {
            total += static_cast<qint64>(pmc.WorkingSetSize);
        }
        CloseHandle(h);
    }
    return total;
#else
    return 0;
#endif
}

QString ToolProcess::stateName() const
{    switch (m_state) {
    case Starting: return QStringLiteral("start");
    case Running:  return QStringLiteral("run");
    case Stopping: return QStringLiteral("stopping");
    case Failed:   return QStringLiteral("err");
    case Stopped:
    default:       return QStringLiteral("ghost");
    }
}

void ToolProcess::setState(State s)
{
    if (m_state == s)
        return;
    m_state = s;
    emit stateChanged();
}

void ToolProcess::start(const QString &program, const QStringList &args, const QString &workdir)
{
    if (m_state == Stopping)
        return;                        // 还没关干净：不许插队重启（否则延迟链会打到新进程上）
    if (m_proc && m_proc->state() != QProcess::NotRunning)
        return;

    m_buf.clear();
    m_port = 0;
    m_probeTries = 0;
    m_stopping = false;
    m_killTimer->stop();
    m_killStep = 0;
    ++m_gen;                           // 上一代的退出链从此刻起作废

    delete m_proc;
    m_proc = new QProcess(this);
    m_proc->setProgram(program);
    m_proc->setArguments(args);
    if (!workdir.isEmpty())
        m_proc->setWorkingDirectory(workdir);
    m_proc->setProcessChannelMode(QProcess::SeparateChannels);

    // 代理只用约定的两个变量，不注入 HTTP_PROXY 等标准变量（plan §4 第 6 条）
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("SUSA_PROXY"), qEnvironmentVariable("SUSA_PROXY"));
    env.insert(QStringLiteral("SUSA_PROXY_MODE"), qEnvironmentVariable("SUSA_PROXY_MODE"));
    m_proc->setProcessEnvironment(env);

    connect(m_proc, &QProcess::readyReadStandardOutput, this, &ToolProcess::onReadyRead);
    connect(m_proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &ToolProcess::onFinished);

    m_proc->start();
    if (!m_proc->waitForStarted(3000)) {
        qWarning("tool %s: start failed (%s)", qPrintable(m_id), qPrintable(m_proc->errorString()));
        setState(Failed);
        return;
    }
#ifdef Q_OS_WIN
    if (!m_job)
        m_job = makeJob();
    assignJob(static_cast<HANDLE>(m_job), m_proc->processId());
#endif
    setState(Starting);
}

void ToolProcess::onReadyRead()
{
    if (!m_proc)
        return;
    m_buf += QString::fromUtf8(m_proc->readAllStandardOutput());

    // stdout 归箱子所有：只认第一行 ^PORT=(\d+)$，之后的不再关心
    while (m_buf.contains(QLatin1Char('\n'))) {
        const int nl = m_buf.indexOf(QLatin1Char('\n'));
        const QString line = m_buf.left(nl).trimmed();
        m_buf.remove(0, nl + 1);

        if (!line.isEmpty())
            emit output(m_id, line);

        static const QRegularExpression re(QStringLiteral("^PORT=(\\d+)$"));
        const auto m = re.match(line);
        if (m.hasMatch() && m_port == 0) {
            m_port = m.captured(1).toInt();
            m_probeTries = 0;
            m_probeTimer->start();
            probe();
        }
    }
}

void ToolProcess::probe()
{
    if (m_port <= 0)
        return;
    QNetworkRequest req(QUrl(QStringLiteral("http://127.0.0.1:%1/").arg(m_port)));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    m_reply = m_net->get(req);
    // 捕获局部指针，不认成员：abort() 会同步 emit finished，成员那时可能已被置空
    QNetworkReply *r = m_reply;
    connect(r, &QNetworkReply::finished, this, [this, r] {
        r->deleteLater();
        if (m_reply == r)
            m_reply = nullptr;
        if (m_state == Stopped || m_state == Stopping || m_state == Failed)
            return;                    // 已经关掉/正在关：别再把它拉回 Running
        if (r->error() != QNetworkReply::NoError)
            return;
        m_probeTimer->stop();
        setState(Running);
    });
}

void ToolProcess::onProbeTimeout()
{
    if (m_state == Running) {
        m_probeTimer->stop();
        return;
    }
    if (m_reply)
        return;                       // 上一次请求还没回来
    if (++m_probeTries > 120) {       // 30 秒还不通 → 判失败
        m_probeTimer->stop();
        setState(Failed);
        return;
    }
    probe();
}

void ToolProcess::stop()
{
    if (m_state == Stopping)
        return;                        // 幂等：已经在关了

    m_probeTimer->stop();
    // 先摘成员再 abort：abort() 在栈内就同步 emit finished，回调会把 m_reply 置空
    if (QNetworkReply *r = m_reply) {
        m_reply = nullptr;
        r->abort();
        r->deleteLater();
    }

    if (!m_proc || m_proc->state() == QProcess::NotRunning) {
        ++m_gen;                       // 作废未走完的退出链
        m_killTimer->stop();
        m_killStep = 0;
        m_stopping = false;
        setState(Stopped);
        return;
    }

    m_stopping = true;
    setState(Stopping);                // 立刻表态：UI 别再把这个工具当成还能点开
    m_proc->closeWriteChannel();

    // 优雅退出链：关 stdin → 2s → terminate → 1s → 整棵进程树 TerminateJobObject
    m_killGen = ++m_gen;               // 这条链只属于当前代
    m_killStep = 0;
    m_killTimer->start(2000);
}

void ToolProcess::onKillTimeout()
{
    if (m_killGen != m_gen)
        return;                        // 这一代已被 start() 作废
    if (!m_proc || m_proc->state() == QProcess::NotRunning)
        return;
    if (m_killStep == 0) {
        m_proc->terminate();
        m_killStep = 1;
        m_killTimer->start(1000);
        return;
    }
#ifdef Q_OS_WIN
    if (m_job) {
        TerminateJobObject(static_cast<HANDLE>(m_job), 1);
        return;                        // 树死光后 onFinished 会收尾
    }
#endif
    m_proc->kill();
}

void ToolProcess::onFinished(int code, QProcess::ExitStatus status)
{
    if (sender() != m_proc)
        return;                        // 旧进程（已 delete）的尾巴，不认
    m_probeTimer->stop();
    m_killTimer->stop();
    m_killStep = 0;
    if (QNetworkReply *r = m_reply) {
        m_reply = nullptr;
        r->abort();
        r->deleteLater();
    }
    m_port = 0;

    if (m_stopping || m_state == Stopping) {
        m_stopping = false;
        setState(Stopped);            // 正常关掉
    } else if (status == QProcess::CrashExit || code != 0) {
        setState(Failed);             // 自己死了 → 红灯
    } else {
        setState(Stopped);
    }
}

// ---------- ToolRunner ----------

ToolRunner::ToolRunner(QObject *parent) : QObject(parent) {}

ToolRunner::~ToolRunner()
{
    stopAll();
}

void ToolRunner::start(const QString &id, const QString &program, const QStringList &args, const QString &workdir)
{
    ToolProcess *p = m_procs.value(id);
    if (!p) {
        p = new ToolProcess(id, this);
        m_procs.insert(id, p);
        connect(p, &ToolProcess::stateChanged, this, [this, p, id] {
            emit stateChanged(id, p->stateName(), p->port());
        });
        connect(p, &ToolProcess::output, this, &ToolRunner::output);
    }
    if (p->state() == ToolProcess::Starting || p->state() == ToolProcess::Running
        || p->state() == ToolProcess::Stopping)
        return;
    p->start(program, args, workdir);
    emit stateChanged(id, p->stateName(), p->port());
}

void ToolRunner::stop(const QString &id)
{
    if (ToolProcess *p = m_procs.value(id))
        p->stop();
}

void ToolRunner::stopAll()
{
    for (ToolProcess *p : m_procs)
        p->stop();
}

QString ToolRunner::stateName(const QString &id) const
{
    ToolProcess *p = m_procs.value(id);
    return p ? p->stateName() : QStringLiteral("ghost");
}

int ToolRunner::port(const QString &id) const
{
    ToolProcess *p = m_procs.value(id);
    return p ? p->port() : 0;
}

QStringList ToolRunner::runningIds() const
{
    QStringList ids;
    for (auto it = m_procs.cbegin(); it != m_procs.cend(); ++it) {
        if (it.value()->state() == ToolProcess::Running
            || it.value()->state() == ToolProcess::Starting)
            ids.append(it.key());
    }
    return ids;
}

QString ToolRunner::memoryJson() const
{
    QJsonObject o;
    for (auto it = m_procs.cbegin(); it != m_procs.cend(); ++it)
        o.insert(it.key(), static_cast<double>(it.value()->memoryBytes()));
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}
