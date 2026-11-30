# Builds the native GenieWin host for x64 (default) or arm64 into out\<arch>\ with its two DLLs.
#   powershell -ExecutionPolicy Bypass -File src\native\build.ps1 [-Arch arm64] [-Zig path]
param([string]$Arch = "x64", [string]$Zig = "D:\Tools\zig\zig.exe")
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$target = if ($Arch -eq "arm64") { "aarch64-windows-gnu" } else { "x86_64-windows-gnu" }
$out = Join-Path (Split-Path (Split-Path $here)) "out\$Arch"
New-Item -ItemType Directory -Force $out | Out-Null
$src = "main.cpp", "anim.cpp", "capture.cpp", "cache.cpp", "taskbar.cpp", "qoi.cpp", "GenieWin.rc" | % { Join-Path $here $_ }
& $Zig c++ -O2 -target $target -std=c++17 -fno-exceptions -fno-rtti -municode -DUNICODE -D_UNICODE @src `
    -o (Join-Path $out "GenieWin.exe") "-Wl,--subsystem,windows" `
    -luser32 -lgdi32 -lshell32 -lole32 -loleaut32 -luuid -ldwmapi -lshcore -lpsapi -lversion -ladvapi32 -lpropsys
if ($LASTEXITCODE -ne 0) { throw "native build failed" }
$root = Split-Path (Split-Path $here)
Copy-Item (Join-Path $root "src\GenieHook\$Arch\GenieHook.dll"), (Join-Path $root "src\GenieRender\$Arch\GenieRender.dll") $out -Force
Get-ChildItem $out -File | % { "{0,-18} {1,8:N0} KB" -f $_.Name, ($_.Length / 1KB) }
