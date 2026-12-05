@echo off
rem Builds build_dstar_pc\ (dstar_pc.exe with a window, dstar_cli.exe for scripts and tests) with CMake and Ninja;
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
rem Listening tests: a checkout of va3bpf/dmr-vocoder in %DMR_VOCODER_DIR% (default: dmr-vocoder next to this
rem repository) is built in as a second codec. Not for distribution (its licence, README).
if not defined DMR_VOCODER_DIR set "DMR_VOCODER_DIR=%CD%\..\dmr-vocoder"
set "DV_OPT="
if exist "%DMR_VOCODER_DIR%\c\ambe\ambe.h" set "DV_OPT=-DDMR_VOCODER_DIR=%DMR_VOCODER_DIR:\=/%"
cmake -S dstar_pc -B build_dstar_pc -G Ninja -DCMAKE_BUILD_TYPE=Release %DV_OPT% || exit /b 1
cmake --build build_dstar_pc || exit /b 1
echo Built build_dstar_pc\dstar_cli.exe and dstar_pc.exe
