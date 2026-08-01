@echo off
setlocal

where cl >nul 2>nul
if errorlevel 1 (
  echo MSVC cl.exe was not found.
  echo Open "x64 Native Tools Command Prompt for VS" or install Visual Studio Build Tools with "Desktop development with C++".
  exit /b 1
)

if not exist build mkdir build

cl /nologo /utf-8 /std:c++17 /EHsc /O2 /MT /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /Fe:build\EasyKeyPatcher.exe src\EasyKeyPatcher.cpp user32.lib gdi32.lib comctl32.lib version.lib shell32.lib ole32.lib comdlg32.lib advapi32.lib urlmon.lib
if errorlevel 1 exit /b %ERRORLEVEL%

if not exist dist mkdir dist
copy /Y build\EasyKeyPatcher.exe dist\EasyKeyPatcher.exe >nul
exit /b %ERRORLEVEL%
