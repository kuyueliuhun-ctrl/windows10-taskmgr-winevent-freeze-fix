@echo off
setlocal
set "TM_SELF=%~f0"
set "TM_NOPAUSE="
if /I "%~1"=="--no-pause" set "TM_NOPAUSE=1"
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { exit 1 }"
if errorlevel 1 (
  echo Requesting administrator privileges...
  if defined TM_NOPAUSE (
    powershell.exe -NoProfile -Command "Start-Process -FilePath $env:TM_SELF -Verb RunAs -ArgumentList '--no-pause'"
  ) else (
    powershell.exe -NoProfile -Command "Start-Process -FilePath $env:TM_SELF -Verb RunAs"
  )
  if errorlevel 1 pause
  exit /b
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Uninstall_TmNoA11y.ps1"
set "RC=%ERRORLEVEL%"
echo.
if not "%RC%"=="0" (echo Uninstallation failed.) else (echo Uninstallation complete.)
if not defined TM_NOPAUSE pause
exit /b %RC%
