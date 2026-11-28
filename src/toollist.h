#pragma once

#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>

// 一个工具目录的解析结果。valid=false 时 error 是第一条失败原因（plan §4.1 的七步校验）。
struct ToolInfo
{
    QString dir;          // tools\<dir> 的目录名
    QString id;
    QString name;
    QString description;
    QString entry;
    QStringList args;
    QString workdir;
    QString icon;         // 图标 data URI；空 = 用网页内置的默认图
    bool valid = true;
    QString error;
};

// 一个候选目录的校验结果（§7.1 七步，一次只报第一条）。
// conflict=true 表示前五步都过了、只差「id 不冲突」——导入时这不是错误，是要问用户覆盖。
struct ImportCheck
{
    bool ok = false;
    bool conflict = false;
    QString error;
    ToolInfo info;
};

// 工具清单：扫 tools\、校验 tool.json、维护 shell.json 里的 order / colors。
// P5 起也负责导入（复制进 tools\）与移除（移到 data\trash\）。
class ToolLibrary : public QObject
{
    Q_OBJECT

public:
    explicit ToolLibrary(const QString &rootDir, QObject *parent = nullptr);

    static QString shellVersion();                 // 箱子版本，minShell 校验用

    void scan();                                   // 扫盘 + 套用 order/colors
    QString toolsJson() const;                     // 给网页的快照（JSON 数组）
    void saveOrder(const QStringList &ids);        // 落盘顺序，然后重扫
    void setColor(const QString &id, const QString &color);
    QString theme() const;                         // "light" / "dark"，存在 shell.json
    void setTheme(const QString &theme);
    bool bgThrottle() const;                       // D-BG：切走后给后台工具降频，默认关
    void setBgThrottle(bool on);

    // ---- P6：设置（shell.json 的 settings 对象，6 键） ----
    QJsonObject settings() const;                  // 已合并默认值，并兼容 P4 的顶层 theme/bgThrottle
    void setSetting(const QString &key, const QVariant &v);   // 单键落盘（值没变就不写盘）
    void resetSettings();                          // 只恢复设置项，不动 order / colors
    QString logDir() const;                        // data\logs
    const QList<ToolInfo> &tools() const { return m_tools; }
    bool toolInfo(const QString &id, ToolInfo *out) const;

    QString toolsDir() const;
    QString configPath() const;
    QString trashDir() const;                      // data\trash\（D6）

    // ---- P5：导入 / 移除 / 未登记工具（§7.1） ----
    static ImportCheck checkDir(const QString &dirPath, const QStringList &takenIds);
    QJsonObject importFrom(const QString &path, bool overwrite);  // {ok|conflict|error, id, name}
    QJsonObject removeTool(const QString &id);                    // {ok, error, trash}
    QString pendingJson() const;                                  // 未登记但合法的工具 [{id,dir,name}]
    void adoptPending(const QStringList &ids);                    // 「全部添加」：登记进 order

signals:
    void changed();

private:
    void loadConfig();
    void saveConfig();
    QString colorOf(const QString &id) const;
    static bool readJson(const QString &path, QJsonObject *out);
    static bool versionAtLeast(const QString &v, const QString &min);
    QStringList orderedIds() const;

    QString m_root;
    QJsonObject m_cfg;
    QList<ToolInfo> m_tools;
};
