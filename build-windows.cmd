@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "MB2_VS="
set "VSCMD_SKIP_SENDTELEMETRY=1"
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "MB2_VS=%%i"
if not defined MB2_VS (
    echo Install Visual Studio Build Tools with Desktop development with C++. See README.md.
    exit /b 1
)
call "%MB2_VS%\Common7\Tools\VsDevCmd.bat" -no_logo -arch=x64 -host_arch=x64
if errorlevel 1 exit /b 1
set "VSLANG=1033"
set "MB2_CMAKE=%MB2_VS%\Common7\IDE\CommonExtensions\Microsoft\CMake"
set "PATH=%MB2_CMAKE%\CMake\bin;%MB2_CMAKE%\Ninja;%PATH%"
rem Keep CMake's localized /showIncludes detection and Ninja on the same encoding.
for /f "tokens=2 delims=:" %%c in ('chcp') do set "MB2_OLD_CP=%%c"
if defined MB2_OLD_CP chcp 65001 >nul
call :build %*
set "MB2_EXIT=%errorlevel%"
if defined MB2_OLD_CP chcp %MB2_OLD_CP% >nul
exit /b %MB2_EXIT%

:build
py -3.12 -c "import sys" >nul 2>nul
if not errorlevel 1 goto python312
python.exe -c "import sys" >nul 2>nul
if errorlevel 1 (
    echo Install Python 3.12 x64 with pip and the Python launcher or add it to PATH. See README.md.
    exit /b 1
)
python.exe -I -B "%~dp0scripts\windows\build.py" %*
exit /b %errorlevel%
:python312
py -3.12 -I -B "%~dp0scripts\windows\build.py" %*
exit /b %errorlevel%
