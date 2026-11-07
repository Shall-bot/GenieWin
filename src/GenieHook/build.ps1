& D:\Tools\zig\zig.exe cc -shared -O2 -target x86_64-windows-gnu "$PSScriptRoot\hook.c" -o "$PSScriptRoot\GenieHook.dll" -luser32 -ldwmapi
