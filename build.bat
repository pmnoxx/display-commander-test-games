@echo off
rem build.bat [x64|x86]: builds into build_x64 or build_x86
setlocal
set ARCH=%1
if "%ARCH%"=="" set ARCH=x64
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VS=%%i
call "%VS%\VC\Auxiliary\Build\vcvarsall.bat" %ARCH% >nul || exit /b 1
cmake -S "%~dp0." -B "%~dp0build_%ARCH%" -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build "%~dp0build_%ARCH%"
