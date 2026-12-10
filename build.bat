@echo off
rem Builds wrapper\build\out\Release\d3d8.dll (32-bit) and launcher\build\Release\HarryPotterAzkaban.exe and copies
rem them into game\ (made by tools\build.py), with the default HP3Revived.ini. Needs Visual Studio 2022 with the C++
rem desktop tools.
setlocal
set "CMAKE=%ProgramFiles%\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if not exist "%CMAKE%" set CMAKE=cmake
cd /d "%~dp0"
if not exist wrapper\build\CMakeCache.txt (
    "%CMAKE%" -S wrapper -B wrapper\build -A Win32 || exit /b 1
)
"%CMAKE%" --build wrapper\build --config Release -- /m /v:minimal || exit /b 1
if not exist launcher\build mkdir launcher\build
if exist game\Help\hppoa.ico copy /y game\Help\hppoa.ico launcher\build\hppoa.ico >nul
if not exist launcher\build\CMakeCache.txt (
    "%CMAKE%" -S launcher -B launcher\build -A Win32 || exit /b 1
)
"%CMAKE%" --build launcher\build --config Release -- /m /v:minimal || exit /b 1
if exist game\System\hppoa.exe (
    copy /y wrapper\build\out\Release\d3d8.dll game\System\ >nul
    copy /y launcher\build\Release\HarryPotterAzkaban.exe game\ >nul
    if not exist game\HP3Revived.ini if exist wrapper\HP3Revived.ini copy /y wrapper\HP3Revived.ini game\ >nul
    echo game\System\d3d8.dll and game\HarryPotterAzkaban.exe updated
) else (
    echo game\ not built yet: run python tools\build.py
)
