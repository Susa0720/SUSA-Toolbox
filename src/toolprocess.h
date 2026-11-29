#pragma once

#include <QHash>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

// 一个工具进程：拉起 → 读 stdout 的 PORT= → 探活 → 运行；停下走优雅退出链。
class ToolProcess : public QObject
{
    Q_OBJECT

public:
    enum State { Stopped, Starting, Running, Stopping, Failed };

    ToolProcess(const QString &id, QObject *parent = nullptr);
    ~ToolProcess() override;

    void start(const QString &program, const QStringList &args, const QString &workdir);
    void stop();

    State state() const { return m_state; }
    int port() const { return m_port; }
    QString stateName() const;
    qint64 memoryBytes() const;      // 整棵进程树（Job 内所有 pid）的 WorkingSetSize 之和

signals:
    void stateChanged();
    void output(const QString &id, const QString &line);   // 工具 stdout 逐行，给 detailed 日志用

private slots:
    void onReadyRead();
    void onFinished(int code, QProcess::ExitStatus status);
    void onProbeTimeout();
    void onKillTimeout();            // 优雅退出链：2s 后 terminate、再 1s 后 kill 整棵树

private:
    void setState(State s);
    void probe();
    void killTree();

    QString m_id;
    void *m_job = nullptr;          // HANDLE：每工具一个 Job，收进程树用
    QProcess *m_proc = nullptr;
    QTimer *m_probeTimer = nullptr;
    QTimer *m_killTimer = nullptr;  // 退出链定时器：成员而非 singleShot，便于作废
    QNetworkAccessManager *m_net = nullptr;
    QNetworkReply *m_reply = nullptr;
    QString m_buf;
    QString m_proxy;
    State m_state = Stopped;
    int m_port = 0;
    int m_probeTries = 0;
    int m_gen = 0;                  // 代际号：start() 必 ++，旧一代的延迟动作自动作废
    int m_killGen = 0;              // 当前这条退出链所属的代
    int m_killStep = 0;             // 0 = 等 2s 后 terminate，1 = 等 1s 后 kill
    bool m_stopping = false;
};

// 进程表：按 id 管 ToolProcess。
class ToolRunner : public QObject
{
    Q_OBJECT

public:
    explicit ToolRunner(QObject *parent = nullptr);
    ~ToolRunner() override;

    void start(const QString &id, const QString &program, const QStringList &args, const QString &workdir);
    void stop(const QString &id);
    void stopAll();

    QString stateName(const QString &id) const;
    int port(const QString &id) const;
    QStringList runningIds() const;          // 当前 state 非 Stopped 的
    QString memoryJson() const;              // {id: bytes}，给主页运行卡用

signals:
    void stateChanged(const QString &id, const QString &state, int port);
    void output(const QString &id, const QString &line);

private:
    QHash<QString, ToolProcess *> m_procs;
};
