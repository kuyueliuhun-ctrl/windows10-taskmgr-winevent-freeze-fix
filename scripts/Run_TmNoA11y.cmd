@echo off
setlocal
cd /d "%~dp0"
if not exist "TmNoA11y.exe" (
  echo TmNoA11y.exe not found next to this script.
  pause
  exit /b 1
)
if not exist "tm_accessibility_filter.dll" (
  echo tm_accessibility_filter.dll not found next to this script.
  pause
  exit /b 1
)
TmNoA11y.exe
if errorlevel 1 pause
endlocal
