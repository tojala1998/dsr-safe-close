// DSR Safe Close: Alt+F4 (and the window's close button) in Dark Souls Remastered saves first, then closes.
//
// How: the game's window procedure is wrapped. A close request is held back, the game is asked to save through the same
// function its own Quit Game uses (exe+0x2C9F70, called by boot-flow steps 59 and 74), the save files are watched until
// they have been written and stay unchanged for a moment, and then the WM_CLOSE the game itself posts at the end of Quit
// Game is posted. The game then shuts down normally. If the save does not finish in time, it closes anyway.
//
// Loading: this DLL is a pass-through for the system's iphlpapi.dll (the game imports it), so it is loaded without
// touching dinput8.dll, which FPS Unlock, Seamless Co-op and others use. The same file can also be dropped, under any
// other name, into a DLL loader's folder; it then simply runs.
//
// Only the final Steam build (SHA-1 9150CC63C617332ED3C2C66E7566ED67E3292DA0) is supported; on any other build, and in
// any process other than DarkSoulsRemastered.exe, it does nothing.
//
// MIT licensed.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")

extern "C" void* g_real_ptrs[];
#include "ordinals.inc"

namespace {

// ---- the game (final Steam build) ------------------------------------------------------------------------------
constexpr uint64_t kExeSize = 50286344;
constexpr const char* kExeSha1 = "9150CC63C617332ED3C2C66E7566ED67E3292DA0";
constexpr uint32_t kSaveRequestFn = 0x2C9F70;     // bool f(char, char, char); boot-flow steps 59 and 74 call it
constexpr uint32_t kPostMessageSlot = 0x2017B74;  // IAT slot of user32!PostMessageW (the game's Quit Game closes with it)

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

// ---- is this the supported game ---------------------------------------------------------------------------------
bool exe_is_supported(const wchar_t* path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    bool ok = false;
    if (static_cast<uint64_t>(size.QuadPart) == kExeSize) {
        BCRYPT_ALG_HANDLE alg = nullptr;
        BCRYPT_HASH_HANDLE hash = nullptr;
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, nullptr, 0) == 0 &&
            BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            std::string buf(1 << 20, '\0');
            DWORD got = 0;
            bool read_ok = true;
            while (ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr) && got > 0) {
                if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(buf.data()), got, 0) != 0) {
                    read_ok = false;
                    break;
                }
            }
            UCHAR digest[20] = {};
            if (read_ok && BCryptFinishHash(hash, digest, 20, 0) == 0) {
                char hex[41];
                for (int i = 0; i < 20; ++i) sprintf_s(hex + i * 2, 3, "%02X", digest[i]);
                ok = _stricmp(hex, kExeSha1) == 0;
            }
        }
        if (hash) BCryptDestroyHash(hash);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    }
    CloseHandle(h);
    return ok;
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
        ok = reinterpret_cast<SaveRequestFn>(image_base() + kSaveRequestFn)(0, 0, 0);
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
    auto** slot = reinterpret_cast<void**>(image_base() + kPostMessageSlot);
    void* expect = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "PostMessageW"));
    if (!expect || *slot != expect) return false;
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

    if (!exe_is_supported(exe)) {
        log("this is not the supported build of the game (the final Steam version); doing nothing");
        return 0;
    }
    if (!hook_post_slot()) {
        log("could not watch the game's own close message; doing nothing");
        return 0;
    }
    Find f{GetCurrentProcessId(), nullptr};
    for (int i = 0; i < 480 && !f.hwnd; ++i) {  // up to 2 minutes for the window to appear
        EnumWindows(find_window, reinterpret_cast<LPARAM>(&f));
        if (!f.hwnd) Sleep(250);
    }
    if (!f.hwnd) {
        log("did not find the game window; Alt+F4 stays as it was");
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
