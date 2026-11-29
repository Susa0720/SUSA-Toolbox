#include "toollist.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QBuffer>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTemporaryDir>
#include <algorithm>

namespace {

const char *kIdPattern = "^[a-z0-9_-]{1,32}$";

QString firstString(const QJsonObject &o, const char *key)
{
    const QJsonValue v = o.value(QLatin1String(key));
    return v.isString() ? v.toString().trimmed() : QString();
}

// 工具图标 → data URI。网页是 qrc:/ 页面，读不了盘上的 file://，
// 所以图标在这里读进来、缩到 128px、转 PNG 后塞进 JSON（每张几 KB）。
// declared 非空时优先用它（tool.json 的 icon 字段），否则按常见文件名找。
QString iconDataUri(const QString &toolDir, const QString &declared)
{
    const QDir d(toolDir);
    QStringList candidates;
    if (!declared.isEmpty())
        candidates << declared;
    candidates << QStringLiteral("icon.png") << QStringLiteral("icon.svg")
               << QStringLiteral("icon.jpg") << QStringLiteral("icon.jpeg")
               << QStringLiteral("icon.webp") << QStringLiteral("icon.ico");

    for (const QString &rel : candidates) {
        if (rel.isEmpty())
            continue;
        const QFileInfo fi(d.filePath(rel));
        if (!fi.isFile() || !fi.exists())
            continue;
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QByteArray raw = f.readAll();
        f.close();
        if (raw.isEmpty())
            continue;

        // SVG 不缩放，原样当矢量图给网页
        if (fi.suffix().compare(QLatin1String("svg"), Qt::CaseInsensitive) == 0)
            return QStringLiteral("data:image/svg+xml;base64,")
                 + QString::fromLatin1(raw.toBase64());

        QImage img;
        if (!img.loadFromData(raw))
            continue;
        if (img.width() > 128 || img.height() > 128)
            img = img.scaled(128, 128, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        QByteArray png;
        QBuffer buf(&png);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "PNG");
        if (png.isEmpty())
            continue;
        return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(png.toBase64());
    }
    return QString();
}

// 目录整体复制（导入用）。目标里同名文件先删再写，做完才 rename 成正式目录。
bool copyDirRecursive(const QString &src, const QString &dst)
{
    QDir s(src);
    if (!s.exists())
        return false;
    if (!QDir().mkpath(dst))
        return false;
    const QFileInfoList entries =
        s.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden);
    for (const QFileInfo &fi : entries) {
        const QString to = dst + QLatin1Char('/') + fi.fileName();
        if (fi.isDir()) {
            if (!copyDirRecursive(fi.absoluteFilePath(), to))
                return false;
        } else {
            QFile::remove(to);
            if (!QFile::copy(fi.absoluteFilePath(), to))
                return false;
        }
    }
    return true;
}

// zip 解出来后找工具根：根本身有 tool.json 就用根，否则只在第一层子目录里找（不再深挖）
QString findToolRoot(const QString &root)
{
    if (QFile::exists(root + QStringLiteral("/tool.json")))
        return root;
    const QDir d(root);
    const QStringList subs = d.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString &sub : subs) {
        if (sub.startsWith(QLatin1Char('.')) || sub == QLatin1String("__MACOSX"))
            continue;
        const QString p = d.filePath(sub);
        if (QFile::exists(p + QStringLiteral("/tool.json")))
            return p;
    }
    return QString();
}

// P6：设置项的出厂值。key 与 §9.1 一一对应，缺一个都会让网页拿到 null。
QJsonObject defaultSettings()
{
    QJsonObject o;
    o.insert(QStringLiteral("closeConfirm"), true);
    o.insert(QStringLiteral("bgThrottle"), false);
    o.insert(QStringLiteral("theme"), QStringLiteral("light"));   // light / dark / system
    o.insert(QStringLiteral("proxyType"), QStringLiteral("none"));
    o.insert(QStringLiteral("proxyAddr"), QString());
    o.insert(QStringLiteral("logLevel"), QStringLiteral("normal"));
    // 更新组：三个开关 + 更新源相关
    o.insert(QStringLiteral("checkOnStart"), true);
    o.insert(QStringLiteral("autoDownload"), false);
    o.insert(QStringLiteral("autoInstall"), false);
    o.insert(QStringLiteral("ghToken"), QString());                // 只读 Token，可留空
    o.insert(QStringLiteral("lastCheck"), QString());              // "yyyy-MM-dd HH:mm"，空＝从未
    o.insert(QStringLiteral("ignoredVersion"), QString());         // 用户点 × 忽略掉的版本号
    o.insert(QStringLiteral("shortcutDone"), false);             // 桌面快捷方式是否已生成过
    return o;
}

} // namespace

ToolLibrary::ToolLibrary(const QString &rootDir, QObject *parent)
    : QObject(parent), m_root(rootDir)
{
    QDir().mkpath(toolsDir());
    QDir().mkpath(m_root + QStringLiteral("/data"));
    loadConfig();
}

QString ToolLibrary::shellVersion()
{
    return QStringLiteral("0.1.0-alpha.3");   // 与设置页「关于」保持一致
}

QString ToolLibrary::toolsDir() const
{
    return m_root + QStringLiteral("/tools");
}

QString ToolLibrary::configPath() const
{
    return m_root + QStringLiteral("/data/shell.json");
}

bool ToolLibrary::readJson(const QString &path, QJsonObject *out)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject())
        return false;
    *out = doc.object();
    return true;
}

// "1.2.10" vs "1.2.9"：逐段数字比，缺段当 0；非数字段直接按字符串比
bool ToolLibrary::versionAtLeast(const QString &v, const QString &min)
{
    if (min.isEmpty())
        return true;
    const QStringList a = v.split(QLatin1Char('.'));
    const QStringList b = min.split(QLatin1Char('.'));
    for (int i = 0; i < qMax(a.size(), b.size()); ++i) {
        const QString x = i < a.size() ? a.at(i) : QStringLiteral("0");
        const QString y = i < b.size() ? b.at(i) : QStringLiteral("0");
        bool okx = false, oky = false;
        const int nx = x.toInt(&okx), ny = y.toInt(&oky);
        if (okx && oky) {
            if (nx != ny)
                return nx > ny;
        } else if (x != y) {
            return x > y;
        }
    }
    return true;
}

void ToolLibrary::loadConfig()
{
    m_cfg = QJsonObject();
    if (!readJson(configPath(), &m_cfg)) {
        m_cfg = QJsonObject();
        m_cfg.insert(QStringLiteral("version"), 1);
    }
    // P4 时代 theme / bgThrottle 躺在顶层；P6 统一收进 settings。
    // 只在首次（还没有 settings）时搬；搬完把顶层旧键从内存里摘掉，
    // 之后任何一次保存都会顺手把文件里的旧键清干净。
    if (!m_cfg.contains(QStringLiteral("settings"))) {
        QJsonObject s = defaultSettings();
        if (m_cfg.contains(QStringLiteral("theme")))
            s.insert(QStringLiteral("theme"), m_cfg.value(QStringLiteral("theme")).toString());
        if (m_cfg.contains(QStringLiteral("bgThrottle")))
            s.insert(QStringLiteral("bgThrottle"), m_cfg.value(QStringLiteral("bgThrottle")).toBool());
        m_cfg.insert(QStringLiteral("settings"), s);
        m_cfg.remove(QStringLiteral("theme"));
        m_cfg.remove(QStringLiteral("bgThrottle"));
    }
}

void ToolLibrary::saveConfig()
{
    // 原子写：临时文件 + rename（plan §3 约定）
    QSaveFile f(configPath());
    if (!f.open(QIODevice::WriteOnly))
        return;
    f.write(QJsonDocument(m_cfg).toJson(QJsonDocument::Indented));
    f.commit();
}

QString ToolLibrary::colorOf(const QString &id) const
{
    return m_cfg.value(QStringLiteral("colors")).toObject().value(id).toString();
}

// 七步校验的唯一实现（scan 与导入共用，顺序见 §7.1）。
// takenIds＝已占用的 id；命中时 conflict=true（不是"坏工具"，是"要不要覆盖"）。
ImportCheck ToolLibrary::checkDir(const QString &dirPath, const QStringList &takenIds)
{
    ImportCheck r;
    const QDir d(dirPath);
    r.info.dir = d.dirName();

    if (!QFile::exists(d.filePath(QStringLiteral("tool.json")))) {
        r.error = QStringLiteral("缺少 tool.json");
        r.info.valid = false;
        r.info.error = r.error;
        return r;
    }

    QJsonObject o;
    if (!readJson(d.filePath(QStringLiteral("tool.json")), &o)) {
        r.error = QStringLiteral("tool.json 不是合法的 JSON 对象");
        r.info.valid = false;
        r.info.error = r.error;
        return r;
    }

    ToolInfo &t = r.info;
    t.id = firstString(o, "id");
    t.name = firstString(o, "name");
    t.entry = firstString(o, "entry");
    t.description = firstString(o, "description");
    for (const QJsonValue &v : o.value(QStringLiteral("args")).toArray())
        t.args.append(v.toString());
    t.workdir = firstString(o, "workdir");
    t.icon = iconDataUri(d.absolutePath(), firstString(o, "icon"));

    if (t.id.isEmpty() || t.name.isEmpty() || t.entry.isEmpty()) {
        r.error = QStringLiteral("必填字段缺失（id / name / entry）");
    } else if (!QRegularExpression(QLatin1String(kIdPattern)).match(t.id).hasMatch()) {
        r.error = QStringLiteral("id 只能是 1–32 位小写字母/数字/下划线/连字符");
    } else if (!QFile::exists(d.filePath(t.entry))) {
        r.error = QStringLiteral("entry 指向的文件不存在：") + t.entry;
    } else if (takenIds.contains(t.id)) {
        r.error = QStringLiteral("id 与其他工具重复：") + t.id;
        r.conflict = true;
    } else if (!versionAtLeast(shellVersion(), firstString(o, "minShell"))) {
        r.error = QStringLiteral("需要更高版本的 SUSA Toolbox：") + firstString(o, "minShell");
    } else {
        r.ok = true;
        t.valid = true;
        return r;
    }
    t.valid = false;
    t.error = r.error;
    return r;
}

void ToolLibrary::scan()
{
    m_tools.clear();

    QList<ToolInfo> found;
    const QDir dir(toolsDir());
    const QStringList names = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);

    QStringList seenIds;
    for (const QString &name : names) {
        if (name.startsWith(QLatin1Char('.')))
            continue;   // .tmp-xxx 之类导入中的半成品

        const ImportCheck c = checkDir(dir.filePath(name), seenIds);
        ToolInfo t = c.info;
        t.dir = name;
        if (t.id.isEmpty())
            t.id = name;
        if (t.name.isEmpty())
            t.name = name;
        if (c.ok)
            seenIds.append(t.id);
        found.append(t);
    }

    // 按 shell.json 的 order 排；order 里没有的（新放进去的）按目录名排到末尾
    const QStringList order = orderedIds();

    std::stable_sort(found.begin(), found.end(), [&order](const ToolInfo &a, const ToolInfo &b) {
        const int ia = order.indexOf(a.id), ib = order.indexOf(b.id);
        if (ia >= 0 && ib >= 0) return ia < ib;
        if (ia >= 0) return true;
        if (ib >= 0) return false;
        return a.dir.localeAwareCompare(b.dir) < 0;
    });

    m_tools = found;
    emit changed();
}

QStringList ToolLibrary::orderedIds() const
{
    QStringList order;
    for (const QJsonValue &v : m_cfg.value(QStringLiteral("order")).toArray()) {
        const QString id = v.toString();
        if (!id.isEmpty() && !order.contains(id))
            order.append(id);
    }
    return order;
}


QString ToolLibrary::toolsJson() const
{
    QJsonArray arr;
    for (const ToolInfo &t : m_tools) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), t.id);
        o.insert(QStringLiteral("dir"), t.dir);
        o.insert(QStringLiteral("name"), t.name);
        o.insert(QStringLiteral("desc"), t.description);
        o.insert(QStringLiteral("valid"), t.valid);
        o.insert(QStringLiteral("error"), t.error);
        o.insert(QStringLiteral("color"), colorOf(t.id));
        o.insert(QStringLiteral("icon"), t.icon);
        arr.append(o);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

bool ToolLibrary::toolInfo(const QString &id, ToolInfo *out) const
{
    for (const ToolInfo &t : m_tools) {
        if (t.id == id) {
            if (out)
                *out = t;
            return true;
        }
    }
    return false;
}

void ToolLibrary::saveOrder(const QStringList &ids){
    QJsonArray arr;
    for (const QString &id : ids)
        arr.append(id);
    m_cfg.insert(QStringLiteral("order"), arr);
    saveConfig();
    scan();   // 重扫后 emit changed，网页拿到新快照
}

void ToolLibrary::setColor(const QString &id, const QString &color)
{
    QJsonObject colors = m_cfg.value(QStringLiteral("colors")).toObject();
    if (color.isEmpty())
        colors.remove(id);
    else
        colors.insert(id, color);
    m_cfg.insert(QStringLiteral("colors"), colors);
    saveConfig();
    emit changed();
}

QJsonObject ToolLibrary::settings() const
{
    QJsonObject s = defaultSettings();
    const QJsonObject cur = m_cfg.value(QStringLiteral("settings")).toObject();
    for (auto it = cur.constBegin(); it != cur.constEnd(); ++it)
        s.insert(it.key(), it.value());
    // 兜底：settings 里没有的键，退回 P4 的顶层键
    if (!cur.contains(QStringLiteral("theme")) && m_cfg.contains(QStringLiteral("theme")))
        s.insert(QStringLiteral("theme"), m_cfg.value(QStringLiteral("theme")).toString());
    if (!cur.contains(QStringLiteral("bgThrottle")) && m_cfg.contains(QStringLiteral("bgThrottle")))
        s.insert(QStringLiteral("bgThrottle"), m_cfg.value(QStringLiteral("bgThrottle")).toBool());
    // 「跟随系统」这个选项已取消，旧值一律按「不使用」读
    if (s.value(QStringLiteral("proxyType")).toString() == QLatin1String("system"))
        s.insert(QStringLiteral("proxyType"), QStringLiteral("none"));
    return s;
}

void ToolLibrary::setSetting(const QString &key, const QVariant &v)
{
    // 以「默认值 + 现有值」为底，保证新加的设置键跟着一起落地，
    // 而不是只补用户刚动过的那一个。
    QJsonObject s = settings();
    const QJsonValue jv = QJsonValue::fromVariant(v);
    if (s.value(key) == jv)
        return;
    s.insert(key, jv);
    m_cfg.insert(QStringLiteral("settings"), s);
    saveConfig();                     // 不动工具清单，也不发 changed
}

void ToolLibrary::resetSettings()
{
    m_cfg.insert(QStringLiteral("settings"), defaultSettings());
    m_cfg.remove(QStringLiteral("theme"));
    m_cfg.remove(QStringLiteral("bgThrottle"));
    saveConfig();
}

QString ToolLibrary::logDir() const
{
    return m_root + QStringLiteral("/data/logs");
}

QString ToolLibrary::theme() const
{
    const QString t = settings().value(QStringLiteral("theme")).toString();
    if (t == QLatin1String("dark") || t == QLatin1String("light") || t == QLatin1String("system"))
        return t;
    return QStringLiteral("light");    // 首次打开＝白天
}

void ToolLibrary::setTheme(const QString &theme)
{
    setSetting(QStringLiteral("theme"), theme);
}

bool ToolLibrary::bgThrottle() const
{
    return settings().value(QStringLiteral("bgThrottle")).toBool(false);
}

void ToolLibrary::setBgThrottle(bool on)
{
    setSetting(QStringLiteral("bgThrottle"), on);
}

// ---------------- P5：导入 / 移除 ----------------

QString ToolLibrary::trashDir() const
{
    return m_root + QStringLiteral("/data/trash");
}

// 一次导入的完整链路：定位工具根 → 校验 → 复制到 .tmp-<id> → rename 成 tools\<id>
QJsonObject ToolLibrary::importFrom(const QString &path, bool overwrite)
{
    QJsonObject out;

    const QFileInfo fi(path);
    if (!fi.exists()) {
        out.insert(QStringLiteral("error"), QStringLiteral("路径不存在：") + path);
        return out;
    }

    const bool isZip = fi.isFile() && fi.suffix().compare(QLatin1String("zip"), Qt::CaseInsensitive) == 0;
    if (!fi.isDir() && !isZip) {
        out.insert(QStringLiteral("error"), QStringLiteral("只支持文件夹或 .zip 文件"));
        return out;
    }

    // zip 先解到 %TEMP%\susa-import-XXXXXX，校验通过才复制；临时目录随作用域自动删除
    QTemporaryDir tmp(QDir::tempPath() + QStringLiteral("/susa-import-XXXXXX"));
    QString srcDir;
    if (isZip) {
        if (!tmp.isValid()) {
            out.insert(QStringLiteral("error"), QStringLiteral("无法创建临时目录"));
            return out;
        }
        QProcess tar;
        tar.setProgram(QStringLiteral("tar"));
        tar.setArguments({QStringLiteral("-xf"), fi.absoluteFilePath(),
                          QStringLiteral("-C"), tmp.path()});
        tar.start();
        if (!tar.waitForFinished(30000) || tar.exitCode() != 0) {
            out.insert(QStringLiteral("error"), QStringLiteral("zip 解压失败（文件可能已损坏）"));
            return out;
        }
        srcDir = findToolRoot(tmp.path());
        if (srcDir.isEmpty()) {
            out.insert(QStringLiteral("error"), QStringLiteral("zip 里没有找到 tool.json"));
            return out;
        }
    } else {
        srcDir = fi.absoluteFilePath();
    }

    QStringList taken;
    if (!overwrite) {
        for (const ToolInfo &t : m_tools) {
            if (t.valid)
                taken.append(t.id);
        }
    }

    const ImportCheck c = checkDir(srcDir, taken);
    if (!c.ok) {
        if (c.conflict && !overwrite) {
            out.insert(QStringLiteral("conflict"), true);
            out.insert(QStringLiteral("id"), c.info.id);
            out.insert(QStringLiteral("name"), c.info.name);
        } else {
            out.insert(QStringLiteral("error"), c.error);
            out.insert(QStringLiteral("name"), c.info.name);
        }
        return out;
    }

    const QString id = c.info.id;
    const QString finalDir = toolsDir() + QLatin1Char('/') + id;
    if (QDir(srcDir).absolutePath() == QDir(finalDir).absolutePath()) {
        out.insert(QStringLiteral("error"), QStringLiteral("这个工具已经在 tools 目录里了"));
        return out;
    }

    // 半成品目录先清掉：上次导入崩在中途不会影响这次
    const QString stageDir = toolsDir() + QStringLiteral("/.tmp-") + id;
    QDir(stageDir).removeRecursively();
    if (!copyDirRecursive(srcDir, stageDir)) {
        QDir(stageDir).removeRecursively();
        out.insert(QStringLiteral("error"), QStringLiteral("复制文件失败（目标目录可能被占用）"));
        return out;
    }

    // 覆盖安装：先把旧的整个移进回收目录，失败就别动
    if (QDir(finalDir).exists()) {
        QDir().mkpath(trashDir());
        const QString keep = trashDir() + QLatin1Char('/') + id + QLatin1Char('-')
                             + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
        if (!QDir().rename(finalDir, keep)) {
            QDir(stageDir).removeRecursively();
            out.insert(QStringLiteral("error"), QStringLiteral("旧版本无法移走（可能有进程在用）"));
            return out;
        }
    }

    if (!QDir().rename(stageDir, finalDir)) {
        QDir(stageDir).removeRecursively();
        out.insert(QStringLiteral("error"), QStringLiteral("无法写入 tools 目录"));
        return out;
    }

    // 新工具排到最后；覆盖安装保持原有位置
    QJsonArray order = m_cfg.value(QStringLiteral("order")).toArray();
    bool known = false;
    for (const QJsonValue &v : order) {
        if (v.toString() == id)
            known = true;
    }
    if (!known)
        order.append(id);
    m_cfg.insert(QStringLiteral("order"), order);
    saveConfig();
    scan();

    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("id"), id);
    out.insert(QStringLiteral("name"), c.info.name);
    return out;
}

QJsonObject ToolLibrary::removeTool(const QString &id)
{
    QJsonObject out;

    ToolInfo t;
    if (!toolInfo(id, &t)) {
        out.insert(QStringLiteral("error"), QStringLiteral("没找到这个工具"));
        return out;
    }

    QDir().mkpath(trashDir());
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    QString dst = trashDir() + QLatin1Char('/') + id + QLatin1Char('-') + stamp;
    for (int n = 2; QDir(dst).exists(); ++n) {
        dst = trashDir() + QLatin1Char('/') + id + QLatin1Char('-') + stamp
              + QStringLiteral("-") + QString::number(n);
    }

    if (!QDir().rename(toolsDir() + QLatin1Char('/') + t.dir, dst)) {
        out.insert(QStringLiteral("error"), QStringLiteral("移走失败（文件可能被占用）"));
        return out;
    }

    // order 去掉；颜色记录也一并清掉，免得以后同名工具继承旧色
    QJsonArray order;
    for (const QJsonValue &v : m_cfg.value(QStringLiteral("order")).toArray()) {
        if (v.toString() != id)
            order.append(v);
    }
    m_cfg.insert(QStringLiteral("order"), order);
    QJsonObject colors = m_cfg.value(QStringLiteral("colors")).toObject();
    colors.remove(id);
    m_cfg.insert(QStringLiteral("colors"), colors);
    saveConfig();
    scan();

    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("trash"), dst);
    return out;
}

// tools\ 下合法但不在 order 里的目录＝用户手放进来的新工具
QString ToolLibrary::pendingJson() const
{
    const QStringList order = orderedIds();
    QJsonArray arr;
    for (const ToolInfo &t : m_tools) {
        if (!t.valid || order.contains(t.id))
            continue;
        QJsonObject o;
        o.insert(QStringLiteral("id"), t.id);
        o.insert(QStringLiteral("dir"), t.dir);
        o.insert(QStringLiteral("name"), t.name);
        arr.append(o);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

void ToolLibrary::adoptPending(const QStringList &ids)
{
    if (ids.isEmpty())
        return;
    QJsonArray order = m_cfg.value(QStringLiteral("order")).toArray();
    QStringList already = orderedIds();
    bool touched = false;
    for (const QString &id : ids) {
        if (id.isEmpty() || already.contains(id))
            continue;
        order.append(id);
        already.append(id);
        touched = true;
    }
    if (!touched)
        return;
    m_cfg.insert(QStringLiteral("order"), order);
    saveConfig();
    scan();
}

