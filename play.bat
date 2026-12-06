@echo off
cd /d "%~dp0game"
if not exist axelay.exe (
  echo Not built yet: drag your ROM onto build_game.bat first.
  pause
  exit /b 1
)
start "" axelay.exe game.rom
