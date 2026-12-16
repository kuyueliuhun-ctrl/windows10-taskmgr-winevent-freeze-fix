# SPDX-License-Identifier: MIT
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$dist = Join-Path $root 'dist'
New-Item -ItemType Directory -Force -Path $dist | Out-Null

$gcc = $null
$cmd = Get-Command gcc -ErrorAction SilentlyContinue
if ($cmd) { $gcc = $cmd.Source }
if (-not $gcc) {
    foreach ($p in @('C:\mingw64\bin\gcc.exe', 'C:\msys64\mingw64\bin\gcc.exe')) {
        if (Test-Path -LiteralPath $p) { $gcc = $p; break }
    }
}
if (-not $gcc) { throw 'gcc not found. Install MinGW-w64 and put gcc.exe on PATH.' }
Write-Host "Using $gcc"

& $gcc -O2 -s -shared -static-libgcc -o (Join-Path $dist 'tm_accessibility_filter.dll') (Join-Path $root 'src\tm_accessibility_filter.c')
if ($LASTEXITCODE -ne 0) { throw 'DLL build failed' }

& $gcc -O2 -s -static-libgcc -municode -o (Join-Path $dist 'TmNoA11y.exe') (Join-Path $root 'src\TmNoA11y.c') -luser32
if ($LASTEXITCODE -ne 0) { throw 'EXE build failed' }

& $gcc -O2 -s -static-libgcc -municode -mwindows -o (Join-Path $dist 'TmNoA11yWatch.exe') (Join-Path $root 'src\TmNoA11yWatch.c')
if ($LASTEXITCODE -ne 0) { throw 'Watcher EXE build failed' }

foreach ($name in @('Run_TmNoA11y.cmd', 'Install_TmNoA11y.cmd', 'Install_TmNoA11y.ps1', 'Uninstall_TmNoA11y.cmd', 'Uninstall_TmNoA11y.ps1')) {
    Copy-Item -LiteralPath (Join-Path $root "scripts\$name") -Destination (Join-Path $dist $name) -Force
}
Copy-Item -LiteralPath (Join-Path $root 'LICENSE') -Destination (Join-Path $dist 'LICENSE') -Force
Write-Host 'Built into dist:'
Get-ChildItem -LiteralPath $dist | Select-Object Name, Length, LastWriteTime | Format-Table -AutoSize
