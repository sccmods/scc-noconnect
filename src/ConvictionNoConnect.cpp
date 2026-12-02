// Skip the Ubisoft Connect bootstrap in the 2015 executable, before WinMain runs.
// No file on disk is patched. Unknown builds and changed code are left alone.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "scc.h"
#include "Offline.h"
#include "Connection.h"

namespace {
HMODULE g_self;
decltype(&LoadLibraryA) g_load;
decltype(&GetProcAddress) g_proc;

HMODULE WINAPI LocalLoad(const char* path) {
    const char* base = path ? strrchr(path, '\\') : nullptr;
    base = base ? base + 1 : path;
    if (base && !_stricmp(base, "ubiorbitapi_r2.dll")) {
        HMODULE module = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<const char*>(&LocalLoad), &module);
        return module;
    }
    return g_load(path);
}

FARPROC WINAPI LocalProc(HMODULE module, const char* name) {
    if (module == g_self && reinterpret_cast<uintptr_t>(name) > 0xFFFF && !strncmp(name, "MgOrbitdll", 10)) {
        FARPROC fn = offline::Resolve(name);
        if (!fn) SetLastError(ERROR_PROC_NOT_FOUND);
        return fn;
    }
    return g_proc(module, name);
}

// Standalone launches use the same most-recently-used account save folder as the
// manager. Manager launches pass its explicitly configured save directory instead.
bool FindSaves(wchar_t (&out)[MAX_PATH]) {
    DWORD count = GetEnvironmentVariableW(L"SCC_NOCONNECT_SAVE_DIR", out, MAX_PATH);
    if (count) return count < MAX_PATH;
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Ubisoft\\Launcher", 0, KEY_READ | KEY_WOW64_32KEY, &key) != ERROR_SUCCESS) return false;
    wchar_t install[MAX_PATH]; DWORD bytes = sizeof(install), type = 0;
    LONG result = RegQueryValueExW(key, L"InstallDir", nullptr, &type, reinterpret_cast<BYTE*>(install), &bytes);
    RegCloseKey(key);
    if (result != ERROR_SUCCESS || type != REG_SZ || bytes >= sizeof(install)) return false;
    install[MAX_PATH - 1] = 0;
    wchar_t root[MAX_PATH], pattern[MAX_PATH];
    swprintf_s(root, L"%s\\savegames", install);
    swprintf_s(pattern, L"%s\\*", root);
    WIN32_FIND_DATAW account;
    HANDLE find = FindFirstFileW(pattern, &account);
    if (find == INVALID_HANDLE_VALUE) return false;
    FILETIME newest = {};
    bool found = false;
    do {
        if (!(account.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || wcslen(account.cFileName) != 36) continue;
        wchar_t candidate[MAX_PATH], saves[MAX_PATH];
        swprintf_s(candidate, L"%s\\%s\\2", root, account.cFileName);
        DWORD attributes = GetFileAttributesW(candidate);
        if (!found && attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            wcscpy_s(out, candidate); found = true;
        }
        swprintf_s(saves, L"%s\\*.save", candidate);
        WIN32_FIND_DATAW file;
        HANDLE files = FindFirstFileW(saves, &file);
        if (files == INVALID_HANDLE_VALUE) continue;
        do {
            if (!(file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (!found || CompareFileTime(&file.ftLastWriteTime, &newest) > 0)) {
                newest = file.ftLastWriteTime; wcscpy_s(out, candidate); found = true;
            }
        } while (FindNextFileW(files, &file));
        FindClose(files);
    } while (FindNextFileW(find, &account));
    FindClose(find);
    return found;
}
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(self);
    if (!scc::IsGameProcess()) return TRUE;
    char dir[MAX_PATH];
    GetModuleFileNameA(self, dir, MAX_PATH);
    char* slash = strrchr(dir, '\\');
    if (!slash) return TRUE;
    *slash = 0;
    snprintf(scc::g_ini, MAX_PATH, "%s\\ConvictionNoConnect.ini", dir);
    scc::g_log = scc::OpenLog(dir, "ConvictionNoConnect");
    if (GetPrivateProfileIntA("MAIN", "Enabled", 0, scc::g_ini) != 1) {
        scc::Log("disabled; startup unchanged");
        return TRUE;
    }
    if (scc::GameBuild() != scc::BUILD_UBI2015) {
        scc::Log("unsupported build; startup unchanged");
        return TRUE;
    }
    // Keep startup and storage initialization. Use local asynchronous Orbit
    // callbacks and local connection monitoring instead of the launcher pipe.
    if (!scc::CheckBytes(0x443487, "E8 56 35 FD FF 3B C3 74 07 8B F7 E8 B8 39 FD FF") ||
        !scc::CheckBytes(0x4434A4, "E8 27 39 FD FF 8B F0 F7 DE 1B F6 46 75 05 E8 85 33 FD FF") ||
        !scc::CheckBytes(0x4434C4, "E8 3A 0B FD FF E8 A4 F7 FC FF")) {
        scc::Log("startup bytes differ; nothing patched");
        return TRUE;
    }
    wchar_t saves[MAX_PATH];
    char username[256] = "Player";
    DWORD length = GetEnvironmentVariableA("SCC_PLAYER_NAME", username, sizeof(username));
    if (!length || length >= sizeof(username)) GetPrivateProfileStringA("MAIN", "Username", "Player", username, sizeof(username), scc::g_ini);
    if (!FindSaves(saves) || !offline::Initialize(saves, username)) {
        scc::Log("no existing save directory found; normal startup retained");
        return TRUE;
    }
    g_self = self;
    g_load = reinterpret_cast<decltype(g_load)>(*reinterpret_cast<void**>(0xF29304));
    g_proc = reinterpret_cast<decltype(g_proc)>(*reinterpret_cast<void**>(0xF29308));
    if (!connection::Install()) return TRUE;
    if (!scc::PatchSlot(0xF29304, 0, reinterpret_cast<void*>(&LocalLoad))) {
        connection::Restore();
        scc::Log("could not hook library loader; normal startup retained"); return TRUE;
    }
    if (!scc::PatchSlot(0xF29308, 0, reinterpret_cast<void*>(&LocalProc))) {
        scc::PatchSlot(0xF29304, 0, reinterpret_cast<void*>(g_load));
        connection::Restore();
        scc::Log("could not hook API lookup; normal startup retained"); return TRUE;
    }
    scc::Log("installed: local Orbit profile/save callbacks; no Connect launcher");
    return TRUE;
}
