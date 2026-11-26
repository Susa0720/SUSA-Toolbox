# SusaUpdater.exe — SUSA Toolbox 独立更新器

纯 Win32 + C++17 单文件实现（`updater.cpp`），不依赖 Qt，用 MSVC `/MT` 静态链接运行库，解包调用系统自带
`C:\Windows\System32\tar.exe`（bsdtar），因此目标机无需 VC redist 与任何第三方库。

```
SusaUpdater.exe --root <安装目录> --package <新版本zip绝对路径> --tag <版本号>
                --wait-pid <主程序PID> [--relaunch <主程序exe名>]
```

- `--root`：现有安装目录绝对路径（旧版本所在处，必填，必须已存在）。
- `--package`：已下载好的新版本 zip 绝对路径（必填，如 `<root>\updates\0.1.0-alpha.2\SUSA-Toolbox-0.1.0-alpha.2-win64.zip`）。
- `--tag`：版本号字符串，用于临时解压目录与日志命名，可含 `-alpha.1` 这类后缀（必填）。
- `--wait-pid`：主程序 PID；更新器先 `OpenProcess` + `WaitForSingleObject` 等它退出，最长 120 秒。
- `--relaunch`：可选，默认 `SUSA Toolbox.exe`；更新成功后以 `--root` 为工作目录、空参数启动它。

流程固定：等进程退出 → 解压到 `<root>\updates\_stage-<tag>` → 校验包内有 `SUSA Toolbox.exe` →
把将被覆盖的同名旧文件备份到 `<root>\updates\backup-<yyyyMMdd-HHmmss>`（保留相对路径）→ 递归覆盖到
`--root` → 删除 stage → 启动主程序。覆盖任一步失败时从备份尽力回滚，日志写 `rolled back`。
全过程日志：`<root>\updates\updater-<yyyyMMdd-HHmmss>.log`（UTF-8 BOM，含各参数、tar 退出码与错误码）。

| 退出码 | 含义 |
| --- | --- |
| 0 | 更新成功（stage 已删除，主程序已拉起） |
| 2 | 等待主程序退出超过 120 秒（日志 `wait timeout`） |
| 3 | 解压失败（tar 退出码非 0）或校验失败（包内无 `SUSA Toolbox.exe`），stage 已清理，安装目录未动 |
| 4 | 覆盖失败，已按备份尽力回滚（日志 `rolled back`） |
| 5 | 参数错误（缺 `--root/--package/--tag`、root 不存在、package 不存在） |

## 构建

```
build.bat
```

调用 `E:\Microsoft Visual Studio Build Tools 2022\VC\Auxiliary\Build\vcvars64.bat` 后执行：

```
cl /nologo /std:c++17 /O2 /MT /EHsc /DUNICODE /D_UNICODE updater.cpp /link /SUBSYSTEM:CONSOLE /OUT:SusaUpdater.exe shell32.lib advapi32.lib
```

产物：`updater\SusaUpdater.exe`（控制台子系统，启动后调用 `FreeConsole()` 隐藏窗口，只写日志文件）。
