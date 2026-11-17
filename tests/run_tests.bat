@echo off
rem Builds and runs the unit tests. Usage: tests\run_tests.bat [output-dir]
setlocal
set "OUT=%~1"
if "%OUT%"=="" set "OUT=%~dp0..\build\tests"
if not exist "%OUT%" mkdir "%OUT%"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
where cl >nul 2>&1 || (echo Could not set up the MSVC environment. & exit /b 1)

cl /nologo /std:c++20 /EHsc /W4 /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX "%~dp0ini_test.cpp" "%~dp0..\src\Ini.cpp" /Fo"%OUT%\\" /Fe"%OUT%\ini_test.exe" || exit /b 1
"%OUT%\ini_test.exe"
