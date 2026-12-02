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
char g_user[25] = "Player", g_identity[128] = "local";
wchar_t g_wuser[25] = L"Player";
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

bool Commit(Writer* writer) {
    const auto path = Path(writer->id);
    std::vector<BYTE> bytes(kHeader, 0);
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::vector<BYTE> old;
        if (!ReadFileBytes(path, old)) { scc::Log("refusing to overwrite an unknown save container"); return false; }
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
            if (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            wchar_t* end;
            unsigned long id = wcstoul(item.cFileName, &end, 10);
            if (end == item.cFileName || _wcsicmp(end, L".save") || e.result != kProduct) continue;
            std::vector<BYTE> data;
            if (!ReadFileBytes(Path(id), data)) { scc::Log("save %lu: unknown container, excluded", id); continue; }
            auto info = std::make_unique<Info>();
            info->id = id;
            info->size = static_cast<DWORD>(data.size() - kHeader);
            memcpy(info->name, data.data() + 40, sizeof(info->name));
            info->name[255] = 0;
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
            Notify(e.listener, e.id, static_cast<const char*>(g_identity), static_cast<const wchar_t*>(g_wuser), "");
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
    if (product != kProduct) { Post(session, 5, listener, id, 1); return; }
    auto writer = new Writer(); writer->id = save; writer->session = session;
    Post(session, 5, listener, id, 0, writer);
}
bool __cdecl SetName(Writer* writer, const wchar_t* name) {
    if (!writer || !name) return false;
    wcsncpy_s(writer->name, name, _TRUNCATE); return true;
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
    if (product == kProduct && ReadFileBytes(path, data)) {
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
    // Identity follows the existing save account, never the editable display name.
    const auto parent = g_dir.substr(0, g_dir.find_last_of(L"\\/"));
    const auto account = parent.substr(parent.find_last_of(L"\\/") + 1);
    strcpy_s(g_identity, "local");
    if (account.size() == 36) WideCharToMultiByte(CP_UTF8, 0, account.c_str(), -1, g_identity, 128, nullptr, nullptr);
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
