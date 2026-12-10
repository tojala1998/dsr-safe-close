@echo off
rem Builds DSR-SafeClose.dll (Visual Studio 2022 with the C++ x64 tools). Run from this folder.
rem The same DLL, renamed iphlpapi.dll, also works with no loader at all (see the README).
cd /d "%~dp0"
if not exist build mkdir build
set "PATH=%SystemRoot%\System32;%SystemRoot%;%SystemRoot%\System32\Wbem"
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul
if errorlevel 1 ( echo vcvars failed & exit /b 1 )
ml64 /nologo /c /Fo build\exports.obj src\exports.asm
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /LD /Fobuild\ /Febuild\DSR-SafeClose.dll src\safeclose.cpp build\exports.obj /link /DEF:src\iphlpapi.def /OPT:REF
if errorlevel 1 exit /b 1
copy /y build\DSR-SafeClose.dll build\iphlpapi.dll >nul
echo BUILD OK
