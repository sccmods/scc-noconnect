@echo off
rem Put this next to Conviction_game.exe. The ASI must be installed in scripts.
cd /d "%~dp0"
if not exist "Conviction_game.exe" (
    echo Put Launch-Direct.cmd in the game's src\system folder.
    pause
    exit /b 1
)
"Conviction_game.exe"
