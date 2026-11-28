# DEVLOG — SUSA Toolbox

> 工具链 / 进度 / 踩过的坑。界面与交互的定案在 `设计决议.md`，阶段验收表在 `plan.md`。

> ⚠️ **2026-11-26 重建说明**：本文件在追加第 16 节时被一次 PowerShell 失误覆盖（详见 §15），
> 第 1–14 节的原文未能找回。下面 1–14 节是按 `设计决议.md` 的推进记录与现场状态重写的**摘要版**，
> 事实（工具链、目录、契约、坑、进度）都在，只是没有了当时的逐次记录细节。

## 1. 工具链（本机）

- Visual Studio Build Tools 2022：`E:\Microsoft Visual Studio Build Tools 2022`
- Qt 6.8.3 msvc2022_64：`E:\Qt\6.8.3\msvc2022_64`
- CMake 3.31.9：`E:\CMake`、Git、7-Zip
- **cmake + Ninja 在本机崩（0xC0000409），只能用 VS 生成器 + MSBuild**

## 2. 目录

```
D:\AI programming\Susa Toolbox\
  src\        main.cpp shellwindow.{h,cpp} toollist.{h,cpp} toolprocess.{h,cpp}
  web\        index.html style.css shell.js fault\fault-01..03.png
  tools\      工具目录（每个子目录一个工具）
  data\       shell.json（order / colors / theme / bgThrottle）+ trash\（移除的回收站）
  updates\    更新包落地处（P7 用）
  build\      MSBuild 中间产物
  CMakeLists.txt  设计决议.md  plan.md  工具编写规范.md  本文件
```

## 3. 构建（唯一可用路径）

```powershell
Get-Process -Name "SUSA Toolbox" -ErrorAction SilentlyContinue | Stop-Process -Force
& "E:\Microsoft Visual Studio Build Tools 2022\MSBuild\Current\Bin\MSBuild.exe" `
  "D:\AI programming\Susa Toolbox\build\SusaToolbox.sln" `
  /p:Configuration=Release /p:Platform=x64 /v:m /nologo
$env:PATH="E:\Qt\6.8.3\msvc2022_64\bin;$env:PATH"
Start-Process "D:\AI programming\Susa Toolbox\SUSA Toolbox.exe"
```

首次配置（改了 `CMakeLists.txt` 后要删 `build\` 重配）：

```powershell
E:\CMake\bin\cmake.exe -S "D:\AI programming\Susa Toolbox" -B "D:\AI programming\Susa Toolbox\build" `
  -G "Visual Studio 17 2022" -A x64 -DSUSA_CONSOLE=ON -DCMAKE_PREFIX_PATH="E:\Qt\6.8.3\msvc2022_64"
```

改 `web\*.html|css|js` 也要重新编译——它们是通过 `qt_add_resources` 编进 exe 的。

## 4. 进度

| 阶段 | 内容 | 状态 |
|---|---|---|
| P1 | CMake 工程 + 无边框 ColorKey 窗口 + 外壳网页骨架 + 切页 | 完成 |
| P2 | 扫 `tools\` + `tool.json` 校验 + 侧栏 + 全部应用网格 + order/颜色持久化 | 完成 |
| P3 | 进程管理（拉起 / `PORT=` 就绪 / 每工具独立 view / 状态灯） | 完成 |
| P4 | 保活与资源（内存读数 / 软上限 3 提醒 / 后台降频开关） | 完成 |
| P5 | 弹窗体系 + 导入三通道 + 移除进回收目录 | 完成（§16） |
| P6 | 设置页 15 项 + `shell.json` 原子读写 + 主题/代理/日志级别 | 完成（§17） |
| P7 | 更新链路（查 Release / 下载 / `SusaUpdater.exe` 交接重启 / 提醒条排队） | 完成（§21），已发 `v0.1.0-alpha.2` |
| P8 | 打包（`windeployqt --webenginewidgets` + 依赖核对） | 完成（§18 / §19），打包脚本 `pack.ps1` |

## 5. 契约（`plan.md` §4，实现时不可违背）

1. 工具由箱子拉起，工具 `bind 127.0.0.1:0`，stdout 打一行 `PORT=<端口>` 即视为就绪。
2. 退出链：`closeWriteChannel()` → 等 2s → `terminate()` → 等 1s → `kill()`；每个工具挂独立 Job Object，防孤儿进程。
3. 箱子始终注入 `SUSA_PROXY` / `SUSA_PROXY_MODE` 给工具；**不注入也不提供** `HTTP_PROXY` 那套，不做 `tool.json` 的 `env` 字段。
4. `tool.json` 必填只有 `id` / `name` / `entry`。

## 6. 已知坑（都在本节记着，别再踩）

- **ColorKey 不要手设**（Qt 自己设，手设会被 Windows 顶成 `LWA_ALPHA`）；面板最暗用 `#18171a`，纯黑会被抠成洞。
- `QWebChannel` 只能挂轻量 `QObject`；`qt_finalize_executable` 不能手写。
- `<button>` 里不能嵌 `<button>`，HTML 解析器会拆开 ⇒ 卡片的 ⋯ 用 `div[role=button]`。
- 工具页 `html,body` 必须 `height:100%`；工具页 `color` 不能依赖浏览器默认（会落到黑字），见 `设计决议.md` §52。
- **原生视图永远压在外壳网页之上**：`m_toolHost` 里的 `QWebEngineView` 不受网页 z-index 约束。弹窗要在工具页上显示，必须先 `hideTools()`；顶部提示只能用独立的 Qt 窗口（§56）。
- **FLIP 的两个坑**：①给退场元素加 `position:absolute` 之后才 `capture` 旧位置，位移恒为 0；②`transition:none` → 设位移 → 清样式写在**同一帧**会被合并，过渡不触发，必须 `requestAnimationFrame` 推一帧（§49、§57）。
- **`WA_TranslucentBackground` + QSS `background`** 在独立窗口里不绘制；再叠 `QGraphicsDropShadowEffect` 会把整块底色吃掉。自绘 `paintEvent` 才稳（§56）。
- 单杀 `QProcess` 会留 Python 孤儿 ⇒ 每工具一个 Job Object。
- 用 PowerShell 按行号改 `shell.js` 时 `$lines[i] = …` 是**整行覆盖**，改完必须回打上下文核对。

## 7. 采图与自动化（本机没有第三方录屏工具）

`D:\【9】DSH\工作区\写程序\嘶呜嘶啊工具箱\cap.ps1`：

- `-ClickX/-ClickY`：窗口内坐标点击（自动 `FindMain` 找 1200×700 的主窗口）
- `-Shot 名`：截图存 `shot-<名>.png`
- `-Burst N -Gap 毫秒`：连拍 N 帧，用 MD5 比帧找变化区间（验过渡只信这个）
- `-NoFocus`：原生对话框弹出后必须加，否则每次点击会被当成"激活窗口"吞掉
- 窗口被遮挡时 `CopyFromScreen` 会抓到遮挡物，可改用 `PrintWindow(hwnd, hdc, 2)`

## 8. 测试夹具

`tools\` 现有 7 个：`demo-a` / `demo-b` / `demo-c`（能跑的 Python 示例，红/绿/蓝三色）、`hello`、`clock`、`web-demo`、`broken`（故意坏 JSON，用来看故障页）。`hello` / `clock` 本机跑不起来（老脚本，不影响界面验收）。

## 9–14. （原文已丢失）

这一段原本记录 P1–P4 逐阶段的实现细节与三次返工（窗口透明、切页过渡、故障页）。相关结论都已并入 `设计决议.md` 的推进记录 1–47 条，此处不再复述。

## 15. 事故：设计决议被整份覆盖（2026-11-26）

- **起因**：想把第 47 条追加到 `设计决议.md`，写成 `$c + $add` 再 `WriteAllText`，但 `$c` 是在**上一次** `pwsh` 调用里读的——每次 pwsh 都是新进程，变量不存在，于是文件被整体替换成只剩新增内容（61 597 B → 3 483 B）。
- **恢复路径**：用上下文压缩块 `decompress` 取回当时 `read` 该文件的**原始文本**——b1 给出第 1–352 行（到第 39 条止，被 read 的 2000 行以外截断），b16 给出第 41–46 条原文与第 40 条后半段。拼接后重写。
- **损失**：第 40 条（左上角标 plate 块）的**标题与首句**没留底，按残文复原并在条内加 `⚠️ 事故注记`；其余全部为原文。
- **结果**：436 行 / 69.7 KB，`## 0`–`## 10` 十章齐全，推进记录 1–47 条连续。
- **教训（写进习惯）**：① 跨 `pwsh` 调用**不要复用上一步的变量**；② 改文件的读写必须在**同一段脚本**里完成（`ReadAllText` → 拼 → `WriteAllText`）；③ 动 `.md`/`.json` 前先 `Copy-Item` 备份一版。
- **同日复发**：追加本文件 §16 时又犯了同一条——`$c` 取自上一条命令。本文件因此被截成只剩 §16（26 088 B → 3 865 B）。教训升级为硬规则：**读和写必须在同一次 `pwsh` 里，中间不插任何其它调用**。

## 16. P5 完成（2026-11-26）

**验收**：`plan.md` 的 P5 四条全部实测通过——关箱有工具在跑会拦、zip 与文件夹都能导入、id 冲突能覆盖、移除后 `data\trash\` 里有完整备份。

**P5 期间追加/推翻的东西**（细节在 `设计决议.md` §48–§57）：

- **卡片配色**（§48）：删掉 `color-mix` 压亮度那套，改成**原色直出**；字色按 WCAG 相对亮度分档（阈值 0.25），浅底走"同色相墨色"（`inkOf()`，卡底色每通道 ×0.20，绿卡是墨绿而不是纯黑）；坏工具不上色；运行卡也补了 `paint()`。七个原色里没有任何一个能让白字达到 4.5:1（最好紫 4.06），所以浅底必须走墨色而不是白字。
- **顺序变化过渡**（§49）：一律 FLIP，位移 220ms `cubic-bezier(.22,1,.36,1)`，退场淡出 180ms，新卡入场 200ms。
- **状态灯**（§51、§54）：四处统一——侧栏 `.lamp`（4px 竖条，`left:3px` 免得灯座被挤出控件）、卡片 `.c-dot`、运行卡 `.r-dot`（改横条，`bottom:6px`）、拖拽幽灵 `.tool-ghost`。灯座＝**白外环 + 黑内环**，run/start/err 加同色发光；挂裸类不挂 `.has-c`，无色卡的四个工具也吃得到。
- **工具页字色**（§52）：`applyThemeToViews()` 原来只写 `data-theme` 不给颜色，工具页 `color` 落到浏览器默认黑。现补 `--susa-txt` / `--susa-txt2` / `--susa-panel` 三个变量 + 兜底 `html{color:var(--susa-txt)}`。`工具编写规范.md` 加了 §4.3.1。
- **顶部提示**（§55→§56）：先做网页 toast，被原生工具视图压住；改 `Qt::ToolTip` 独立窗口后 QSS 背景又不画。最终自绘 `ToastBox`（`paintEvent` 画圆角 + 文字），`windowOpacity` 做淡入淡出，入 160ms / 停 3s / 出 240ms。
- **提醒条**（§57）：单条槽改成 `.warn-stack` 双条——待添加在上、内存提醒在下，`height` 过渡让位；两条 × 各自独立（待添加管 `pendingOff`，内存管 `warnOff`）。
- **全部应用页删卡闪烁**（§57）：`renderGrid()` 全量 `innerHTML` 重建导致瞬移，已加二维 FLIP + `.card-in` 淡入。

**下一步 P6**：设置页 16 项 + `shell.json` 原子读写 + 主题/代理/日志级别。设置页 5 个 group 的占位、`shell.json` 的 `theme`/`bgThrottle`/`order`/`colors` 已经在跑；缺的是 16 项控件本身、原子写，以及把「关箱确认」「后台降频」「减少动效」这几个开关真正接到已有逻辑上（现在 `closeWindow()` 是无条件拦，`bgThrottle` 只存不读）。

## 17. P6 完成（2026-11-26）

**范围变化**：「减少动效」取消，设置项 16 → 15。更新组只做三个开关 + 只读「上次检查：从未」，「立即检查」「更新日志」留 P7（不做置灰占位）。

**落盘**：`shell.json` 新增 `settings` 对象，9 键——`closeConfirm`（默认 true）/ `bgThrottle`（false）/ `theme`（light，可 system/dark/light）/ `proxyType`（system）/ `proxyAddr`（空）/ `logLevel`（normal）/ `checkOnStart`（true）/ `autoDownload`（false）/ `autoInstall`（false）。旧顶层 `theme`、`bgThrottle` 首次加载搬进 `settings` 并从内存摘掉，此后任何一次保存顺手清掉文件里的旧键。原子写沿用原来的 `QSaveFile`。

**实现要点**：

- `ToolLibrary` 加 `settings()` / `setSetting(k,v)` / `resetSettings()` / `logDir()`；`theme()`、`bgThrottle()` 改读 `settings()`。
- 代理：`ShellWindow::applyProxyToToolEnv()` 在**启动工具前**和**设置变化时**把 `SUSA_PROXY` / `SUSA_PROXY_MODE` `qputenv` 到箱子自身进程，子进程经 `QProcessEnvironment::systemEnvironment()` 继承——`toolprocess.cpp` 一行没改。`system` 不设代理变量、`none` 清空、`http`/`socks5` 且地址为空按 `none`。
- 主题：`shell.json` 存原值（system/dark/light），成员 `m_theme` 存解析后的 light/dark；`system` 走 `QStyleHints::colorScheme()`，并接 `colorSchemeChanged` 实时跟手。
- 日志：`data\logs\shell-YYYYMMDD.log`，行首 `yyyy-MM-dd HH:mm:ss.zzz [level]`。`off` 不写、`normal` 记关键事件、`detailed` 另记工具 stdout（新加 `ToolProcess::output` → `ToolRunner::output` → `ShellWindow::writeLog("detailed", "[id] line")`）。
- 关箱：`closeEvent()` 看 `closeConfirm`——开则拦下并 `emit closeRequested()` 走原确认弹窗；关则不发弹窗、直接 `confirmQuit()` 优雅停工具后退出。

**验收（Release x64 实机逐项点过）**：五组 15 项全部渲染正确；开关/下拉/输入框改动即时落盘并生效；主题 light↔dark 800ms 过渡；代理注入日志 `mode=http addr=http://127.0.0.1:7890`；测试连接 4s 超时并弹顶部 toast「连接超时（4 秒）」；四个目录按钮（数据/工具/回收/日志）都能打开资源管理器；恢复默认弹红色确认后 9 键全回默认、旧顶层键被清；关确认开时点 × 弹「还有 1 个工具在运行」，关掉后点 × 直接退出且工具进程被清理；`logLevel=detailed` 后启动工具，日志里出现 `[detailed] [demo-b] PORT=3493`。

**坑（写进 §6 级别的教训）**：

1. `ShellWindow::settings()` 一开始写成头文件内联 `m_lib->settings()`，`ToolLibrary` 只有前置声明 → `error C2027: 使用了未定义类型"ToolLibrary"`。头文件只留声明，实现挪进 `.cpp`。
2. 重链接报 `LNK1104: 无法打开文件"SUSA Toolbox.exe"` 是程序还在跑。每次编译前 `Get-Process -Name 'SUSA Toolbox' | Stop-Process -Force`。
3. **exe 身边没有任何 Qt DLL**，只有把 `E:\Qt\6.8.3\msvc2022_64\bin` 放进 PATH 才能起；否则直接弹「找不到 Qt6QuickWidgets.dll」并留一个黑窗口。P8 打包必须 `windeployqt`，别指望 PATH。

**设置页二次改版（2026-11-26 晚上，用户裁定「B 铺满」+「按钮形状也丑」）**：

- 排版铺满：`.settings-body` 的 `max-width: 668px` 删掉，卡片跟着内容区走（910px），行高 34 → 42，卡片内距 12×14 → 14×18、圆角 10 → 12。行内左标签右控件，控件右缘对齐，长分隔线当参数表用。
- 按钮重新做形状，旧的 `.ghost-btn`（灰方块、无描边，和卡片同色才显丑）整体删除，换成三种：分段控件 `.seg`（数据组四个目录拼成一个整体，段间 1px 竖线）、胶囊 `.act`（黄底主操作 / `.act.sec` 描边次操作 / `.act.danger` 红描边危险，半径 999）、开关 `.tgl`（36×22 黄轨黑滑块）。
- **类名冲突修复**：设置开关原来叫 `.sw`，和调色板色块同名，`style.css` 后面那段 `.sw.on { box-shadow: 0 0 0 2px …, 0 0 0 4px … }`（色板选中环）会盖到开关上——开关打开时外面套一圈白环。改 `.tgl` 后消失，`shell.js` 里 `querySelectorAll('.tgl')` 与 `closest('.tgl')` 同步改。
- **下拉不同步修复**：顶部快捷主题按钮换主题后，设置页「主题」下拉还显示旧值（`themeChanged` 只带解析后的 light/dark，不带原值 system）。改成在 `themeChanged` 回调里判 `state.overlay === 'settings'` 时重拉一次 `settingsJson()`。
- 高度统一 26px（`.sel` / `.inp` / `.tgl` / `.seg > button` / `.act`），`.inp` 宽 160 → 200。
- 复测：日间/夜间两套都过；开关落盘 `setting bgThrottle = true`；分段控件「日志」能打开 `data\logs`；快捷按钮切主题时下拉跟着变（日间↔夜间）。

**设置页三次改版（2026-11-26 晚，用户：高光色去黄 + 参考 MAA 补齐更新组）**：

- 高光色 `#fdfc00` 全面退役（日间夜间都刺眼），改成变量 `--hi / --hi-hover / --hi-press / --hi-txt` 随主题切换：日间 `#3584e4` 蓝白字、暗色 `#5a9bf0` 浅蓝深字。用在 `.act` 主胶囊、`.tgl.on` 开关（滑块取 `--hi-txt`）、`.warn-act` 提醒条动作。
- 更新组补三行（对齐 MAA）：更新源（只读 GitHub）、GitHub Token（`type=password`，落盘 `ghToken`，请求时加 `Authorization: Bearer`）、「检查最新版本」按钮。
- 新槽 `ShellBridge::checkUpdate()`：同步 `QEventLoop` + 8s 超时，GET `https://api.github.com/repos/susakar1145/Susa-Toolbox/releases/latest`，200 解析 `tag_name` 去掉前导 `v` 并写 `lastCheck`（`yyyy-MM-dd HH:mm`）；404 → 「仓库或 Release 还没建」，401/403 → 「Token 无效或次数用完了」，其余 → `errorString()`。结果写日志 `update check: {...}`。
- 关于栏：`SUSA Toolbox` → `Version`；「项目主页 + 打开按钮」→ `github` + 行内链接（`.lnk`，`e.preventDefault()` 后走 `shell.openUrl`，避免 WebEngine 内部导航）。
- 说明气泡 `.q`：14px 小圆问号，`::after` 出 `?`，`::before` 用 `content: attr(data-tip)` 自绘气泡（左对齐问号、250px 上限，向上弹 9px）。**必须 CSS 自绘**——`src/main.cpp` 的 `ToolTipBlocker` 在应用层吞掉 `QEvent::ToolTip`，HTML `title` 不会弹。
- settings 键 9 → 11：新增 `ghToken`（默认空）、`lastCheck`（默认空，空显示「从未」）。
- 实测：点「检查更新」→ GitHub 返回 404（仓库还没建）→ toast + 日志 `update check: {"error":"仓库或 Release 还没建","ok":false}`；日间 / 夜间两套高光色都过。
- 调试插曲：自动化里 `SetCursorPos` / `mouse_event` 都触发不了 WebEngine 的 `:hover`，截图也拿不到气泡。改用「临时把 `opacity` 改 1 常显 → 编译看一眼排版 → 改回 0」确认气泡外观与位置，再编译回隐藏态。以后验证 hover 类效果直接用这招，别跟光标坐标死磕。

**设置页四次改版（2026-11-26 晚，用户逐板块点名）**：

- 网络：代理类型只三种（不使用 / HTTP / SOCKS5），「跟随系统」删除；`ToolLibrary::settings()` 把旧值 `system` 归一成 `none`，`defaultSettings()` 默认改 `none`。地址 placeholder `127.0.0.1:8080`。第三行改成「左测试结果 + 右测试连接」，结果写在 `#setProxyResult`（`.s-val.ok` 绿 / `.s-val.bad` 红 / 初始「未测试」），不再弹 toast。
- 更新：更新源 `<select id="setUpdateSource">`，`Mirror酱` 用 `<option disabled>` 灰显。Token 行：去 placeholder → `<div class="s-inline">` 装输入框 + 眼睛（切 `type`）+ 复制（调新槽 `copyText` → `QGuiApplication::clipboard()->setText`），下一行「生成 Token」链接 + 验证状态。新槽 `verifyToken()` GET `api.github.com/rate_limit`，200 取 `resources.core.{remaining,limit}`。
- 关于：只剩 github 一行；Version 挪到更新栏末行。
- 新样式 `.s-inline` / `.icn`（26×26 图标按钮）/ `.s-val.ok` / `.s-val.bad`。
- 实测：假 token 回车 → 红字「Token 无效」；眼睛切明文正常；复制后 `Get-Clipboard` 得到原文，日志 `token copied to clipboard (26 chars)`；「生成 Token」点开 Edge 到 New Personal Access Token 页；旧 `proxyType=system` 启动后 `proxy env: mode=none`。

**设置页五次改版（2026-11-26 晚，按钮收进黑白灰 + 更新栏尾部重排）**：

- `--hi` 弃蓝改反相块：日间 `#2b2b31` 底白字、暗色 `#e8e8ea` 底深字，hover/press 各一档（`#45454e`/`#1b1b20`、`#f6f6f8`/`#cfcfd4`）。开关、分段控件、胶囊、`.warn-act` 全跟着变；整页只剩黑白灰 + 运行绿 / 警告黄 / 错误红。
- `.lnk` 改 `--txt` 字色 + 常显下划线（不再靠蓝色辨识链接）。
- 补 `.sel:disabled` / `.inp:disabled` / `.act:disabled { opacity: .40 }`，代理选「不使用」时地址框和测试按钮明显变灰。
- GitHub Token 收成一行：标签 → 输入框(190px) → 眼睛 → 复制 → 生成 Token → 检查结果，全在 `.s-inline` 里。
- 更新栏尾部三行改 `上次检查 / Version / 检查最新版本`，加 `.srow.noline { border-top: 0 }` 去掉它们之间的分隔线；Version 提到「检查最新版本」上一行。

**更新源：只做 GitHub，Mirror酱 留位（2026-11-26 定案）**：

- 设置页「更新源」下拉里 `Mirror酱` 保持 `<option value="mirror" disabled>`——看得见、点不了，明确这里以后会有第二个源。
- 后端不预抽象：`ShellBridge::checkUpdate()` 里 GitHub 的 API 地址只有一处常量，将来要做 Mirror酱 时补一个按 `updateSource` 分叉的分支即可；现在不加 `updateSource` 键、不写空壳适配层（够用为上限）。
- 记入 `设计决议.md` §9.2 末尾 + §10 第 42 条。

**下一步 P7**：更新链路——查 GitHub Releases latest、下载 zip 到 `updates\`、`SusaUpdater.exe --root --package --wait-pid --relaunch` 交接重启、失败回滚、三层开关（`checkOnStart`/`autoDownload`/`autoInstall` 已在 P6 落好）、主页提醒条第 1 槽「发现新版本」，以及把设置页那两个动作按钮（立即检查 / 更新日志）接上。
## 18. P8 打包完成（2026-11-26）

**产物**：`D:\AI programming\Susa Toolbox\dist\SUSA-Toolbox-0.1.0-alpha.1\` —— 69 个文件 / 240.27 MB（裁剪翻译前 136 个 / 278.26 MB）。

**做法**

1. `MSBuild` Release x64，exe 落在工程根。
2. exe 复制进 dist 后跑 `windeployqt --release --webenginewidgets --compiler-runtime "dist\...\SUSA Toolbox.exe"`。
3. `--compiler-runtime` **并没有**把 VC 运行时带进来（dist 里 0 个 msvcp/vcruntime）→ 手动从
   `E:\Microsoft Visual Studio Build Tools 2022\VC\Redist\MSVC\14.44.35112\x64\Microsoft.VC143.CRT\*.dll`
   与 `...\Microsoft.VC143.CXXAMP\*.dll` 复制 10 个 DLL（msvcp140 / msvcp140_1/_2/_atomic_wait/_codecvt_ids / vcruntime140 / vcruntime140_1/_threads / concrt140 / vcamp140 / vccorlib140）。
4. `translations\` 原是 41.75 MB（31 个 `.qm` + `qtwebengine_locales` 全语种）→ 只留 `qt_en/qt_zh_CN/qt_zh_TW.qm` 与 `qtwebengine_locales\{en-US,zh-CN,zh-TW}.pak`，降到 1.6 MB。
5. 补空目录 `tools\` `data\` `updates\`（前两个启动自建，`updates\` 归 P7）。

**验收（模拟另一台机器）**：整包 `Copy-Item` 到 `%TEMP%\SusaTest-0.1.0`，把 PATH 缩成
`C:\WINDOWS\system32;C:\WINDOWS;C:\WINDOWS\system32\Wbem`（删掉 Qt 的 bin）后启动 —— 进程存活、
占用 295 MB、窗口与侧栏正常渲染；往 `tools\` 丢一个 `demo-a` 后侧栏出现「工具A」并弹出提醒条
「发现 1 个新工具 [全部添加]」。截图 `fig\p8-clean-run.png`。

**坑（写进 §6 级别）**

1. windeployqt 会往 stderr 打 `position\qtposition_nmea.dll` 找不到 `Qt6SerialPort.dll` 的 warning（可选插件，与箱子无关）；在 `$ErrorActionPreference='Stop'` 下会被当成 NativeCommandError 打断脚本 —— **判成功看产物，不看退出码**。
2. `qml\` 部署出来是空目录：`qmlimportscanner` 没扫到任何 import。`QQuickWidget` 只用于 `setClearColor(Qt::transparent)`、不加载 QML 文件，实机验证不缺，暂不补 QtQuick 模块。
3. PATH 里去掉 `System32\WindowsPowerShell\v1.0` 后 `powershell` 调不动，截图得用全路径 `$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe`。
4. 240 MB 里 `Qt6WebEngineCore.dll` 147 MB + `resources\` 22 MB 是硬成本；`opengl32sw.dll` 19.7 MB 留着（没有可用显卡驱动的机器靠它软渲染，白屏＝打包失败）。

**下一步 P7**：本机没有 `gh` CLI（只有 `git`），GitHub 仓库还没建，建仓库这一步的方式待定。
## 19. 命名与版本号定案（2026-11-26）

- **英文名统一 `SUSA Toolbox`**（SUSA 全大写）：exe → `SUSA Toolbox.exe`，包目录 `dist\SUSA-Toolbox-0.1.0-alpha.1`，GitHub 仓库名 `SUSA-Toolbox`。
- **版本号 `0.1.0-alpha.1`**（SemVer 预发布后缀），发布时 GitHub Release 勾 **Set as a pre-release**，不污染 latest。
- 代码改点：`CMakeLists.txt:45` `OUTPUT_NAME`；`src\main.cpp:29` applicationName、`:32` applicationVersion；`src\shellwindow.cpp:697 / 1401 / 1463` User-Agent、`:1400` GitHub API 仓库路径；`src\toollist.cpp:98` shellVersion、`:224` 报错文案。
- **内部标识刻意不改**：CMake target `SusaToolbox`、`build\SusaToolbox.sln`、`SusaToolbox.vcxproj` 只是构建内部名，不产出可见文件；代码根目录仍为 `D:\AI programming\Susa Toolbox`（改目录会让 `build\` 里 CMake 缓存的绝对路径全部失效，得重新 configure，暂不动）。
- 重打包验收：69 文件 / 240.27 MB；PATH 缩到 `C:\WINDOWS\system32;C:\WINDOWS;C:\WINDOWS\system32\Wbem` 后拷到 `%TEMP%\SUSA-Test` 启动 → 进程名 `SUSA Toolbox`、297.6 MB、侧栏与设置页正常；exe 内含 `0.1.0-alpha.1` 版本串。截图 `fig\p8-alpha1-run.png`。
- 踩坑记录：点窗口右上角按钮时 x=1163 落在关闭按钮上，进程直接退出（不是崩溃，日志只有启动行）；齿轮按钮在 x≈1085。抓图脚本坐标以 `fig\p8-alpha1-run.png` 为准。
## 20. 仓库与首个 Release（2026-11-26）

- 仓库：https://github.com/susakar1145/SUSA-Toolbox （public，main 分支，首提交 `a041039`）。
- Release：https://github.com/susakar1145/SUSA-Toolbox/releases/tag/v0.1.0-alpha.1 ，勾了 pre-release；资产 `SUSA-Toolbox-0.1.0-alpha.1-win64.zip` 115.26 MB（`tar -a -c -f` 压 dist，源目录 240 MB）。
- 进仓库的文件 40 个（`.gitignore` 排掉 `build/ dist/ release/ *.exe data/ updates/*`），约 1 MB；`docs/preview.png` 供 README 用。
- 工具链：本机无 winget 直装成功（`--proxy` 参数拼错被拒），改为代理下 `gh_2.106.0_windows_amd64.zip` 解压到 `%LOCALAPPDATA%\Programs\gh\gh.exe`；`gh auth login --web` 设备码授权，账号 susakar1145。git 身份 `susa / 18285168906@163.com`。
- 联网一律走 `HTTP(S)_PROXY=http://127.0.0.1:12450`（按用户在 m00350 指定）。
- **P7 前置注意点（重要）**：`shellwindow.cpp:1400` 现在请求的是 `api.github.com/repos/.../releases/latest`，这个接口**只认正式版**，pre-release 一律跳过 —— v0.1.0-alpha.1 已发布也查不到。P7 要改成 `GET /releases?per_page=1`（默认包含 pre-release）或 `GET /releases` 后自己挑，否则「检查更新」永远空。
- 另一个实测点：走代理时未授权的 GitHub API 会撞出口 IP 的限流（实测 403 `API rate limit exceeded for 103.76.86.11`）。箱子匿名查更新的降级文案要能区分 404（无发布）与 403/429（限流），否则会误报「已是最新」。
## 21. P7 自更新链路（2026-11-26）

四段全部落地并实测通过，发版 `v0.1.0-alpha.2`。

**检查**：`ShellBridge::checkUpdate()` GET `https://api.github.com/repos/susakar1145/SUSA-Toolbox/releases?per_page=5`，取第一个 `draft=false`（这一接口含 pre-release），资产挑 `name` 以 `-win64.zip` 结尾，摘要取字段 `digest` 的 `sha256:` 段。版本比较用匿名命名空间里的 `semverCmp()`（去 `v`、正式版大于同号预发布、数字标识小于字母标识）。错误分档：404「仓库或 Release 还没建」、401「Token 无效或无权限」、403/429 按 body 含 `rate limit` 分「接口限流（匿名每小时 60 次）」与「Token 无效」。

**下载**：**不用 QNetworkAccessManager**——实测走用户那个 HTTP 代理（`127.0.0.1:12450`）会周期性 `Operation canceled` 停顿，300 秒最多下到 33.8 MB。改调系统 `curl.exe`（`QStandardPaths::findExecutable("curl")`，回退 `C:/Windows/System32/curl.exe`）：`-L --fail --silent --show-error -C - -o <updates\<tag>\<资产名>>`，设了代理加 `--proxy http://<addr>`（socks5 走 `socks5h://` 让代理解析 DNS），没设代理加 `--noproxy *`。进度靠 `QTimer` 每 500 ms 读一次文件大小；`finished` 后流式算 `QCryptographicHash::Sha256` 比对 `digest`，不符就删包报错。实测 115 MB / 约 31 秒下完、摘要一致。

**交接安装**：`installUpdate()` 检查包在不在、`SusaUpdater.exe` 在不在、当前有没有工具在跑（有就 `blocked` + toast「先关掉正在运行的工具」），然后 `startDetached(SusaUpdater.exe --root <安装目录> --package <包> --tag <版本> --wait-pid <箱子PID> --relaunch "SUSA Toolbox.exe")`，200 ms 后自己退。更新器（`updater\updater.cpp`，Win32+C++17、`/MT`、184 KB、无 Qt）等 PID 消失 → `tar.exe -xf` 解到 `updates\_stage-<tag>` → 校验包内有主程序 → 备份同名旧文件到 `updates\backup-<yyyyMMdd-HHmmss>` → 递归覆盖 → 失败回滚 → 重新拉起。退出码 0/2/3/4/5。

**端到端实测**（0.0.9 假版本 → 装 alpha.1 包）：提醒条「发现新版本 0.1.0-alpha.1 [下载]」→ 点下载 8%…100% → 「新版本已就绪，重启即装上 [立即重启]」→ 点立即重启 → 日志 `updater-20261126-233349.log`：`wait: pid 42432 exited` → `extracted 69 file(s)` → `backup-20261126-233349 (1 file(s) saved)` → `copied 69 file(s) into root` → `stage dir removed` → `relaunched pid=18892` → `exit code 0`；重启后 exe 内含 `0.1.0-alpha.1` 版本串。

**踩过的坑**
1. **发出去的 zip 必须平铺**：第一次用 `tar -a -cf zip dist\SUSA-Toolbox-x` 打包，包里带一层 `SUSA-Toolbox-x/` 顶层目录，更新器校验「包内有 `SUSA Toolbox.exe`」直接失败（退出码 3）。改成 `tar -a -cf out.zip -C <dist目录> .`，条目变 `./xxx`，解压后主程序就在根上。
2. **PowerShell 5.1 脚本要 UTF-8 BOM**：无 BOM 的中文 `pack.ps1` 被按 ANSI 读，引号错位报 `The string is missing the terminator`。与 `.json` 相反（配置绝不能带 BOM），`.ps1` 必须带。
3. **`Continue='Stop'` 会被 windeployqt 的 stderr 警告打断**（`qtposition_nmea` 缺 `Qt6SerialPort.dll` 的 warning + 退出码 1）：调用前后临时切 `Continue`，成功与否看产物不看退出码。
4. 失败状态要能退回：一开始 `phase=error` 只清 `downloading`，提醒条仍停在「立即重启」，用户点只会看到「更新包不在了」。现在 error 里连 `ready` 一起清，条子回到「[下载]」。

**打包脚本**：新增 `pack.ps1`（`.\pack.ps1 -Version 0.1.0-alpha.2`）：清旧 dist → 复制 exe → windeployqt → 手补 VC143 CRT → 翻译裁 en/zh_CN/zh_TW → 带上 `updater\SusaUpdater.exe` → 预置空 `tools\ data\ updates\` → 打平铺 zip 并打印 sha256。本次产物 70 文件 / 240 MB，zip 110.02 MB，`sha256 16c3dcb8…ba7c`。

**发版**：`v0.1.0-alpha.2`（pre-release，资产 `SUSA-Toolbox-0.1.0-alpha.2-win64.zip`，digest 与本地 zip 一致）。发布说明里写明：alpha.1 的包里没有 `SusaUpdater.exe`，那一版无法自动更新，需要手动替换一次。
## 22. 去掉多余的黑框（2026-11-26）

**现象**：双击 exe 先弹一个命令行黑框，再出窗口。

**原因**：`build\CMakeCache.txt` 里 `SUSA_CONSOLE:BOOL=ON`——那是早先调试 WebEngine 时留下的缓存值，这个开关在 CMakeLists 里是「调试保留控制台」用的，ON 会把目标改成 `/SUBSYSTEM:CONSOLE`，双击必然带一个控制台窗口。源码里并没有 `AllocConsole`。

**修**：configure 时显式 `-DSUSA_CONSOLE=OFF`，重编后子系统回到 2（`/SUBSYSTEM:WINDOWS`）。日常调试仍可用 `-DSUSA_CONSOLE=ON` 单独开一份。

**顺带把更新器也治了**：`updater\build.bat` 原来是 `/SUBSYSTEM:CONSOLE`（虽然入口 `FreeConsole()`，更新时会闪一下黑框）。改成 `/link /SUBSYSTEM:WINDOWS /ENTRY:wmainCRTStartup`（入口是 `wmain`，用 `mainCRTStartup` 会 LNK1120），重编后子系统 2，退出码契约不变（缺参数仍退 5，日志照写文件）。

**坑**：老 `build\` 目录里的 cmake 缓存已损坏——`cmake -S . -B build` 一跑就 0xC0000409 崩在选完 SDK 之后（全新 build 目录同一份 CMakeLists 正常）。删掉 `build\` 重新 configure 即恢复。以后遇到 configure 无故崩溃，先怀疑缓存。

**产物**：`dist\SUSA-Toolbox-0.1.0-alpha.3`（70 文件，zip 110.02 MB，`sha256 f06f98b1…b5c1`），干净 PATH 拷机启动正常。已发 `v0.1.0-alpha.3`（pre-release）。已发 `v0.1.0-alpha.3`（pre-release，资产 digest 与本地 zip 一致）。
## 23. 单实例限制（2026-11-28）

**需求**：同时只允许开一个箱子；但开发版（代码根）与安装版（`dist\`）互不排挤，第二次启动静默把已有窗口叫到前台，不弹提示。

**做法**（全部落在 `src\main.cpp`，约 40 行，无新依赖，CMake 已链 `Qt6::Network`）：

1. 管道名 = `"SUSA-Toolbox-" + sha1(applicationFilePath).left(12)`。用 exe 绝对路径做哈希，所以同一份 exe 无论从哪启动都互斥，不同目录的 dev / dist 各占一条管道。
2. 先 `QLocalSocket::connectToServer(name)` 试连，`waitForConnected(300)` 成功 → 写 `activate\n` 后 `return 0`，静默退出。
3. 连不上就 `QLocalServer::listen(name)`；失败说明上个实例崩溃留了死管道 → `QLocalServer::removeServer` 后重试一次，仍失败才放弃启动。
4. `newConnection` 回调里：`isMinimized` 就先清 `WindowMinimized`，再 `show/raise/activateWindow`，并写日志 `single instance: activate existing`。

**顺序坑**：`server.listen` 必须发生在 `w.show()` 之前，否则第二个进程能在窗口出现前连进来，表现为窗口闪两下。

**实测**（2026-11-28）：同路径启动第二个 → 进程数保持 1，最小化的窗口被还原到前台，日志有 `single instance: activate existing`；把 exe 复制到 `%TEMP%\SUSA-other\` 再启动 → 两个进程并存（期望行为）。
## 24. 版本号收敛：alpha.1 定稿（2026-11-28）

**起因**：用户认为 alpha 版本号连着补到 alpha.3 太碎，要求把当前状态算作 alpha.1，线上也统一。

**本地**：`src\main.cpp:45` 与 `src\toollist.cpp:99` 改回 `0.1.0-alpha.1`，重编 + `pack.ps1 -Version 0.1.0-alpha.1`（70 文件，zip 115,366,003 B，sha256 `19d8f45558d2576dc06fe95ec4a61a7bfc12fa51a885f77bd5943df6b25ff577`）；删掉 `dist\` 里的 alpha.2 / alpha.3 目录与 zip。

**线上**：

1. 删 release `v0.1.0-alpha.2`、`v0.1.0-alpha.3`（`--cleanup-tag` 连 tag 一起删），仓库只剩一条 release。
2. 本地 tag `v0.1.0-alpha.1` 重建指向 `1b59e57`（含单实例 + 版本回退的提交），`git push origin refs/tags/v0.1.0-alpha.1 --force`。
3. 新包 `gh release upload v0.1.0-alpha.1 --clobber`，digest 与本地 sha256 一致。
4. `gh release edit` 改标题、写发布说明、保持 pre-release。

**验证**：`GET /releases?per_page=5` 只返回 1 条（`v0.1.0-alpha.1`、`prerelease=true`、资产 digest 对上）；dev exe 启动后日志 `update check: {..., "current":"0.1.0-alpha.1", "hasUpdate":false, "latest":"0.1.0-alpha.1"}`，notes 正常回传（「更新日志」通路随之可用）。

**说明**：`git tag -d` 报 `tag not found` 是本机从未建过同名本地 tag（远端才有），不影响后续 `tag v0.1.0-alpha.1 1b59e57` + 强推。

**写文档的坑**：PowerShell 双引号字符串里反引号是转义符——`` `t `` 变水平制表、`` `b `` 变退格，中文文档里的命令示例会被悄悄写坏（NUL、TAB、BS 混进 Markdown）。含反引号的文本一律用单引号 here-string `@' ... '@` 或 `-replace` 后再落盘。
## 25. 发版规则（2026-11-28）

小修补做完**不自行发版**。改完代码、打完包、验完，就停下来问用户两件事：

1. **用哪种方式上传**：新建 release／覆盖现有 Release 的资产（`--clobber`）／移动 tag 指向到新提交；
2. **用哪个版本号**。

按答复执行，不自作主张定档位。