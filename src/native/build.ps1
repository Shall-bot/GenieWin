# Builds the native GenieWin for x64 (default) or arm64.
#   powershell -ExecutionPolicy Bypass -File src\native\build.ps1 [-Arch arm64] [-Zig path]
# Output:
#   out\<arch>\GenieWin.exe (+ GenieHook.dll, GenieRender.dll)  development / portable copy
#   dist\GenieWin-Setup-<arch>.exe                              the same exe; with no DLLs next to
#                                                               it, it runs as the installer
# Both DLLs are embedded in the exe (RCDATA 101/102) and written next to the installed exe.
param([string]$Arch = "x64", [string]$Zig = "D:\Tools\zig\zig.exe")
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$root = Split-Path (Split-Path $here)
$target = if ($Arch -eq "arm64") { "aarch64-windows-gnu" } else { "x86_64-windows-gnu" }
$out = Join-Path $root "out\$Arch"
New-Item -ItemType Directory -Force $out | Out-Null

$hook = Join-Path $root "src\GenieHook\$Arch\GenieHook.dll"
$render = Join-Path $root "src\GenieRender\$Arch\GenieRender.dll"
Copy-Item $hook, $render $out -Force
$embed = Join-Path $out "embed.rc"
Set-Content -Encoding ASCII $embed "101 RCDATA `"GenieHook.dll`"`r`n102 RCDATA `"GenieRender.dll`""   # next to embed.rc

$src = "main.cpp", "anim.cpp", "capture.cpp", "cache.cpp", "taskbar.cpp", "qoi.cpp", "ui.cpp", "install.cpp", "GenieWin.rc" | % { Join-Path $here $_ }
& $Zig c++ -O2 -target $target -std=c++17 -fno-exceptions -fno-rtti -municode -DUNICODE -D_UNICODE @src $embed `
    -o (Join-Path $out "GenieWin.exe") "-Wl,--subsystem,windows" `
    -luser32 -lgdi32 -lshell32 -lole32 -loleaut32 -luuid -ldwmapi -lshcore -lpsapi -lversion -ladvapi32 -lpropsys
if ($LASTEXITCODE -ne 0) { throw "native build failed" }
Remove-Item $embed, (Join-Path $out "GenieWin.pdb") -ErrorAction SilentlyContinue

$dist = Join-Path $root "dist"
New-Item -ItemType Directory -Force $dist | Out-Null
Copy-Item (Join-Path $out "GenieWin.exe") (Join-Path $dist "GenieWin-Setup-$Arch.exe") -Force
Get-ChildItem (Join-Path $out "GenieWin.exe"), (Join-Path $dist "GenieWin-Setup-$Arch.exe") | % { "{0,-28} {1,8:N0} KB" -f $_.Name, ($_.Length / 1KB) }
