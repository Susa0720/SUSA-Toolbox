# SUSA Toolbox

利用DSH编写的、可以把自己写的其他小工具收纳到一起的 Windows 外壳。自用。

![界面预览](docs/preview1.png)
![界面预览](docs/preview2.png)

## 下载运行

在 [Releases](../../releases) 下载 `SUSA-Toolbox-<版本>-win64.zip`，解压到任意目录。

要求：Windows 10 / 11 x64。

## 自己编译

需要 Qt 6.8.3 (msvc2022_64) 与 VS 2022 Build Tools，要点：

```powershell
E:\CMake\bin\cmake.exe -S . -B build -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_PREFIX_PATH="<Qt 路径>\msvc2022_64"
& "<VS Build Tools>\MSBuild\Current\Bin\MSBuild.exe" build\SusaToolbox.sln `
  /p:Configuration=Release /p:Platform=x64
```

改 `web\*.html|css|js` 后要重新编译——外壳页面是通过 `qt_add_resources` 编进 exe 的。

## 工具呢

做好会端上来

## 许可

[MIT](LICENSE) © 2026 Susa0720
