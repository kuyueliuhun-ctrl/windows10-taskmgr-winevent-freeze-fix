@echo off
setlocal
rem build.ps1 handles GCC discovery and builds all binaries, scripts and licenses.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1"
exit /b %ERRORLEVEL%
