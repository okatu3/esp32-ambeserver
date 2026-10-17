@echo off
rem Builds build_vradio\ with CMake and Ninja; compiler as in pc_server\build.bat
rem (w64devkit in %W64DEVKIT%, default %USERPROFILE%\tools\w64devkit, otherwise MSVC via %VCVARS%).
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
cmake -S vradio -B build_vradio -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build build_vradio || exit /b 1
echo Built build_vradio\itap_sim.exe and build_vradio\vradio.exe
