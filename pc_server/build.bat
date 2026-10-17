@echo off
rem Builds build_pc\ambe_pc_server.exe with CMake and Ninja.
rem Compiler: w64devkit (portable MinGW, https://github.com/skeeto/w64devkit) if found in %W64DEVKIT%
rem (default %USERPROFILE%\tools\w64devkit), otherwise Visual Studio's MSVC (needs the Windows SDK; set
rem VCVARS if vcvars64.bat is somewhere else).
setlocal
if not defined W64DEVKIT set "W64DEVKIT=%USERPROFILE%\tools\w64devkit"
if exist "%W64DEVKIT%\bin\gcc.exe" (
    set "PATH=%W64DEVKIT%\bin;%PATH%"
    set "CC=gcc"
) else (
    if not defined VCVARS set "VCVARS=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
    call "%VCVARS%" >nul || exit /b 1
)
cd /d "%~dp0.."
cmake -S pc_server -B build_pc -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build build_pc || exit /b 1
echo Built build_pc\ambe_pc_server.exe
