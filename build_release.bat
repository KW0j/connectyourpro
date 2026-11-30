@echo off
setlocal
if defined VSCMD_ARG_TGT_ARCH goto :tools
if defined CYP_VS_ROOT goto :vcvars
set "FINDER=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%FINDER%" for /f "usebackq delims=" %%V in (`"%FINDER%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "CYP_VS_ROOT=%%V"
if not defined CYP_VS_ROOT (
    echo Open an x64 Developer Command Prompt or set CYP_VS_ROOT to your Visual Studio installation.
    exit /b 1
)
:vcvars
call "%CYP_VS_ROOT%\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
:tools
if /i not "%VSCMD_ARG_TGT_ARCH%"=="x64" (
    echo An x64 MSVC environment is required.
    exit /b 1
)
pushd "%~dp0testapp"
cmake --preset windows-x64-release
if errorlevel 1 goto :failed
cmake --build --preset windows-x64-release
if errorlevel 1 goto :failed
ctest --preset windows-x64-release
if errorlevel 1 goto :failed
popd
echo Built %~dp0build\testapp.exe
exit /b 0
:failed
popd
exit /b 1
