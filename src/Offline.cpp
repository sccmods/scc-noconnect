// Local implementation of the Orbit callbacks used by Conviction. No client IPC.
// Requests complete from Update(), after the game has registered its listeners.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <deque>
#include <memory>
#include <string>
#include <vector>
#include "scc.h"
#include "Offline.h"

namespace offline {
namespace {
constexpr DWORD kProduct = 2, kHeader = 552, kLimit = 64 * 1024 * 1024;
std::wstring g_dir;
char g_user[25] = "Player";
wchar_t g_wuser[25] = L"Player";
// Owner prefix of this profile's save names on disk. It stays stable when the
// login name changes; the login name is shown in its place (DeliverList/SetName).
std::wstring g_prefix = L"local";
constexpr wchar_t kProfile[] = L"@profile.sav";
LONG g_request = 0;
LONG g_session = 0;
SRWLOCK g_lock = SRWLOCK_INIT;
struct Event { int kind; void* listener; DWORD id, result; void* object; void* session; };
std::deque<Event> g_events;
struct Info { wchar_t name[256] = {}; DWORD product = kProduct, id = 0, size = 0; };
struct List { std::vector<std::unique_ptr<Info>> info; std::vector<Info*> slots; };
std::vector<std::unique_ptr<List>> g_lists;
struct Reader { std::vector<BYTE> bytes; void* session; };
struct Writer { DWORD id; wchar_t name[256] = {}; std::vector<BYTE> bytes; bool failed = false; void* session; };

std::wstring Path(DWORD id) {
    wchar_t file[32]; swprintf_s(file, L"%u.save", id);
    return g_dir + L"\\" + file;
}

bool ReadFileBytes(const std::wstring& path, std::vector<BYTE>& bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart >= kHeader && size.QuadPart <= kLimit;
    DWORD got = 0;
    if (ok) {
        bytes.resize(static_cast<size_t>(size.QuadPart));
        ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr) && got == bytes.size();
        // The installed Ubisoft save container: size of metadata excluding this
        // DWORD, 36 reserved bytes, then 256 UTF-16 name characters, then payload.
        DWORD header = 0; memcpy(&header, bytes.data(), sizeof(header));
        ok = ok && header == kHeader - 4;
    }
    CloseHandle(file);
    if (!ok) bytes.clear();
    return ok;
}

bool SaveId(const WIN32_FIND_DATAW& item, DWORD& id) {
    if (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
    wchar_t* end;
    const unsigned long value = wcstoul(item.cFileName, &end, 10);
    if (end == item.cFileName || _wcsicmp(end, L".save")) return false;
    id = value;
    return true;
}

// Reads only the metadata of a valid container.
bool ReadName(const std::wstring& path, wchar_t (&name)[256]) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    BYTE head[kHeader];
    DWORD got = 0, header = 0;
    const bool ok = GetFileSizeEx(file, &size) && size.QuadPart >= kHeader && size.QuadPart <= kLimit &&
        ReadFile(file, head, kHeader, &got, nullptr) && got == kHeader;
    CloseHandle(file);
    if (ok) memcpy(&header, head, sizeof(header));
    if (!ok || header != kHeader - 4) return false;
    memcpy(name, head + 40, sizeof(name));
    name[255] = 0;
    return true;
}

// "<prefix>@...", compared case-insensitively like account and file names.
bool HasPrefix(const wchar_t* name, const wchar_t* prefix) {
    const size_t n = wcslen(prefix);
    return n && !_wcsnicmp(name, prefix, n) && name[n] == L'@';
}

// A save of another stable prefix that would appear under the current login name.
// Its id stays visible under an unmatchable name, and its data stays read-only.
bool Foreign(const wchar_t* name) { return HasPrefix(name, g_wuser) && !HasPrefix(name, g_prefix.c_str()); }

bool Reserved(const wchar_t* name) {
    return Foreign(name) || (HasPrefix(name, g_prefix.c_str()) &&
        wcslen(g_wuser) + wcslen(name) - g_prefix.size() >= 256);
}

// Keeps an existing profile's owner prefix. Without saves of the default prefix,
// adopts the only existing login profile in this account directory; when several
// exist, it does not guess. Only reads metadata.
std::wstring ChoosePrefix(const std::wstring& fallback) {
    std::vector<std::wstring> profiles;
    bool owned = false;
    WIN32_FIND_DATAW item;
    HANDLE find = FindFirstFileW((g_dir + L"\\*.save").c_str(), &item);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            DWORD id;
            wchar_t name[256];
            if (!SaveId(item, id) || !ReadName(Path(id), name)) continue;
            owned = owned || HasPrefix(name, fallback.c_str());
            const size_t length = wcslen(name), suffix = wcslen(kProfile);
            if (length <= suffix || _wcsicmp(name + length - suffix, kProfile)) continue;
            std::wstring prefix(name, length - suffix);
            if (!_wcsicmp(prefix.c_str(), fallback.c_str())) {
                FindClose(find);
                scc::Log("save prefix: existing account profile");
                return prefix; // on-disk spelling
            }
            if (std::none_of(profiles.begin(), profiles.end(), [&](const std::wstring& p) { return !_wcsicmp(p.c_str(), prefix.c_str()); }))
                profiles.push_back(std::move(prefix));
        } while (FindNextFileW(find, &item));
        FindClose(find);
    }
    if (!owned && profiles.size() == 1) {
        scc::Log("save prefix: the only existing login profile");
        return profiles[0];
    }
    scc::Log(owned ? "save prefix: account default (existing saves)" : profiles.empty() ?
        "save prefix: account default (no profile)" : "save prefix: account default (several login profiles; none adopted)");
    return fallback;
}

bool Commit(Writer* writer) {
    const auto path = Path(writer->id);
    std::vector<BYTE> bytes(kHeader, 0);
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::vector<BYTE> old;
        if (!ReadFileBytes(path, old)) { scc::Log("refusing to overwrite an unknown save container"); return false; }
        wchar_t owner[256];
        memcpy(owner, old.data() + 40, sizeof(owner));
        owner[255] = 0;
        if (Reserved(owner)) { scc::Log("refusing to overwrite a reserved save"); return false; }
        std::copy_n(old.begin(), kHeader, bytes.begin());
        auto backup = path + L".noconnect-original";
        if (!CopyFileW(path.c_str(), backup.c_str(), TRUE) && GetLastError() != ERROR_FILE_EXISTS) return false;
    }
    DWORD header = kHeader - 4;
    memcpy(bytes.data(), &header, sizeof(header));
    memcpy(bytes.data() + 40, writer->name, sizeof(writer->name));
    bytes.insert(bytes.end(), writer->bytes.begin(), writer->bytes.end());
    wchar_t suffix[64];
    swprintf_s(suffix, L".tmp-%u-%u", GetCurrentProcessId(), static_cast<unsigned>(InterlockedIncrement(&g_request)));
    const auto temp = path + suffix;
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &wrote, nullptr) && wrote == bytes.size();
    ok = ok && FlushFileBuffers(file);
    CloseHandle(file);
    if (ok) ok = MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(temp.c_str());
    scc::Log("save %u: commit %s (%u payload bytes)", writer->id, ok ? "ok" : "failed", static_cast<unsigned>(writer->bytes.size()));
    return ok;
}

void Post(void* session, int kind, void* listener, DWORD id, DWORD result = 0, void* object = nullptr) {
    if (!listener) return;
    AcquireSRWLockExclusive(&g_lock);
    g_events.push_back({kind, listener, id, result, object, session});
    ReleaseSRWLockExclusive(&g_lock);
}

template<class... Args> void Notify(void* listener, Args... args) {
    auto fn = *reinterpret_cast<void***>(listener);
    reinterpret_cast<void(__thiscall*)(void*, Args...)>(fn[0])(listener, args...);
}

void __cdecl GetLogin(void* session, DWORD id, void* listener) { Post(session, 1, listener, id); }
void __cdecl GetServer(void* session, DWORD id, void* listener, DWORD, DWORD) {
    scc::Log("local Orbit server requested");
    Post(session, 2, listener, id);
}
void __cdecl GetList(void* session, DWORD id, void* listener, DWORD product) { Post(session, 3, listener, id, product); }
void* __cdecl Session() { return new LONG(InterlockedIncrement(&g_session)); }
DWORD __cdecl Request(void*) { return static_cast<DWORD>(InterlockedIncrement(&g_request)); }
bool __cdecl StartLauncher(void*, DWORD, DWORD, const char*, const char*) { return false; }
DWORD __cdecl CheckUpdate(void*) { return 0; }
const wchar_t* __cdecl LocText(void*, const wchar_t* text, const char*) { return text; }
void __cdecl Traffic(void* session, DWORD id, void* listener) { Post(session, 8, listener, id); }

void DeliverList(const Event& e) {
    auto list = std::make_unique<List>();
    WIN32_FIND_DATAW item;
    HANDLE find = FindFirstFileW((g_dir + L"\\*.save").c_str(), &item);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            DWORD id;
            if (!SaveId(item, id) || e.result != kProduct) continue;
            std::vector<BYTE> data;
            if (!ReadFileBytes(Path(id), data)) { scc::Log("save %u: unknown container, excluded", id); continue; }
            auto info = std::make_unique<Info>();
            info->id = id;
            info->size = static_cast<DWORD>(data.size() - kHeader);
            memcpy(info->name, data.data() + 40, sizeof(info->name));
            info->name[255] = 0;
            // The game finds its saves by login name; show this profile's saves under it.
            if (Reserved(info->name)) {
                // Keep every occupied id in the list, so the game cannot allocate
                // it for a new save. '@' cannot start a sanitized login name.
                swprintf_s(info->name, L"@SCC-Reserved-%u", id);
                scc::Log("save %u: reserved id (name cannot be shown under this login)", id);
            } else if (HasPrefix(info->name, g_prefix.c_str())) {
                const auto shown = g_wuser + std::wstring(info->name + g_prefix.size());
                wcscpy_s(info->name, shown.c_str());
            }
            list->slots.push_back(info.get());
            list->info.push_back(std::move(info));
        } while (list->info.size() < 128 && FindNextFileW(find, &item));
        FindClose(find);
    }
    const DWORD count = static_cast<DWORD>(list->slots.size());
    auto slots = list->slots.data();
    AcquireSRWLockExclusive(&g_lock);
    g_lists.push_back(std::move(list));
    ReleaseSRWLockExclusive(&g_lock);
    scc::Log("save list: %u existing saves", count);
    Notify(e.listener, e.id, slots, count);
}

bool __cdecl Update(void* session) {
    // Bound each pump so a listener that resubmits doesn't starve the game loop.
    for (unsigned i = 0; i < 256; ++i) {
        AcquireSRWLockExclusive(&g_lock);
        auto pending = std::find_if(g_events.begin(), g_events.end(), [session](const Event& e) { return e.session == session; });
        if (pending == g_events.end()) { ReleaseSRWLockExclusive(&g_lock); break; }
        Event e = *pending; g_events.erase(pending);
        ReleaseSRWLockExclusive(&g_lock);
        switch (e.kind) {
        case 1:
            // Narrow: login name, shown by the LAN UI and used for <name>@profile.sav.
            // Wide: online sign-in material, which no local path needs.
            Notify(e.listener, e.id, static_cast<const char*>(g_user), static_cast<const wchar_t*>(g_wuser), "");
            scc::Log("local profile callback delivered");
            break;
        case 2:
            Notify(e.listener, e.id, DWORD(1));
            scc::Log("local Orbit server callback delivered");
            break;
        case 3: DeliverList(e); break;
        case 4: case 5: Notify(e.listener, e.id, e.result, e.object); break;
        case 6: case 7: Notify(e.listener, e.id, e.result); break;
        case 8: Notify(e.listener, e.id, DWORD(0), DWORD(0)); break;
        }
    }
    return true;
}

void __cdecl GetReader(void* session, DWORD id, void* listener, DWORD product, DWORD save) {
    auto reader = std::make_unique<Reader>();
    std::vector<BYTE> data;
    if (product != kProduct || !ReadFileBytes(Path(save), data)) { Post(session, 4, listener, id, 1); return; }
    reader->session = session;
    reader->bytes.assign(data.begin() + kHeader, data.end());
    scc::Log("save %u: reader opened (%u payload bytes)", save, static_cast<unsigned>(reader->bytes.size()));
    Post(session, 4, listener, id, 0, reader.release());
}
void __cdecl Read(Reader* reader, DWORD id, void* listener, DWORD offset, void* buffer, DWORD count) {
    DWORD got = 0;
    if (reader && buffer && offset < reader->bytes.size()) {
        got = static_cast<DWORD>(std::min<size_t>(count, reader->bytes.size() - offset));
        memcpy(buffer, reader->bytes.data() + offset, got);
    }
    Post(reader ? reader->session : nullptr, 6, listener, id, got);
}
void __cdecl ReaderClose(Reader* reader) { delete reader; }
void __cdecl GetWriter(void* session, DWORD id, void* listener, DWORD product, DWORD save, bool) {
    wchar_t existing[256];
    if (product != kProduct || (ReadName(Path(save), existing) && Reserved(existing))) {
        Post(session, 5, listener, id, 1); return;
    }
    auto writer = new Writer(); writer->id = save; writer->session = session;
    Post(session, 5, listener, id, 0, writer);
}
bool __cdecl SetName(Writer* writer, const wchar_t* name) {
    if (!writer || !name) return false;
    // Login-named saves are stored under the stable prefix, so renames never orphan them.
    std::wstring stored = name;
    if (HasPrefix(name, g_wuser)) stored = g_prefix + (name + wcslen(g_wuser));
    if (stored.size() >= _countof(writer->name)) {
        writer->failed = true; // a committed close keeps the existing file
        scc::Log("refusing a save name longer than the container field");
        return false;
    }
    memset(writer->name, 0, sizeof(writer->name));
    wcscpy_s(writer->name, stored.c_str());
    return true;
}
void __cdecl Write(Writer* writer, DWORD id, void* listener, const void* buffer, DWORD count) {
    DWORD wrote = 0;
    if (writer && buffer && count <= kLimit - kHeader && writer->bytes.size() <= kLimit - kHeader - count) {
        auto bytes = static_cast<const BYTE*>(buffer);
        writer->bytes.insert(writer->bytes.end(), bytes, bytes + count); wrote = count;
    } else if (writer) writer->failed = true;
    Post(writer ? writer->session : nullptr, 7, listener, id, wrote);
}
void __cdecl WriterClose(Writer* writer, bool commit) {
    if (!writer) return;
    if (commit && !writer->failed && !Commit(writer)) scc::Log("ERROR: save commit failed; original retained");
    delete writer;
}
void __cdecl Remove(void* session, DWORD id, void* listener, DWORD product, DWORD save) {
    std::vector<BYTE> data;
    const auto path = Path(save);
    DWORD status = 1;
    wchar_t existing[256];
    if (product == kProduct && ReadFileBytes(path, data) && ReadName(path, existing) && !Reserved(existing)) {
        wchar_t suffix[64]; swprintf_s(suffix, L".deleted-%u-%u", GetCurrentProcessId(), static_cast<unsigned>(InterlockedIncrement(&g_request)));
        status = MoveFileW(path.c_str(), (path + suffix).c_str()) ? 0 : 1;
    }
    Post(session, 6, listener, id, status);
}
Info* GetInfo(Info** slot) { return slot ? *slot : nullptr; }
const wchar_t* __cdecl InfoName(Info** slot) { auto p = GetInfo(slot); return p ? p->name : L""; }
DWORD __cdecl InfoProduct(Info** slot) { auto p = GetInfo(slot); return p ? p->product : 0; }
DWORD __cdecl InfoId(Info** slot) { auto p = GetInfo(slot); return p ? p->id : 0; }
DWORD __cdecl InfoSize(Info** slot) { auto p = GetInfo(slot); return p ? p->size : 0; }
} // namespace

bool Initialize(const wchar_t* directory, const char* username) {
    if (!directory || !*directory) return false;
    const DWORD attributes = GetFileAttributesW(directory);
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    g_dir = directory;
    while (!g_dir.empty() && (g_dir.back() == L'\\' || g_dir.back() == L'/')) g_dir.pop_back();
    size_t n = 0;
    for (const char* p = username ? username : "Player"; *p && n < 24; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if ((c < 128 && isalnum(c)) || c == '_' || c == '-' || (c == ' ' && n && g_user[n - 1] != ' ')) g_user[n++] = c;
    }
    while (n && g_user[n - 1] == ' ') --n;
    g_user[n] = 0;
    if (!n) strcpy_s(g_user, "Player");
    MultiByteToWideChar(CP_UTF8, 0, g_user, -1, g_wuser, 25);
    // The save prefix follows the existing save account, never the editable login name.
    const auto parent = g_dir.substr(0, g_dir.find_last_of(L"\\/"));
    const auto account = parent.substr(parent.find_last_of(L"\\/") + 1);
    g_prefix = ChoosePrefix(account.size() == 36 ? account : L"local");
    scc::Log("local profile/save adapter ready");
    return true;
}

FARPROC Resolve(const char* name) {
    if (!name || reinterpret_cast<uintptr_t>(name) <= 0xFFFF) return nullptr;
    struct Entry { const char* name; FARPROC fn; };
#define API(n, f) {"MgOrbitdll" n, reinterpret_cast<FARPROC>(f)}
    static const Entry entries[] = {
        API("GetSession", Session), API("GetFakeSession", Session), API("Update", Update),
        API("GetRequestUniqueId", Request), API("StartLauncher", StartLauncher), API("CheckUpdate", CheckUpdate),
        API("GetLoginDetails", GetLogin), API("GetOrbitServer", GetServer), API("GetNetworkTraffic", Traffic),
        API("GetLocText", LocText), API("GetSavegameList", GetList), API("GetSavegameReader", GetReader),
        API("GetSavegameWriter", GetWriter), API("RemoveSavegame", Remove), API("SaveGameReaderRead", Read),
        API("SaveGameReaderClose", ReaderClose), API("SaveGameWriterSetName", SetName),
        API("SaveGameWriterWrite", Write), API("SaveGameWriterClose", WriterClose),
        API("SaveGameInfoGetName", InfoName), API("SaveGameInfoGetProductId", InfoProduct),
        API("SaveGameInfoGetSavegameId", InfoId), API("SaveGameInfoGetSize", InfoSize),
    };
#undef API
    for (const auto& e : entries) if (!strcmp(name, e.name)) return e.fn;
    scc::Log("unimplemented Orbit export: %s", name);
    return nullptr;
}
} // namespace offline
