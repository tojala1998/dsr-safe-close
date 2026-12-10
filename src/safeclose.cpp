// DSR Safe Close: Alt+F4 (and the window's close button) in Dark Souls Remastered saves first, then closes.
//
// How: the game's window procedure is wrapped. A close request is held back, the game is asked to save through the same
// function its own Quit Game uses (called by boot-flow steps 59 and 74), the save files are watched until they have been
// written and stay unchanged for a moment, and then the WM_CLOSE the game itself posts at the end of Quit Game is posted.
// The game then shuts down normally. If the save does not finish in time, it closes anyway.
//
// Finding the game's code: nothing is hard-coded to one build of the exe. The save function is found by searching the
// running game's code for its byte signature (addresses and offsets that differ between builds are wildcards), and the
// PostMessageW import is found through the exe's import table. If either cannot be found, or the signature matches more
// than one place, the DLL does nothing and Alt+F4 behaves as it always did. It was written and tested on the Steam build
// 1.03.1 (October 2022, SHA-1 9150CC63C617332ED3C2C66E7566ED67E3292DA0), where the save function is at exe+0x2C9F70.
//
// Loading: this DLL is a pass-through for the system's iphlpapi.dll (the game imports it), so it is loaded without
// touching dinput8.dll, which FPS Unlock, Seamless Co-op and others use. The same file can also be dropped, under any
// other name, into a DLL loader's folder; it then simply runs.
//
// In any process other than DarkSoulsRemastered.exe it does nothing.
//
// MIT licensed.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")

extern "C" void* g_real_ptrs[];
#include "ordinals.inc"

namespace {

// ---- the game ------------------------------------------------------------------------------------------------------
// bool f(char, char, char): the save request that boot-flow steps 59 and 74 (the title menu's Quit Game) call.
// "??" is a wildcard: rip-relative addresses, call and jump targets, and structure offsets, which change between builds.
constexpr const char* kSaveSignature =
    "48 8B C4 57 48 81 EC A0 00 00 00 48 C7 44 24 20 FE FF FF FF 48 89 58 08 48 89 68 10 48 89 70 18 "
    "41 0F B6 F0 0F B6 DA 0F B6 E9 48 8B 05 ?? ?? ?? ?? 44 8B 88 ?? ?? ?? ?? 45 85 C9 0F 88 ?? ?? ?? ?? "
    "41 83 F9 0A 0F 83 ?? ?? ?? ?? 83 B8 ?? ?? ?? ?? 00 0F 85 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 C0 0F 84 ?? ?? ?? ??";
constexpr uint32_t kTestedSaveRva = 0x2C9F70;  // where that function is in the tested build (for the log only)

// ---- timing -----------------------------------------------------------------------------------------------------
constexpr UINT_PTR kTimerId = 0xD5A1;
constexpr DWORD kTickMs = 50;
constexpr DWORD kStartRetryMs = 5000;  // how long to keep asking while the game declines to start a save
constexpr DWORD kSaveWaitMs = 12000;   // never wait longer than this for the save to finish
constexpr DWORD kQuietMs = 400;        // the save files must stay unchanged this long

using SaveRequestFn = bool (*)(char, char, char);
using PostMessageWFn = BOOL(WINAPI*)(HWND, UINT, WPARAM, LPARAM);

HMODULE g_self = nullptr;
WNDPROC g_orig = nullptr;
bool g_unicode = true;
SaveRequestFn g_save_fn = nullptr;
PostMessageWFn g_real_post = nullptr;
std::atomic<int> g_allow{0};       // 1 = the next close request is ours: let it through
std::atomic<int> g_game_close{0};  // 1 = the game itself posted a WM_CLOSE (its own Quit Game): let it through
int g_state = 0;                   // 0 idle, 1 asking for a save, 2 waiting for it to finish (window thread only)
DWORD g_t0 = 0;
DWORD g_last_change = 0;
bool g_changed = false;
std::wstring g_sig;

// ---- log (DSR-SafeClose.log next to the game, kept small) -----------------------------------------------------------
wchar_t g_log_path[MAX_PATH] = L"";

void log(const char* fmt, ...) {
    if (!g_log_path[0]) return;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, ap);
    va_end(ap);
    SYSTEMTIME st;
    GetLocalTime(&st);
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_log_path, L"ab") != 0 || !f) return;
    fprintf(f, "[%04d-%02d-%02d %02d:%02d:%02d.%03d] %s\r\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
            st.wSecond, st.wMilliseconds, msg);
    fclose(f);
}

uint8_t* image_base() { return reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)); }

// ---- finding the game's code in memory ----------------------------------------------------------------------------------
struct Pattern {
    uint8_t byte[160];
    uint8_t keep[160];  // 1 = must match, 0 = wildcard
    size_t len;
};

bool parse_pattern(const char* s, Pattern& p) {
    p.len = 0;
    while (*s) {
        if (*s == ' ') {
            ++s;
            continue;
        }
        if (p.len >= sizeof(p.byte)) return false;
        if (s[0] == '?' && s[1] == '?') {
            p.byte[p.len] = 0;
            p.keep[p.len++] = 0;
            s += 2;
        } else {
            char* end = nullptr;
            const char two[3] = {s[0], s[1] ? s[1] : '\0', '\0'};
            const unsigned long v = strtoul(two, &end, 16);
            if (end != two + 2) return false;
            p.byte[p.len] = static_cast<uint8_t>(v);
            p.keep[p.len++] = 1;
            s += 2;
        }
    }
    return p.len >= 16;  // anything shorter would not be a signature
}

// Searches [p, p+n) for the pattern. Counts every match in *found and remembers the first one. Pages that turn out to be
// unreadable are skipped rather than crashing the game.
void scan_range(const uint8_t* p, size_t n, const Pattern& pat, const uint8_t** first, int* found) {
    __try {
        if (n < pat.len) return;
        const size_t last = n - pat.len;
        for (size_t i = 0; i <= last; ++i) {
            if (p[i] != pat.byte[0]) continue;
            size_t k = 1;
            while (k < pat.len && (!pat.keep[k] || p[i + k] == pat.byte[k])) ++k;
            if (k == pat.len) {
                if (*found == 0) *first = p + i;
                ++*found;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Searches every executable section of the running exe. Returns how many places match; *where is the first.
int find_code(const Pattern& pat, const uint8_t** where) {
    uint8_t* base = image_base();
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    int found = 0;
    for (unsigned s = 0; s < nt->FileHeader.NumberOfSections; ++s) {
        if (!(sec[s].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const uint8_t* addr = base + sec[s].VirtualAddress;
        const uint8_t* end = addr + sec[s].Misc.VirtualSize;
        while (addr < end) {
            MEMORY_BASIC_INFORMATION mbi{};
            if (!VirtualQuery(addr, &mbi, sizeof(mbi))) break;
            const uint8_t* region_end = static_cast<const uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
            if (region_end > end) region_end = end;
            const bool readable = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
            if (readable) scan_range(addr, static_cast<size_t>(region_end - addr), pat, where, &found);
            addr = region_end;
        }
    }
    return found;
}

// The import-table slot of user32!PostMessageW, found by name. (The game's own Quit Game ends with that call.)
void** find_post_slot_by_name() {
    uint8_t* base = image_base();
    void** slot = nullptr;
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        const IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress) return nullptr;
        for (const auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
            if (_stricmp(reinterpret_cast<const char*>(base + d->Name), "user32.dll") != 0) continue;
            auto* thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + d->FirstThunk);
            const auto* names =
                reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
            for (; names->u1.AddressOfData; ++names, ++thunk) {
                if (names->u1.Ordinal & IMAGE_ORDINAL_FLAG64) continue;
                const auto* ibn = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
                if (strcmp(reinterpret_cast<const char*>(ibn->Name), "PostMessageW") == 0) {
                    slot = reinterpret_cast<void**>(&thunk->u1.Function);
                    return slot;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return slot;
}

// Fallback, if the names are not readable: the one writable, non-code slot that holds PostMessageW's address.
void** find_post_slot_by_value(void* expect) {
    uint8_t* base = image_base();
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    void** hit = nullptr;
    int count = 0;
    __try {
        for (unsigned s = 0; s < nt->FileHeader.NumberOfSections; ++s) {
            if ((sec[s].Characteristics & IMAGE_SCN_MEM_EXECUTE) || !(sec[s].Characteristics & IMAGE_SCN_MEM_WRITE)) continue;
            auto** p = reinterpret_cast<void**>(base + sec[s].VirtualAddress);
            const size_t n = sec[s].Misc.VirtualSize / sizeof(void*);
            for (size_t i = 0; i < n; ++i) {
                if (p[i] == expect) {
                    hit = &p[i];
                    ++count;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
    return count == 1 ? hit : nullptr;
}

// ---- save files ---------------------------------------------------------------------------------------------------
std::wstring save_signature() {
    std::wstring sig;
    PWSTR docs = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs)) || !docs) return sig;
    const std::wstring root = std::wstring(docs) + L"\\NBGI\\DARK SOULS REMASTERED";
    CoTaskMemFree(docs);
    WIN32_FIND_DATAW dir{};
    HANDLE hd = FindFirstFileW((root + L"\\*").c_str(), &dir);
    if (hd == INVALID_HANDLE_VALUE) return sig;
    do {
        if (!(dir.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || dir.cFileName[0] == L'.') continue;
        const std::wstring sub = root + L"\\" + dir.cFileName;
        WIN32_FIND_DATAW f{};
        HANDLE hf = FindFirstFileW((sub + L"\\DRAKS*").c_str(), &f);
        if (hf == INVALID_HANDLE_VALUE) continue;
        do {
            const std::wstring name = f.cFileName;
            const size_t n = name.size();
            const bool ext = n > 4 && (_wcsicmp(name.c_str() + n - 4, L".sl2") == 0 ||
                                        _wcsicmp(name.c_str() + n - 4, L".co2") == 0);
            if (!ext || (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            sig += sub + L"\\" + name + L"|" + std::to_wstring(f.ftLastWriteTime.dwHighDateTime) + L"." +
                   std::to_wstring(f.ftLastWriteTime.dwLowDateTime) + L"|" + std::to_wstring(f.nFileSizeLow) + L";";
        } while (FindNextFileW(hf, &f));
        FindClose(hf);
    } while (FindNextFileW(hd, &dir));
    FindClose(hd);
    return sig;
}

bool request_save() {
    bool ok = false;
    __try {
        ok = g_save_fn(0, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log("the save request faulted (0x%08lX)", GetExceptionCode());
    }
    return ok;
}

// ---- the close sequence (all on the window's thread: the window procedure and its timer) ---------------------------
void finish(HWND hwnd, const char* why) {
    KillTimer(hwnd, kTimerId);
    g_state = 0;
    log("%s; closing the game (%lu ms after the request)", why, GetTickCount() - g_t0);
    g_allow.store(1);
    g_real_post(hwnd, WM_CLOSE, 0, 0);  // the same message the game posts at the end of its own Quit Game
}

void begin(HWND hwnd) {
    if (g_state != 0) return;  // already saving; a second Alt+F4 changes nothing
    g_t0 = GetTickCount();
    g_sig = save_signature();
    g_changed = false;
    g_last_change = g_t0;
    const bool ok = request_save();
    log("close requested; save request %s", ok ? "accepted" : "declined");
    g_state = ok ? 2 : 1;
    SetTimer(hwnd, kTimerId, kTickMs, nullptr);
}

void tick(HWND hwnd) {
    const DWORD now = GetTickCount();
    if (g_state == 1) {
        if (request_save()) {
            log("the save request was accepted %lu ms after the close request", now - g_t0);
            g_sig = save_signature();
            g_state = 2;
        } else if (now - g_t0 >= kStartRetryMs) {
            finish(hwnd, "the game would not start a save");
        }
        return;
    }
    if (g_state != 2) return;
    const std::wstring sig = save_signature();
    if (sig != g_sig) {
        g_sig = sig;
        g_changed = true;
        g_last_change = now;
    }
    if (g_changed && now - g_last_change >= kQuietMs) {
        log("the save files were written %lu ms after the request and have settled", g_last_change - g_t0);
        finish(hwnd, "save verified");
    } else if (now - g_t0 >= kSaveWaitMs) {
        log("the save did not finish in time (files changed: %d)", g_changed ? 1 : 0);
        finish(hwnd, "timed out waiting for the save");
    }
}

LRESULT call_orig(HWND h, UINT m, WPARAM w, LPARAM l) {
    return g_unicode ? CallWindowProcW(g_orig, h, m, w, l) : CallWindowProcA(g_orig, h, m, w, l);
}

LRESULT CALLBACK sub_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_TIMER && w == kTimerId) {
        tick(h);
        return 0;
    }
    const bool close_request = m == WM_CLOSE || (m == WM_SYSCOMMAND && (w & 0xFFF0) == SC_CLOSE);
    if (close_request) {
        if (g_allow.load() != 0) {  // ours, after the save
            if (m == WM_CLOSE) g_allow.store(0);
            return call_orig(h, m, w, l);
        }
        if (g_game_close.load() != 0) {  // the game's own Quit Game: it has saved by itself
            if (m == WM_CLOSE) g_game_close.store(0);
            return call_orig(h, m, w, l);
        }
        begin(h);
        return 0;
    }
    return call_orig(h, m, w, l);
}

// The game's own Quit Game ends with PostMessageW(window, WM_CLOSE): note it, so that close is not held back.
BOOL WINAPI hook_post_message(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_CLOSE) g_game_close.store(1);
    return g_real_post(h, m, w, l);
}

bool hook_post_slot() {
    void* expect = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "PostMessageW"));
    if (!expect) return false;
    void** slot = find_post_slot_by_name();
    if (!slot || *slot != expect) slot = find_post_slot_by_value(expect);
    if (!slot || *slot != expect) return false;
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    g_real_post = reinterpret_cast<PostMessageWFn>(*slot);
    *slot = reinterpret_cast<void*>(hook_post_message);
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), old, &ignored);
    return true;
}

struct Find {
    DWORD pid;
    HWND hwnd;
};

BOOL CALLBACK find_window(HWND h, LPARAM lp) {
    auto* f = reinterpret_cast<Find*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != f->pid || !IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    wchar_t title[128] = {};
    GetWindowTextW(h, title, 128);
    if (wcsstr(title, L"DARK SOULS") == nullptr) return TRUE;
    f->hwnd = h;
    return FALSE;
}

DWORD WINAPI worker(LPVOID) {
    wchar_t exe[MAX_PATH] = L"";
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const wchar_t* slash = wcsrchr(exe, L'\\');
    // The log lives next to the game's exe.
    wcscpy_s(g_log_path, exe);
    wchar_t* cut = wcsrchr(g_log_path, L'\\');
    if (cut) wcscpy_s(cut + 1, MAX_PATH - (cut + 1 - g_log_path), L"DSR-SafeClose.log");
    if (!slash || _wcsicmp(slash + 1, L"DarkSoulsRemastered.exe") != 0) return 0;  // some other program: do nothing

    // Wait for the game window first: by then the game has started up and its code is in its final form in memory.
    Find f{GetCurrentProcessId(), nullptr};
    for (int i = 0; i < 480 && !f.hwnd; ++i) {  // up to 2 minutes for the window to appear
        EnumWindows(find_window, reinterpret_cast<LPARAM>(&f));
        if (!f.hwnd) Sleep(250);
    }
    if (!f.hwnd) {
        log("did not find the game window; Alt+F4 stays as it was");
        return 0;
    }

    Pattern sig{};
    if (!parse_pattern(kSaveSignature, sig)) return 0;  // cannot happen: the signature is a constant
    const uint8_t* save_at = nullptr;
    const int matches = find_code(sig, &save_at);
    if (matches != 1) {
        log("could not find the game's save function (%d matches for its signature; this may be a build it was not made "
            "for); doing nothing, Alt+F4 stays as it was",
            matches);
        return 0;
    }
    const uint32_t rva = static_cast<uint32_t>(save_at - image_base());
    log("found the game's save function at exe+0x%X (%s)", rva,
        rva == kTestedSaveRva ? "where the tested build has it" : "not where the tested build has it");
    g_save_fn = reinterpret_cast<SaveRequestFn>(const_cast<uint8_t*>(save_at));

    if (!hook_post_slot()) {
        log("could not watch the game's own close message; doing nothing");
        return 0;
    }
    g_unicode = IsWindowUnicode(f.hwnd) != FALSE;
    SetLastError(0);
    const LONG_PTR prev = g_unicode ? SetWindowLongPtrW(f.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(sub_proc))
                                    : SetWindowLongPtrA(f.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(sub_proc));
    if (!prev) {
        log("could not take over the window procedure (Win32=%lu)", GetLastError());
        return 0;
    }
    g_orig = reinterpret_cast<WNDPROC>(prev);
    log("watching the game window; Alt+F4 will save before closing");
    return 0;
}

// ---- the iphlpapi pass-through ----------------------------------------------------------------------------------------
bool is_named_iphlpapi() {
    wchar_t path[MAX_PATH] = L"";
    GetModuleFileNameW(g_self, path, MAX_PATH);
    const wchar_t* slash = wcsrchr(path, L'\\');
    return slash && _wcsicmp(slash + 1, L"iphlpapi.dll") == 0;
}

uint64_t missing_export() { return 0; }

void load_real_iphlpapi() {
    wchar_t sys[MAX_PATH] = L"";
    GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring path = std::wstring(sys) + L"\\iphlpapi.dll";
    HMODULE real = LoadLibraryW(path.c_str());
    if (!real) return;
    for (size_t i = 0; i < sizeof(kOrdinals) / sizeof(kOrdinals[0]); ++i) {
        void* fn = reinterpret_cast<void*>(GetProcAddress(real, MAKEINTRESOURCEA(kOrdinals[i])));
        g_real_ptrs[i] = fn ? fn : reinterpret_cast<void*>(&missing_export);  // an export this Windows does not have
    }
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = inst;
        DisableThreadLibraryCalls(inst);
        if (is_named_iphlpapi()) load_real_iphlpapi();
        HANDLE h = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);  // no real work under the loader lock
        if (h) CloseHandle(h);
    }
    return TRUE;
}
