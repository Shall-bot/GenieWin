// Taskbar button lookup through UI Automation (buttons on Shell_TrayWnd / Shell_SecondaryTrayWnd
// carry AutomationId "Appid: <AppUserModelID>"). Scans run on a background MTA thread; lookups
// only read the cached list.
#include "genie.h"
#include <uiautomation.h>
#include <shobjidl.h>
#include <propkey.h>
#include <propvarutil.h>
#include <appmodel.h>
#include <wctype.h>

namespace {
struct Button { std::wstring id, name; RECT rect; };

SRWLOCK g_lock = SRWLOCK_INIT;
std::vector<Button> g_buttons;
HANDLE g_wake, g_done, g_thread;
volatile LONG g_stop;
ULONGLONG g_lastScan;

std::wstring Lower(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }
bool StartsWith(const std::wstring& s, const std::wstring& p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
bool EndsWith(const std::wstring& s, const std::wstring& p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }

std::vector<Button> Scan(IUIAutomation* uia) {
    std::vector<Button> out;
    IUIAutomationElement* root = nullptr;
    if (FAILED(uia->GetRootElement(&root)) || !root) return out;
    VARIANT v1, v2;
    v1.vt = VT_BSTR; v1.bstrVal = SysAllocString(L"Shell_TrayWnd");
    v2.vt = VT_BSTR; v2.bstrVal = SysAllocString(L"Shell_SecondaryTrayWnd");
    IUIAutomationCondition *c1 = nullptr, *c2 = nullptr, *trayCond = nullptr, *btnCond = nullptr;
    uia->CreatePropertyCondition(UIA_ClassNamePropertyId, v1, &c1);
    uia->CreatePropertyCondition(UIA_ClassNamePropertyId, v2, &c2);
    uia->CreateOrCondition(c1, c2, &trayCond);
    VARIANT vb; vb.vt = VT_I4; vb.lVal = UIA_ButtonControlTypeId;
    uia->CreatePropertyCondition(UIA_ControlTypePropertyId, vb, &btnCond);
    IUIAutomationElementArray* trays = nullptr;
    if (trayCond && btnCond && SUCCEEDED(root->FindAll(TreeScope_Children, trayCond, &trays)) && trays) {
        int nt = 0;
        trays->get_Length(&nt);
        for (int i = 0; i < nt; i++) {
            IUIAutomationElement* tray = nullptr;
            if (FAILED(trays->GetElement(i, &tray)) || !tray) continue;
            IUIAutomationElementArray* btns = nullptr;
            if (SUCCEEDED(tray->FindAll(TreeScope_Descendants, btnCond, &btns)) && btns) {
                int nb = 0;
                btns->get_Length(&nb);
                for (int j = 0; j < nb; j++) {
                    IUIAutomationElement* b = nullptr;
                    if (FAILED(btns->GetElement(j, &b)) || !b) continue;
                    BSTR id = nullptr, name = nullptr;
                    RECT r{};
                    b->get_CurrentAutomationId(&id);
                    b->get_CurrentName(&name);
                    b->get_CurrentBoundingRectangle(&r);
                    if (id && StartsWith(id, L"Appid:") && r.right - r.left >= 4) {
                        std::wstring sid = id + 6;
                        while (!sid.empty() && sid[0] == L' ') sid.erase(0, 1);
                        out.push_back({sid, name ? name : L"", r});
                    }
                    SysFreeString(id);
                    SysFreeString(name);
                    b->Release();
                }
                btns->Release();
            }
            tray->Release();
        }
        trays->Release();
    }
    if (btnCond) btnCond->Release();
    if (trayCond) trayCond->Release();
    if (c1) c1->Release();
    if (c2) c2->Release();
    VariantClear(&v1);
    VariantClear(&v2);
    root->Release();
    return out;
}

DWORD WINAPI ScanThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IUIAutomation* uia = nullptr;
    CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), (void**)&uia);
    while (!g_stop) {
        WaitForSingleObject(g_wake, 30000);
        if (g_stop) break;
        ULONGLONG since = GetTickCount64() - g_lastScan;
        if (since < 800) Sleep((DWORD)(800 - since)); // throttle, but never drop a request
        g_lastScan = GetTickCount64();
        if (!uia) continue;
        auto list = Scan(uia);
        if (!list.empty()) { // an empty scan happens while Explorer rebuilds the taskbar: keep the old list
            AcquireSRWLockExclusive(&g_lock);
            g_buttons = std::move(list);
            ReleaseSRWLockExclusive(&g_lock);
        }
        SetEvent(g_done);
    }
    if (uia) uia->Release();
    CoUninitialize();
    return 0;
}

// ---- window identity
std::wstring WindowAumid(HWND h) {
    IPropertyStore* ps = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetPropertyStoreForWindow(h, IID_PPV_ARGS(&ps))) && ps) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(ps->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) out = pv.pwszVal;
        PropVariantClear(&pv);
        ps->Release();
    }
    return out;
}

void ProcessIdentity(HWND h, std::wstring& exe, std::wstring& aumid) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) return;
    wchar_t buf[1024];
    DWORD n = 1024;
    if (QueryFullProcessImageNameW(hp, 0, buf, &n)) exe.assign(buf, n);
    UINT32 len = 1024;
    if (GetApplicationUserModelId(hp, &len, buf) == ERROR_SUCCESS) aumid = buf;
    CloseHandle(hp);
}

std::wstring VersionString(const std::wstring& exe, const wchar_t* key) {
    DWORD dummy = 0, size = GetFileVersionInfoSizeW(exe.c_str(), &dummy);
    if (!size) return L"";
    std::vector<uint8_t> data(size);
    if (!GetFileVersionInfoW(exe.c_str(), 0, size, data.data())) return L"";
    struct LangCp { WORD lang, cp; }* tr = nullptr;
    UINT trLen = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", (void**)&tr, &trLen) || trLen < sizeof(LangCp)) return L"";
    wchar_t q[128];
    wsprintfW(q, L"\\StringFileInfo\\%04x%04x\\%s", tr->lang, tr->cp, key);
    wchar_t* val = nullptr;
    UINT vlen = 0;
    if (VerQueryValueW(data.data(), q, (void**)&val, &vlen) && val && vlen) return std::wstring(val);
    return L"";
}

// "GitHub Desktop - 1 running window pinned" -> "GitHub Desktop"
std::wstring AppName(const std::wstring& n) {
    size_t running = n.find(L" running window");
    if (running != std::wstring::npos) {
        size_t cut = n.rfind(L" - ", running);
        if (cut != std::wstring::npos) return n.substr(0, cut);
    }
    if (EndsWith(n, L" pinned")) return n.substr(0, n.size() - 7);
    return n;
}

RECT FallbackTarget(const MONITORINFO& mi) {
    RECT m = mi.rcMonitor, w = mi.rcWork;
    int cx = (m.left + m.right) / 2, cy = (m.top + m.bottom) / 2;
    auto at = [](int x, int y) { return RECT{x - 24, y - 24, x + 24, y + 24}; };
    if (w.bottom < m.bottom) return at(cx, (w.bottom + m.bottom) / 2);
    if (w.top > m.top) return at(cx, (m.top + w.top) / 2);
    if (w.left > m.left) return at((m.left + w.left) / 2, cy);
    if (w.right < m.right) return at((w.right + m.right) / 2, cy);
    return at(cx, m.bottom - 8); // auto-hide taskbar
}
} // namespace

void TaskbarInit() {
    g_wake = CreateEventW(nullptr, FALSE, TRUE, nullptr); // first scan right away
    g_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_thread = CreateThread(nullptr, 0, ScanThread, nullptr, 0, nullptr);
}

void TaskbarShutdown() {
    InterlockedExchange(&g_stop, 1);
    SetEvent(g_wake);
    if (g_thread) { WaitForSingleObject(g_thread, 2000); CloseHandle(g_thread); }
}

void TaskbarRefreshAsync() { SetEvent(g_wake); }

RECT TaskbarLocate(HWND h, const RECT& windowBounds, std::wstring* source) {
    std::vector<Button> buttons;
    AcquireSRWLockShared(&g_lock);
    buttons = g_buttons;
    ReleaseSRWLockShared(&g_lock);
    if (buttons.empty()) { // very first use: wait briefly for the initial scan
        ResetEvent(g_done);
        SetEvent(g_wake);
        WaitForSingleObject(g_done, 400);
        AcquireSRWLockShared(&g_lock);
        buttons = g_buttons;
        ReleaseSRWLockShared(&g_lock);
    }

    HMONITOR mon = MonitorFromRect(&windowBounds, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);

    std::wstring exe, procAumid;
    ProcessIdentity(h, exe, procAumid);
    std::wstring winAumid = Lower(WindowAumid(h));
    procAumid = Lower(procAumid);
    std::wstring exeName = exe.empty() ? L"" : Lower(exe.substr(exe.find_last_of(L'\\') + 1));
    std::wstring exeBase = exeName.size() > 4 ? exeName.substr(0, exeName.size() - 4) : exeName;
    std::wstring desc = exe.empty() ? L"" : Lower(VersionString(exe, L"FileDescription"));
    std::wstring product = exe.empty() ? L"" : Lower(VersionString(exe, L"ProductName"));
    std::wstring title = Lower(WindowTitle(h));

    const Button* best = nullptr;
    int bestScore = 0;
    for (auto& b : buttons) {
        std::wstring id = Lower(b.id), an = Lower(AppName(b.name)), name = Lower(b.name);
        int s = 0;
        if (!winAumid.empty() && id == winAumid) s = 100;
        else if (!procAumid.empty() && id == procAumid) s = 90;
        else if (!exeName.empty() && EndsWith(id, L"\\" + exeName)) s = 80;
        else if (exeName == L"explorer.exe" && id == L"microsoft.windows.explorer") s = 80;
        else if (!desc.empty() && desc != L"electron" && an == desc) s = 50;
        else if (!product.empty() && product != L"electron" && an == product) s = 50;
        else if (!exeBase.empty() && id == exeBase) s = 50;
        else if (!title.empty() && an.size() > 2 && (title == an || EndsWith(title, L" - " + an) || EndsWith(title, L" — " + an))) s = 40;
        if (!s) continue;
        if (!title.empty() && name.find(title) != std::wstring::npos) s += 10; // "never combine" taskbars
        int bx = (b.rect.left + b.rect.right) / 2, by = (b.rect.top + b.rect.bottom) / 2;
        if (bx >= mi.rcMonitor.left && bx < mi.rcMonitor.right && by >= mi.rcMonitor.top && by < mi.rcMonitor.bottom) s += 5;
        if (s > bestScore) { best = &b; bestScore = s; }
    }
    if (best) {
        if (source) *source = L"taskbar button " + best->id;
        return best->rect;
    }
    TaskbarRefreshAsync(); // maybe a new button: be ready next time
    if (source) *source = L"taskbar centre (fallback)";
    return FallbackTarget(mi);
}
