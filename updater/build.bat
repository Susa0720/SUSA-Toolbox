@echo off
setlocal
call "E:\Microsoft Visual Studio Build Tools 2022\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
  echo [build] vcvars64.bat failed
  exit /b 1
)
cd /d "%~dp0"
cl /nologo /utf-8 /std:c++17 /O2 /MT /EHsc /DUNICODE /D_UNICODE updater.cpp /link /SUBSYSTEM:WINDOWS /ENTRY:wmainCRTStartup /OUT:SusaUpdater.exe shell32.lib user32.lib gdi32.lib advapi32.lib dwmapi.lib bcrypt.lib
if errorlevel 1 (
  echo [build] compile failed
  exit /b 1
)
echo [build] ok: %~dp0SusaUpdater.exe
