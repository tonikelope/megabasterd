@echo off
setlocal
set "MB2_VCPKG_ROOT=%VCPKG_ROOT%"
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "MB2_VS=%%i"
if not defined MB2_VS (
    echo Visual Studio C++ Build Tools were not found.
    exit /b 1
)
if not defined MB2_PRESET set "MB2_PRESET=release"
if not defined MB2_SDK_TRANSPORT set "MB2_SDK_TRANSPORT=OFF"
if not defined MB2_SDK_ROUTE_PROVIDER set "MB2_SDK_ROUTE_PROVIDER=OFF"
if not defined MB2_ENABLE_SDK_ROUTE_PROVIDER set "MB2_ENABLE_SDK_ROUTE_PROVIDER=OFF"
call "%MB2_VS%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
if not "%errorlevel%"=="0" exit /b %errorlevel%
set "VSLANG=1033"
set "VCPKG_ROOT=%MB2_VCPKG_ROOT%"
cmake --preset "%MB2_PRESET%" -DVCPKG_ROOT="%VCPKG_ROOT%" -DMB2_SDK_SOURCE="%MB2_SDK_SOURCE%" -DVCPKG_TARGET_TRIPLET="%VCPKG_TARGET_TRIPLET%" -DMB2_BUILD_SDK_TRANSPORT_PROBE="%MB2_SDK_TRANSPORT%" -DMB2_BUILD_SDK_ROUTE_PROVIDER_PROBE="%MB2_SDK_ROUTE_PROVIDER%" -DMB2_ENABLE_SDK_ROUTE_PROVIDER="%MB2_ENABLE_SDK_ROUTE_PROVIDER%"
if not "%errorlevel%"=="0" exit /b %errorlevel%
cmake --build --preset "%MB2_PRESET%" --parallel 2
if not "%errorlevel%"=="0" exit /b %errorlevel%
ctest --preset "%MB2_PRESET%"
