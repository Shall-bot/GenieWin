# Builds GenieHook.dll and GenieRender.dll for x64 and ARM64 with Zig (no Visual Studio needed).
#   powershell -ExecutionPolicy Bypass -File build-native.ps1
param([string]$Zig = "D:\Tools\zig\zig.exe")
$ErrorActionPreference = "Stop"
$src = Join-Path $PSScriptRoot "src"
foreach ($a in @(@{ zig = "x86_64"; dir = "x64" }, @{ zig = "aarch64"; dir = "arm64" })) {
    $hook = Join-Path $src "GenieHook\$($a.dir)"; $render = Join-Path $src "GenieRender\$($a.dir)"
    New-Item -ItemType Directory -Force $hook, $render | Out-Null
    & $Zig cc -shared -O2 -target "$($a.zig)-windows-gnu" (Join-Path $src "GenieHook\hook.c") -o (Join-Path $hook "GenieHook.dll") -luser32 -ldwmapi
    if ($LASTEXITCODE -ne 0) { throw "GenieHook $($a.dir) failed" }
    & $Zig c++ -shared -O2 -target "$($a.zig)-windows-gnu" -fno-exceptions -fno-rtti (Join-Path $src "GenieRender\render.cpp") -o (Join-Path $render "GenieRender.dll") -ld3d11 -ldxgi -ldcomp -ld3dcompiler_47 -luser32
    if ($LASTEXITCODE -ne 0) { throw "GenieRender $($a.dir) failed" }
    Write-Host "native $($a.dir): ok"
}
