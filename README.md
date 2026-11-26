# SUSA Toolbox

把一堆小工具装进同一个窗口的 Windows 外壳。工具可以是任意本地网页 / 脚本，箱子负责拉起、切页、记状态，用完即走。

- 侧栏工具列表 + 「全部应用」网格，顺序和颜色自己排
- 每个工具独立 WebEngine 页面，工具读自己的 stdin 判断箱子是否还活着
- 工具 `bind 127.0.0.1:0`，stdout 打一行 `PORT=<端口>` 即视为就绪，箱子自动切过去
- 设置页：主题（日间 / 夜间 / 跟随系统）、代理、日志级别、更新源
- 工具只是 `tools\<名字>\tool.json` + 程序，不需要改箱子代码

![界面预览](docs/preview.png)

## 下载运行

到 [Releases](../../releases) 拿 `SUSA-Toolbox-<版本>-win64.zip`，解压到任意目录双击 `SUSA Toolbox.exe`。免安装，不需要装 Qt 或 .NET。

要求：Windows 10 / 11 x64。

## 当前状态

`0.1.0-alpha.1` —— 雏形版本（SemVer 预发布）。P1–P6 与打包已完成，**自更新链路尚未接**，更新需手动下载新包替换。

## 自己编译

需要 Qt 6.8.3 (msvc2022_64) 与 VS 2022 Build Tools。完整命令见 [`DEVLOG.md`](DEVLOG.md) §3，要点：

```powershell
E:\CMake\bin\cmake.exe -S . -B build -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_PREFIX_PATH="<Qt 路径>\msvc2022_64"
& "<VS Build Tools>\MSBuild\Current\Bin\MSBuild.exe" build\SusaToolbox.sln `
  /p:Configuration=Release /p:Platform=x64
```

改 `web\*.html|css|js` 后要重新编译——外壳页面是通过 `qt_add_resources` 编进 exe 的。

## 写一个工具

目录结构与 `tool.json` 全字段、端口协议、画布尺寸、主题变量见 [`工具编写规范.md`](工具编写规范.md)。

## 许可

暂未选定许可证，仓库内容保留所有权利。
