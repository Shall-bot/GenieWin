// Pictures of minimized windows, kept QOI-compressed for the restore genie.
#include "genie.h"
#include <map>

namespace {
struct Entry {
    std::vector<uint8_t> qoi;
    int w = 0, h = 0;
    RECT bounds{};
    bool exact = false;
    ULONGLONG taken = 0;
};
SRWLOCK g_lock = SRWLOCK_INIT;
std::map<HWND, Entry> g_entries;
constexpr size_t kMaxEntries = 24;
constexpr size_t kMaxBytes = 48u * 1024 * 1024;

struct Work { HWND h; Picture pic; };

void Evict() {
    // oldest first, until within limits
    for (;;) {
        size_t bytes = 0;
        for (auto& kv : g_entries) bytes += kv.second.qoi.size();
        if (g_entries.size() <= kMaxEntries && bytes <= kMaxBytes) return;
        auto oldest = g_entries.begin();
        for (auto it = g_entries.begin(); it != g_entries.end(); ++it)
            if (it->second.taken < oldest->second.taken) oldest = it;
        g_entries.erase(oldest);
    }
}

VOID CALLBACK EncodeWork(PTP_CALLBACK_INSTANCE, PVOID ctx) {
    Work* w = (Work*)ctx;
    Entry e;
    e.qoi = QoiEncode(w->pic.px.data(), w->pic.w, w->pic.h);
    e.w = w->pic.w; e.h = w->pic.h; e.bounds = w->pic.bounds; e.exact = w->pic.exact; e.taken = w->pic.taken;
    AcquireSRWLockExclusive(&g_lock);
    g_entries[w->h] = std::move(e);
    Evict();
    ReleaseSRWLockExclusive(&g_lock);
    delete w;
}
} // namespace

void CacheStore(HWND h, const Picture& p) {
    Work* w = new Work{h, p}; // copy: the caller keeps animating its own picture
    // below-normal background work, so a weak CPU keeps the animation smooth
    if (!TrySubmitThreadpoolCallback(EncodeWork, w, nullptr)) { EncodeWork(nullptr, w); }
}

bool CacheGet(HWND h, Picture& out) {
    Entry copy;
    AcquireSRWLockShared(&g_lock);
    auto it = g_entries.find(h);
    bool found = it != g_entries.end();
    if (found) copy = it->second;
    ReleaseSRWLockShared(&g_lock);
    if (!found) return false;
    if (!QoiDecode(copy.qoi, copy.w, copy.h, out.px)) return false;
    out.w = copy.w; out.h = copy.h; out.bounds = copy.bounds; out.exact = copy.exact; out.taken = copy.taken;
    return true;
}

void CacheForget(HWND h) {
    AcquireSRWLockExclusive(&g_lock);
    g_entries.erase(h);
    ReleaseSRWLockExclusive(&g_lock);
}

void CachePurge() {
    AcquireSRWLockExclusive(&g_lock);
    for (auto it = g_entries.begin(); it != g_entries.end();)
        it = IsWindow(it->first) ? std::next(it) : g_entries.erase(it);
    ReleaseSRWLockExclusive(&g_lock);
}

size_t CacheBytes() {
    size_t bytes = 0;
    AcquireSRWLockShared(&g_lock);
    for (auto& kv : g_entries) bytes += kv.second.qoi.size();
    ReleaseSRWLockShared(&g_lock);
    return bytes;
}
