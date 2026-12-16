# SPDX-License-Identifier: MIT
# Installs the per-user, highest-privilege logon watcher that keeps the
# Task Manager accessibility filter loaded after Task Manager is reopened.
# Must be run from an elevated (administrator) Windows PowerShell.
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
    Write-Error 'Administrator privileges are required. Run Install_TmNoA11y.cmd instead (it requests UAC elevation).'
    exit 1
}

$sourceDir = $PSScriptRoot
if (-not (Test-Path -LiteralPath (Join-Path $sourceDir 'TmNoA11yWatch.exe'))) {
    $fallback = Join-Path (Split-Path -Parent $PSScriptRoot) 'dist'
    if (Test-Path -LiteralPath (Join-Path $fallback 'TmNoA11yWatch.exe')) {
        $sourceDir = $fallback
    } else {
        throw 'TmNoA11yWatch.exe not found next to this script. Extract the full release ZIP first.'
    }
}

$required = @('TmNoA11yWatch.exe', 'tm_accessibility_filter.dll', 'TmNoA11y.exe', 'Run_TmNoA11y.cmd', 'LICENSE')
foreach ($name in $required) {
    if (-not (Test-Path -LiteralPath (Join-Path $sourceDir $name))) {
        throw "Missing file from the release: $name"
    }
}

$existing = Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
if ($existing) {
    Stop-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 400
}
Get-Process -Name TmNoA11yWatch -ErrorAction SilentlyContinue | ForEach-Object {
    Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
}
Start-Sleep -Milliseconds 300

$null = New-Item -ItemType Directory -Force -Path $InstallDir
$sourceFull = [IO.Path]::GetFullPath($sourceDir).TrimEnd('\')
$installFull = [IO.Path]::GetFullPath($InstallDir).TrimEnd('\')
foreach ($name in $required) {
    $sourceFile = Join-Path $sourceDir $name
    $destFile = Join-Path $InstallDir $name
    if (-not [string]::Equals($sourceFull, $installFull, [StringComparison]::OrdinalIgnoreCase)) {
        Copy-Item -LiteralPath $sourceFile -Destination $destFile -Force
    }
}
Set-Content -LiteralPath (Join-Path $InstallDir $MarkerName) -Value 'TmNoA11y persistent watcher install' -Encoding ASCII

$watchExe = Join-Path $InstallDir 'TmNoA11yWatch.exe'
$user = [Security.Principal.WindowsIdentity]::GetCurrent().Name
$action = New-ScheduledTaskAction -Execute $watchExe -WorkingDirectory $InstallDir
$trigger = New-ScheduledTaskTrigger -AtLogOn -User $user
$principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Highest
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
    -StartWhenAvailable -DontStopOnIdleEnd -ExecutionTimeLimit ([TimeSpan]::Zero) `
    -MultipleInstances IgnoreNew -RestartCount 3 -RestartInterval (New-TimeSpan -Minutes 1)
$description = 'Injects tm_accessibility_filter.dll into every new Task Manager process. Installed by TmNoA11y.'
Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger -Principal $principal `
    -Settings $settings -Description $description -Force | Out-Null

Start-ScheduledTask -TaskName $TaskName
Start-Sleep -Seconds 2
$task = Get-ScheduledTask -TaskName $TaskName
Write-Host ''
Write-Host "Installed to:      $InstallDir"
Write-Host "Scheduled task:   $TaskName (At logon, highest privileges, user $user)"
Write-Host "Watcher state:    $($task.State)"
$watchLog = Join-Path $InstallDir 'tm_a11y_watch.log'
if (Test-Path -LiteralPath $watchLog) { Get-Content -LiteralPath $watchLog -Tail 5 }
if ($task.State -ne 'Running') {
    Write-Warning 'The scheduled task was created but is not running yet. Check Task Scheduler and the log in the install directory.'
    exit 1
}
Write-Host ''
Write-Host 'Done. Task Manager will now be filtered automatically every time it is opened.'
Write-Host 'Close Task Manager and open it again (by any method) to verify.'
exit 0
