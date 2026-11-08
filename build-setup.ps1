# Builds the installers for other Windows 11 PCs into .\dist:
#   GenieWin-Setup-x64.exe    (Intel/AMD PCs)
#   GenieWin-Setup-arm64.exe  (ARM64 PCs, e.g. Snapdragon)
# Each is one self-contained file (the .NET runtime is included). Run it and click Install.
#   powershell -ExecutionPolicy Bypass -File build-setup.ps1
param([switch]$SkipNative)
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$dotnet = Join-Path $env:LOCALAPPDATA "Microsoft\dotnet\dotnet.exe"
if (-not (Test-Path $dotnet)) { $dotnet = "dotnet" }
if (-not $SkipNative) { & (Join-Path $root "build-native.ps1") }
$dist = Join-Path $root "dist"
New-Item -ItemType Directory -Force $dist | Out-Null
foreach ($arch in "x64", "arm64") {
    $out = Join-Path $root "obj\setup-$arch"
    if (Test-Path $out) { Remove-Item $out -Recurse -Force }
    & $dotnet publish (Join-Path $root "src\GenieWin\GenieWin.csproj") -c Release -r "win-$arch" --self-contained true `
        -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -p:EnableCompressionInSingleFile=true `
        -p:DebugType=none -p:GenerateDocumentationFile=false -o $out -nologo -v q
    if ($LASTEXITCODE -ne 0) { throw "publish $arch failed" }
    Copy-Item (Join-Path $out "GenieWin.exe") (Join-Path $dist "GenieWin-Setup-$arch.exe") -Force
    $f = Get-Item (Join-Path $dist "GenieWin-Setup-$arch.exe")
    Write-Host ("{0}  {1:0.0} MB" -f $f.Name, ($f.Length / 1MB))
}
