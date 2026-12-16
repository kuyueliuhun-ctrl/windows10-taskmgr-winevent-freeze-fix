@echo off
setlocal
where gcc >nul 2>nul
if errorlevel 1 (
  echo gcc not found. Install MinGW-w64 and put gcc.exe on PATH.
  exit /b 1
)
if not exist dist mkdir dist
gcc -O2 -s -shared -static-libgcc -o dist\tm_accessibility_filter.dll src\tm_accessibility_filter.c
if errorlevel 1 exit /b 1
gcc -O2 -s -static-libgcc -municode -o dist\TmNoA11y.exe src\TmNoA11y.c -luser32
if errorlevel 1 exit /b 1
copy /y scripts\Run_TmNoA11y.cmd dist\ >nul
echo Built into dist
dir /b dist
endlocal
