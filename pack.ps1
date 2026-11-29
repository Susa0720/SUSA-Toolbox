# 打 Windows 包：dist\<版本>\ + 平铺 zip（发 Release 用同一份 zip）
#   .\pack.ps1 -Version 0.1.0-alpha.2
param(
  [Parameter(Mandatory = $true)][string]$Version
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$exe = Join-Path $root 'SUSA Toolbox.exe'
if (-not (Test-Path $exe)) { throw "先编译：$exe 不存在" }

$dist = Join-Path $root "dist\SUSA-Toolbox-$Version-win64"
Remove-Item $dist -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory $dist -Force | Out-Null
Copy-Item $exe $dist
Copy-Item (Join-Path $root 'LICENSE') $dist -Force

# 包里也放一份 README（与仓库同一份，图片走相对路径 docs\，所以图一起带）
Copy-Item (Join-Path $root 'README.md') $dist -Force
$docSrc = Join-Path $root 'docs'
if (Test-Path $docSrc) {
  $docDst = Join-Path $dist 'docs'
  New-Item -ItemType Directory $docDst -Force | Out-Null
  Get-ChildItem $docSrc -Filter *.png | Copy-Item -Destination $docDst -Force
}

# windeployqt：会把 qtposition_nmea 的缺 DLL 警告打到 stderr 并以 1 退出，只看产物
$old = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
& 'E:\Qt\6.8.3\msvc2022_64\bin\windeployqt.exe' --release --webenginewidgets --compiler-runtime (Join-Path $dist 'SUSA Toolbox.exe') 2>&1 | Out-Null
$ErrorActionPreference = $old

# --compiler-runtime 实测不带运行时，手补 VC143
$crt = 'E:\Microsoft Visual Studio Build Tools 2022\VC\Redist\MSVC\14.44.35112\x64\Microsoft.VC143.CRT'
Copy-Item "$crt\*.dll" $dist -Force
Copy-Item 'E:\Microsoft Visual Studio Build Tools 2022\VC\Redist\MSVC\14.44.35112\x64\Microsoft.VC143.CXXAMP\*.dll' $dist -Force

# 翻译只留中英，其余语种删掉（41 MB -> 1.6 MB）
$tr = Join-Path $dist 'translations'
if (Test-Path $tr) {
  Get-ChildItem $tr -Filter *.qm | Where-Object { $_.Name -notin @('qt_en.qm','qt_zh_CN.qm','qt_zh_TW.qm') } | Remove-Item -Force
  $loc = Join-Path $tr 'qtwebengine_locales'
  if (Test-Path $loc) {
    Get-ChildItem $loc -Filter *.pak | Where-Object { $_.BaseName -notin @('en-US','zh-CN','zh-TW') } | Remove-Item -Force
  }
}

# 自更新器跟着包走
Copy-Item (Join-Path $root 'updater\SusaUpdater.exe') $dist -Force

# 启动会自建 tools\ data\，updates\ 归更新用；预置空目录省得首次启动报错
foreach ($d in 'tools','data','updates') { New-Item -ItemType Directory (Join-Path $dist $d) -Force | Out-Null }

# 清单：每个文件的 sha256，供更新器解压后逐个核对（防下载残缺/解压半截）
# 格式：<sha256>  <相对包根的路径，正斜杠>
$manifest = Join-Path $dist 'manifest.txt'
$lines = New-Object System.Collections.Generic.List[string]
Get-ChildItem $dist -Recurse -File | Where-Object { $_.Name -ne 'manifest.txt' } | ForEach-Object {
  $rel = $_.FullName.Substring($dist.Length + 1).Replace('\', '/')
  $h = (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower()
  $lines.Add("$h  $rel")
}
[System.IO.File]::WriteAllLines($manifest, $lines, (New-Object System.Text.UTF8Encoding($false)))

# 包内带一层顶层目录（与 zip 同名），避免用户「解压到当前文件夹」时几十个文件散落一地
$zip = Join-Path $root "dist\SUSA-Toolbox-$Version-win64.zip"
Remove-Item $zip -Force -ErrorAction SilentlyContinue
& tar -a -cf $zip -C (Split-Path $dist -Parent) (Split-Path $dist -Leaf)

$files = (Get-ChildItem $dist -Recurse -File).Count
$mb = [math]::Round((Get-Item $zip).Length / 1MB, 2)
$sha = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
"包目录: $dist"
"文件数: $files (含 manifest.txt)"
"zip: $zip  ($mb MB)"
"sha256: $sha"
