// Self-installation. The setup file is GenieWin.exe itself with both DLLs embedded (RCDATA 101/102).
// Run from anywhere else it offers to install, per user and without admin rights, into
// %LOCALAPPDATA%\Programs\GenieWin (Edge/Chrome/Explorer load the hook from there), with a Start
// menu shortcut, "Start with Windows" and an uninstall entry in Settings > Apps.
#include "genie.h"
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>

namespace {
std::wstring Known(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) s = p;
    CoTaskMemFree(p);
    return s;
}
std::wstring SelfPath() { wchar_t b[MAX_PATH]; GetModuleFileNameW(nullptr, b, MAX_PATH); return b; }
std::wstring InstalledExe() { return InstallDir() + L"\\GenieWin.exe"; }
std::wstring ShortcutPath() { return Known(FOLDERID_Programs) + L"\\GenieWin.lnk"; }
std::wstring SettingsDir() { return Known(FOLDERID_LocalAppData) + L"\\GenieWin"; }
const wchar_t* kUninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\GenieWin";
const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

bool FileExists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool ReadFileBytes(const std::wstring& p, std::vector<uint8_t>& out) {
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    GetFileSizeEx(f, &sz);
    out.resize((size_t)sz.QuadPart);
    DWORD rd = 0;
    bool ok = ReadFile(f, out.data(), (DWORD)out.size(), &rd, nullptr) && rd == out.size();
    CloseHandle(f);
    return ok;
}

bool WriteFileBytes(const std::wstring& p, const void* data, DWORD size) {
    HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    bool ok = WriteFile(f, data, size, &wr, nullptr) && wr == size;
    CloseHandle(f);
    return ok;
}

// Asks a running GenieWin (this version or v0.1) to quit through its named event, then waits.
void StopRunning() {
    if (HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"GenieWin.Quit")) { SetEvent(ev); CloseHandle(ev); }
    DWORD self = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (pe.th32ProcessID == self || _wcsicmp(pe.szExeFile, L"GenieWin.exe") != 0) continue;
        if (HANDLE hp = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pe.th32ProcessID)) {
            if (WaitForSingleObject(hp, 5000) == WAIT_TIMEOUT) TerminateProcess(hp, 0);
            CloseHandle(hp);
        }
    }
    CloseHandle(snap);
}

void CreateShortcut(const std::wstring& lnk, const std::wstring& target) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IShellLinkW* sl = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) {
        sl->SetPath(target.c_str());
        sl->SetWorkingDirectory(InstallDir().c_str());
        sl->SetDescription(L"Genie animation for minimizing, restoring and opening windows");
        sl->SetIconLocation(target.c_str(), 0);
        IPersistFile* pf = nullptr;
        if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf)))) { pf->Save(lnk.c_str(), TRUE); pf->Release(); }
        sl->Release();
    }
    CoUninitialize();
}

void SetString(HKEY k, const wchar_t* name, const std::wstring& v) {
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}
void SetDword(HKEY k, const wchar_t* name, DWORD v) { RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&v, sizeof(v)); }

DWORD FolderSizeKb(const std::wstring& dir) {
    ULONGLONG total = 0;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) total += ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow; } while (FindNextFileW(f, &fd));
    FindClose(f);
    return (DWORD)(total / 1024);
}

// Did GenieWin (this version's settings.ini, or v0.1's settings.json) turn Windows' animation off?
bool WeTurnedOffSystemAnimation() {
    std::wstring dir = SettingsDir();
    if (GetPrivateProfileIntW(L"GenieWin", L"TurnedOffSystemAnimation", 0, (dir + L"\\settings.ini").c_str())) return true;
    std::vector<uint8_t> json;
    if (ReadFileBytes(dir + L"\\settings.json", json)) {
        std::string s(json.begin(), json.end());
        size_t p = s.find("\"TurnedOffSystemAnimation\"");
        if (p != std::string::npos && s.find("true", p) < s.find_first_of(",}", p)) return true;
    }
    return false;
}

bool Install(std::wstring& error, const std::function<void(const std::wstring&)>& progress) {
    progress(L"Closing GenieWin if it is running…");
    StopRunning();
    progress(L"Copying files…");
    std::wstring dir = InstallDir();
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    std::wstring exe = InstalledExe();
    if (FileExists(exe) && !DeleteFileW(exe.c_str())) {
        wchar_t aside[64];
        swprintf(aside, 64, L".old-%llu", GetTickCount64());
        MoveFileExW(exe.c_str(), (exe + aside).c_str(), MOVEFILE_REPLACE_EXISTING); // allowed while in use
    }
    if (!CopyFileW(SelfPath().c_str(), exe.c_str(), FALSE)) { error = L"Could not copy GenieWin.exe (error " + std::to_wstring(GetLastError()) + L")"; return false; }
    if (!ExtractNativeDlls(dir)) { error = L"Could not write the GenieWin DLLs"; return false; }
    WIN32_FIND_DATAW fd; // clean up files moved aside earlier
    HANDLE f = FindFirstFileW((dir + L"\\*.old-*").c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) { do DeleteFileW((dir + L"\\" + fd.cFileName).c_str()); while (FindNextFileW(f, &fd)); FindClose(f); }

    progress(L"Adding Start menu entry and uninstaller…");
    CreateShortcut(ShortcutPath(), exe);
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstallKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        SetString(k, L"DisplayName", L"GenieWin");
        SetString(k, L"DisplayVersion", GENIEWIN_VERSION);
        SetString(k, L"Publisher", L"Shall-bot");
        SetString(k, L"DisplayIcon", exe);
        SetString(k, L"InstallLocation", dir);
        SetString(k, L"URLInfoAbout", L"https://github.com/Shall-bot/GenieWin");
        SetString(k, L"UninstallString", L"\"" + exe + L"\" --uninstall");
        SetString(k, L"QuietUninstallString", L"\"" + exe + L"\" --uninstall --quiet");
        SetDword(k, L"NoModify", 1);
        SetDword(k, L"NoRepair", 1);
        SetDword(k, L"EstimatedSize", FolderSizeKb(dir));
        RegCloseKey(k);
    }
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        SetString(k, L"GenieWin", L"\"" + exe + L"\"");
        RegCloseKey(k);
    }
    LogF(L"installed %s to %s", GENIEWIN_VERSION, dir.c_str());
    return true;
}

void Uninstall(const std::function<void(const std::wstring&)>& progress) {
    progress(L"Closing GenieWin…");
    StopRunning();
    if (WeTurnedOffSystemAnimation()) {
        SetSystemMinimizeAnimationOn(true); // GenieWin turned it off, so put it back
        LogF(L"uninstall: Windows minimize animation turned back on");
    }
    progress(L"Removing Start menu entry, startup entry and uninstaller…");
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) { RegDeleteValueW(k, L"GenieWin"); RegCloseKey(k); }
    DeleteFileW(ShortcutPath().c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey);

    progress(L"Removing files…");
    // This exe runs from the install folder and other apps may still hold the hook DLL, so a helper
    // deletes the folders once we have exited, and again at the next sign-in for anything locked.
    std::wstring a = InstallDir(), b = SettingsDir();
    wchar_t cmd[2048];
    swprintf(cmd, 2048,
             L"powershell.exe -NoProfile -NonInteractive -WindowStyle Hidden -Command \"Wait-Process -Id %lu -Timeout 120 "
             L"-ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 500; Remove-Item -LiteralPath '%s','%s' -Recurse -Force "
             L"-ErrorAction SilentlyContinue\"",
             GetCurrentProcessId(), a.c_str(), b.c_str());
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        SetString(k, L"GenieWinCleanup", L"cmd.exe /c rmdir /s /q \"" + a + L"\" & rmdir /s /q \"" + b + L"\"");
        RegCloseKey(k);
    }
}
} // namespace

std::wstring InstallDir() { return Known(FOLDERID_LocalAppData) + L"\\Programs\\GenieWin"; }

bool IsSetupRun() {
    std::wstring self = SelfPath(), dir = self.substr(0, self.find_last_of(L'\\'));
    if (_wcsicmp(self.c_str(), InstalledExe().c_str()) == 0) return false;
    // a development or portable copy has its DLLs next to it
    return !(FileExists(dir + L"\\GenieHook.dll") && FileExists(dir + L"\\GenieRender.dll"));
}

bool ExtractNativeDlls(const std::wstring& dir) {
    struct { int id; const wchar_t* name; } items[] = {{101, L"GenieHook.dll"}, {102, L"GenieRender.dll"}};
    bool ok = true;
    for (auto& it : items) {
        HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(it.id), (LPCWSTR)RT_RCDATA);
        if (!r) continue; // built without embedded DLLs
        HGLOBAL g = LoadResource(nullptr, r);
        const void* data = LockResource(g);
        DWORD size = SizeofResource(nullptr, r);
        std::wstring path = dir + L"\\" + it.name;
        std::vector<uint8_t> existing;
        if (ReadFileBytes(path, existing) && existing.size() == size && memcmp(existing.data(), data, size) == 0) continue;
        if (!WriteFileBytes(path, data, size)) {
            wchar_t aside[64];
            swprintf(aside, 64, L".old-%llu", GetTickCount64());
            MoveFileExW(path.c_str(), (path + aside).c_str(), MOVEFILE_REPLACE_EXISTING); // still loaded: move aside
            ok = WriteFileBytes(path, data, size) && ok;
        }
    }
    return ok;
}

bool SystemMinimizeAnimationIsOn() {
    ANIMATIONINFO ai{sizeof(ai)};
    return SystemParametersInfoW(SPI_GETANIMATION, sizeof(ai), &ai, 0) && ai.iMinAnimate;
}

bool SetSystemMinimizeAnimationOn(bool on) {
    ANIMATIONINFO ai{sizeof(ai), on ? 1 : 0};
    return SystemParametersInfoW(SPI_SETANIMATION, sizeof(ai), &ai, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != 0;
}

int RunSetup() {
    bool update = FileExists(InstalledExe());
    std::wstring body = update
        ? L"GenieWin is already installed. This installs version " GENIEWIN_VERSION L".\n\n"
        : L"GenieWin plays a genie animation when you minimize, restore or open app windows.\n\n";
    body += L"It installs for your account only (no admin rights) into\n" + InstallDir() +
            L",\nstarts with Windows, and can be removed in Settings › Apps › Installed apps.";
    Dialog dlg(update ? L"Update GenieWin" : L"Install GenieWin", body);
    bool busy = false;
    dlg.SetButtons({update ? L"Update" : L"Install", L"Cancel"}, 0, [&](int b) {
        if (busy) return;
        if (b == 1) { dlg.Close(); return; }
        busy = true;
        dlg.SetButtons({}, 0, nullptr);
        std::wstring error;
        bool ok = Install(error, [&](const std::wstring& s) { dlg.SetStatus(s); });
        if (ok) {
            dlg.SetStatus(L"Done. GenieWin is starting; its icon is in the taskbar corner (maybe under ^).");
            ShellExecuteW(nullptr, L"open", InstalledExe().c_str(), nullptr, InstallDir().c_str(), SW_SHOWNORMAL);
        } else {
            dlg.SetStatus(L"Install failed: " + error);
            LogF(L"install failed: %s", error.c_str());
        }
        dlg.SetButtons({L"Close"}, 0, [&](int) { dlg.Close(); });
        busy = false;
    });
    dlg.Show(true);
    dlg.RunModal();
    return 0;
}

int RunUninstall(bool quiet) {
    if (quiet) { Uninstall([](const std::wstring&) {}); return 0; }
    std::wstring body = L"This removes GenieWin, its settings, its Start menu entry and its startup entry.";
    if (WeTurnedOffSystemAnimation()) body += L"\n\nWindows' own minimize animation, which GenieWin turned off, will be turned back on.";
    Dialog dlg(L"Uninstall GenieWin?", body);
    dlg.SetButtons({L"Uninstall", L"Cancel"}, 0, [&](int b) {
        if (b == 1) { dlg.Close(); return; }
        dlg.SetButtons({}, 0, nullptr);
        Uninstall([&](const std::wstring& s) { dlg.SetStatus(s); });
        dlg.SetStatus(L"GenieWin has been removed.");
        dlg.SetButtons({L"Close"}, 0, [&](int) { dlg.Close(); });
    });
    dlg.Show(true);
    dlg.RunModal();
    return 0;
}
