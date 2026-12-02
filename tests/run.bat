@echo off
setlocal
rem Works both under modmanager\mods\NoConnect and next to the manager checkout.
for %%I in ("%~dp0..\..\..") do set "HUB=%%~fI"
if not exist "%HUB%\common\msvc.bat" for %%I in ("%~dp0..\..\modmanager") do set "HUB=%%~fI"
call "%HUB%\common\msvc.bat"
if errorlevel 1 exit /b 1
if not exist "%HUB%\out\obj\NoConnectTests" mkdir "%HUB%\out\obj\NoConnectTests"
cl /nologo /std:c++17 /EHsc /W4 /MT /I"%HUB%\common" /I"%~dp0..\src" /Fo"%HUB%\out\obj\NoConnectTests\\" /Fe"%HUB%\out\obj\NoConnectTests\offline-tests.exe" "%~dp0offline_tests.cpp" "%~dp0..\src\Offline.cpp" "%~dp0..\src\Connection.cpp" /link kernel32.lib user32.lib
if errorlevel 1 exit /b 1
"%HUB%\out\obj\NoConnectTests\offline-tests.exe"
exit /b %errorlevel%
