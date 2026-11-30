# Installs (or updates) GenieWin into a fixed folder and points "Start with Windows" at it.
#
#   powershell -ExecutionPolicy Bypass -File D:\Project\GenieWin\install.ps1
#
# - Builds a Release publish of GenieWin into .\publish (outside bin, so cleaning or rebuilding
#   never breaks the installed copy).
# - Stops a running GenieWin first (its files are in use), then starts the installed copy.
# - Sets the per-user startup entry (HKCU\...\Run\GenieWin) to the installed exe.
#   Pass -NoStartup to leave the startup entry alone.
#
# The startup entry is written, and GenieWin started, through a short-lived scheduled task. A
# script run from inside a packaged app (e.g. a terminal in the Claude desktop app) has its
# HKCU/AppData writes virtualized into that app's private copy, so a plain registry write would
# never be seen by Windows at sign-in. The Task Scheduler service runs the helper in the real
# user context, exactly like a sign-in does.
param([switch]$NoStartup)
$ErrorActionPreference = "Stop"

$root    = $PSScriptRoot
$project = Join-Path $root "src\GenieWin\GenieWin.csproj"
$target  = Join-Path $root "publish"
$exe     = Join-Path $target "GenieWin.exe"
$dotnet  = Join-Path $env:LOCALAPPDATA "Microsoft\dotnet\dotnet.exe"
if (-not (Test-Path $dotnet)) { $dotnet = "dotnet" }

Write-Host "Stopping GenieWin (if running)..."
Get-Process GenieWin -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 800

Write-Host "Publishing to $target ..."
& $dotnet publish $project -c Release -r win-x64 --self-contained false -o $target -nologo -v q
if ($LASTEXITCODE -ne 0) { throw "publish failed ($LASTEXITCODE)" }

# helper: set the Run entry (unless -NoStartup) and start GenieWin, in the real user context
$cmds = @()
if (-not $NoStartup) {
    $cmds += "reg add HKCU\Software\Microsoft\Windows\CurrentVersion\Run /v GenieWin /t REG_SZ /d `"\`"$exe\`"`" /f"
}
$cmds += "start `"`" `"$exe`""
$helper = Join-Path $env:TEMP "geniewin-install-helper.cmd"
Set-Content -Path $helper -Value ("@echo off`r`n" + ($cmds -join "`r`n")) -Encoding ASCII

$name = "GenieWin install helper"
$action = New-ScheduledTaskAction -Execute "cmd.exe" -Argument "/c `"$helper`""
$principal = New-ScheduledTaskPrincipal -UserId "$env:USERDOMAIN\$env:USERNAME" -LogonType Interactive -RunLevel Limited
Register-ScheduledTask -TaskName $name -Action $action -Principal $principal -Force | Out-Null
Start-ScheduledTask -TaskName $name
for ($i = 0; $i -lt 40 -and (Get-ScheduledTask -TaskName $name).State -eq "Running"; $i++) { Start-Sleep -Milliseconds 250 }
Unregister-ScheduledTask -TaskName $name -Confirm:$false

if (-not $NoStartup) { Write-Host "Start with Windows -> $exe" }
Write-Host "GenieWin started from $exe"
