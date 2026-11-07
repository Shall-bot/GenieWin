# Installs (or updates) GenieWin into a fixed folder and points "Start with Windows" at it.
#
#   powershell -ExecutionPolicy Bypass -File D:\Project\GenieWin\install.ps1
#
# - Builds a Release publish of GenieWin into .\publish (outside bin, so cleaning or rebuilding
#   never breaks the installed copy; outside AppData, because Edge/Chrome/Explorer refuse to load
#   the hook DLL from there).
# - Stops a running GenieWin first (its files are in use), then starts the installed copy.
# - Sets the per-user startup entry (HKCU\...\Run\GenieWin) to the installed exe.
#   Pass -NoStartup to leave the startup entry alone.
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

if (-not $NoStartup) {
    Set-ItemProperty -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run" -Name "GenieWin" -Value "`"$exe`""
    Write-Host "Start with Windows -> $exe"
}

Start-Process $exe
Write-Host "GenieWin started from $exe"
