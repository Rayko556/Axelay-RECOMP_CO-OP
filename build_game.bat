@echo off
setlocal
cd /d "%~dp0"
if "%~1"=="" (
  echo Drag your Axelay ROM file onto this file.
  pause
  exit /b 1
)
tools\python\python.exe tools\src\build_from_rom.py "%~1" --work "%~dp0game"
if errorlevel 1 (
  echo.
  echo The build did not finish. Read the message above.
  pause
  exit /b 1
)
echo.
echo Done. Start play.bat
pause
