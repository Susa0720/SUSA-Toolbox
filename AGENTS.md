# AGENTS.md — Susa Toolbox（代码仓库）

本文件约束所有以 `D:\AI programming\Susa Toolbox` 为工作目录的会话。

## 开工前必读（按顺序）

1. `D:\AI programming\Susa Toolbox\设计决议.md` —— 界面与交互的唯一事实来源（尺寸、色值、时长、页面栈、进程策略）。**未定项不要自行发挥，停下来问。**
2. `D:\AI programming\Susa Toolbox\DEVLOG.md` —— 工具链、已定决策、进度。
3. `D:\AI programming\Susa Toolbox\plan.md` —— 早期草案。与 `设计决议.md` 冲突时，以 `设计决议.md` 为准。

## 铁律

- 全项目禁用 `#000000`（ColorKey 抠黑会把纯黑像素抠成洞），最暗用到 `#18171a`。
- 窗口无边框 + 固定尺寸，不缩放、不最大化。
- 箱子与工具必须分进程；工具的启动就绪只看 stdout 的 `PORT=<数字>` 一行。
- 每完成一项改动，把结论追加进 `DEVLOG.md`；设计变更同步进 `设计决议.md`。

## 本机注意

- 本机 shell 是 Windows PowerShell 5.1：写 `.json` / `.yml` 等被程序解析的文件时不要用 `Set-Content -Encoding utf8`（会带 BOM，`JSON.parse` 直接报错）。用
  `[System.IO.File]::WriteAllText($path, $text, (New-Object System.Text.UTF8Encoding($false)))`，写完复核首三字节不是 `EF BB BF`。
