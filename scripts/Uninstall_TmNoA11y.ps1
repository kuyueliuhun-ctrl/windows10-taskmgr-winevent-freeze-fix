# SPDX-License-Identifier: MIT
# Removes the logon watcher, its scheduled task and its install directory.
# A running Task Manager has the injected DLL loaded, so it is closed first
# to release the file lock and remove the in-memory hook.
$ErrorActionPreference = 'Stop'

$TaskName = 'TmNoA11yWatcher'
$InstallDir = Join-Path $env:ProgramFiles 'TmNoA11y'
$MarkerName = '.tmnoa11y-install'

function Test-IsAdministrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

if (-not (Test-IsAdministrator)) {
    Write-Error 'Administrator privileges are required. Run Uninstall_TmNoA11y.cmd instead (it requests UAC elevation).'
    exit 1
}

$existing = Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
if ($existing) {
    Stop-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
    Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false
    Write-Host "Removed scheduled task: $TaskName"
} else {
    Write-Host "Scheduled task not found: $TaskName"
}

Get-Process -Name TmNoA11yWatch -ErrorAction SilentlyContinue | ForEach-Object {
    Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
}
Start-Sleep -Milliseconds 500

$tm = @(Get-Process -Name taskmgr -ErrorAction SilentlyContinue)
if ($tm.Count -gt 0) {
    Write-Host 'Closing Task Manager to remove the injected hook and release its DLL...'
    foreach ($p in $tm) {
        try { [void]$p.CloseMainWindow() } catch {}
    }
    $deadline = (Get-Date).AddSeconds(5)
    while ((Get-Date) -lt $deadline -and @(Get-Process -Name taskmgr -ErrorAction SilentlyContinue).Count -gt 0) {
        Start-Sleep -Milliseconds 150
    }
    $left = @(Get-Process -Name taskmgr -ErrorAction SilentlyContinue)
    if ($left.Count -gt 0) {
        Write-Host 'Task Manager did not close normally; stopping it so the DLL can be removed.'
        foreach ($p in $left) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
        Start-Sleep -Milliseconds 500
    }
    if (@(Get-Process -Name taskmgr -ErrorAction SilentlyContinue).Count -gt 0) {
        Write-Host 'Task Manager is still running. Close it and run this uninstaller again.'
        exit 2
    }
}

if (Test-Path -LiteralPath $InstallDir) {
    $looksLikeOurs = (Test-Path -LiteralPath (Join-Path $InstallDir $MarkerName)) -or
        (Test-Path -LiteralPath (Join-Path $InstallDir 'TmNoA11yWatch.exe')) -or
        (Test-Path -LiteralPath (Join-Path $InstallDir 'tm_accessibility_filter.dll'))
    if ($looksLikeOurs) {
        $removed = $false
        $lastError = ''
        for ($i = 0; $i -lt 10 -and -not $removed; $i++) {
            try {
                Remove-Item -LiteralPath $InstallDir -Recurse -Force -ErrorAction Stop
                $removed = $true
            } catch {
                $lastError = $_.Exception.Message
                Start-Sleep -Milliseconds 250
            }
        }
        if ($removed) {
            Write-Host "Removed install directory: $InstallDir"
        } else {
            Write-Host "Could not remove $InstallDir : $lastError"
            Write-Host 'Close anything that is still using the filter and run this uninstaller again.'
            exit 3
        }
    } else {
        Write-Warning "$InstallDir was not created by this installer; left it untouched."
    }
}

Write-Host ''
Write-Host 'Uninstalled. Task Manager was closed to release the DLL; reopen it if you still need it.'
Write-Host 'Reopening Task Manager will no longer auto-inject the filter.'
exit 0
