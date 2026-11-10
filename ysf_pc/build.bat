@echo off
rem Builds build_ysf_pc\ (ysf_pc.exe with a window, ysf_cli.exe for scripts, ysf_test.exe) with CMake and Ninja;
rem compiler as in pc_server\build.bat (w64devkit in %W64DEVKIT%, default %USERPROFILE%\tools\w64devkit,
rem otherwise MSVC via %VCVARS%).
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
cmake -S ysf_pc -B build_ysf_pc -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build build_ysf_pc || exit /b 1
echo Built build_ysf_pc\ysf_cli.exe, ysf_test.exe and ysf_pc.exe
