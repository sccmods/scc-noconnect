// Native ABI and storage checks. No game code or Ubisoft client is loaded.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <assert.h>
#include <algorithm>
#include <map>
#include <string>
#include <vector>
#include <stdio.h>
#include "Offline.h"
#include "Connection.h"

int closed_calls = 0;
bool __fastcall Closed(void*, void*) { ++closed_calls; return true; }

bool RunConnectionCheck(void* object, void* code) {
    int healthy;
    __asm {
        mov eax, object
        mov edx, code
        call edx
        movzx eax, al
        mov healthy, eax
    }
    return healthy != 0;
}

void ConnectionChecks() {
    DWORD flags = 0x1805;
    connection::MarkLocalConnected(flags);
    assert(flags == 0x3005); // clear only lost-connection; retain unrelated state
    // Execute the same call/test sequence as OrbitInterface against a pipe that
    // reports closed, then check the enabled and restored machine code paths.
    BYTE instructions[] = {0x8D,0x88,0x90,0,0,0,0x8B,0x01,0xFF,0x50,0x18,0x84,0xC0,0x0F,0x94,0xC0,0xC3};
    BYTE object[0x94] = {};
    void* vtable[8] = {}; vtable[6] = reinterpret_cast<void*>(&Closed);
    *reinterpret_cast<void***>(object + 0x90) = vtable;
    auto code = static_cast<BYTE*>(VirtualAlloc(nullptr, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    assert(code);
    for (int i = 0; i < 3; ++i) memcpy(code + i * 32, instructions, sizeof(instructions));
    DWORD sites[] = {reinterpret_cast<DWORD>(code + 8), reinterpret_cast<DWORD>(code + 40), reinterpret_cast<DWORD>(code + 72)};
    assert(!RunConnectionCheck(object, code));
    // A different virtual method must fail validation before any earlier site changes.
    code[74] = 0x1C;
    assert(!connection::PatchSites(sites, 3));
    assert(!RunConnectionCheck(object, code));
    assert(connection::PatchSites(sites, 2));
    int before = closed_calls;
    assert(RunConnectionCheck(object, code) && RunConnectionCheck(object, code + 32));
    assert(closed_calls == before);
    assert(Closed(nullptr, nullptr)); // underlying pipe/network getter is untouched
    connection::RestoreSites(sites, 2);
    assert(!RunConnectionCheck(object, code));
    assert(VirtualFree(code, 0, MEM_RELEASE));
}

template<class T> T Api(const char* name) { auto p = offline::Resolve(name); assert(p); return reinterpret_cast<T>(p); }
using Pump = bool(__cdecl*)(void*);
struct Open { virtual void Complete(DWORD id, DWORD status, void* object) { request = id; result = status; handle = object; ++calls; } DWORD request = 0, result = 9, calls = 0; void* handle = nullptr; };
struct Done { virtual void Complete(DWORD id, DWORD bytes) { request = id; count = bytes; ++calls; } DWORD request = 0, count = 0, calls = 0; };
struct Login { virtual void Complete(DWORD, const char* id, const wchar_t* name, const char*) { identity = id; username = name; ++calls; } std::string identity; std::wstring username; int calls = 0; };
struct List { virtual void Complete(DWORD, void** info, DWORD count) {
    auto getId = Api<DWORD(__cdecl*)(void*)>("MgOrbitdllSaveGameInfoGetSavegameId");
    auto getSize = Api<DWORD(__cdecl*)(void*)>("MgOrbitdllSaveGameInfoGetSize");
    auto getName = Api<const wchar_t*(__cdecl*)(void*)>("MgOrbitdllSaveGameInfoGetName");
    for (DWORD i = 0; i < count; ++i) { ids.push_back(getId(&info[i])); sizes.push_back(getSize(&info[i])); names.push_back(getName(&info[i])); }
    ++calls;
} std::vector<DWORD> ids, sizes; std::vector<std::wstring> names; int calls = 0; };

std::vector<BYTE> Bytes(const std::wstring& path) {
    FILE* f = nullptr; _wfopen_s(&f, path.c_str(), L"rb"); assert(f);
    fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    std::vector<BYTE> b(n); assert(fread(b.data(), 1, b.size(), f) == b.size()); fclose(f); return b;
}
void Put(const std::wstring& path, const std::vector<BYTE>& b) { FILE* f = nullptr; _wfopen_s(&f, path.c_str(), L"wb"); assert(f); assert(fwrite(b.data(), 1, b.size(), f) == b.size()); fclose(f); }

// Real-format container with a marker in the reserved metadata.
std::vector<BYTE> Container(const std::wstring& name, std::vector<BYTE> payload, BYTE reserved) {
    std::vector<BYTE> b(552, 0); DWORD header = 548;
    memcpy(b.data(), &header, 4); b[20] = reserved;
    assert(name.size() < 256); memcpy(b.data() + 40, name.c_str(), name.size() * 2);
    b.insert(b.end(), payload.begin(), payload.end()); return b;
}
std::wstring StoredName(const std::vector<BYTE>& b) { return std::wstring(reinterpret_cast<const wchar_t*>(b.data() + 40)); }
std::map<std::wstring, std::vector<BYTE>> Snapshot(const std::wstring& dir) {
    std::map<std::wstring, std::vector<BYTE>> files; WIN32_FIND_DATAW item;
    HANDLE find = FindFirstFileW((dir + L"\\*").c_str(), &item); assert(find != INVALID_HANDLE_VALUE);
    do if (!(item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) files[item.cFileName] = Bytes(dir + L"\\" + item.cFileName);
    while (FindNextFileW(find, &item));
    FindClose(find); return files;
}
void Wipe(const std::wstring& dir) {
    for (auto& file : Snapshot(dir)) assert(DeleteFileW((dir + L"\\" + file.first).c_str()));
    assert(RemoveDirectoryW(dir.c_str()));
}
std::wstring MakeAccount(const std::wstring& base, const wchar_t* account) {
    const auto dir = base + L"\\" + account; assert(CreateDirectoryW(dir.c_str(), nullptr));
    assert(CreateDirectoryW((dir + L"\\1").c_str(), nullptr)); return dir + L"\\1";
}

// Metadata is copied out by List::Complete, so nothing refers to Info objects later.
List Listed() {
    List listed; Api<void(__cdecl*)(void*, DWORD, void*, DWORD)>("MgOrbitdllGetSavegameList")(nullptr, 30, &listed, 2);
    Api<Pump>("MgOrbitdllUpdate")(nullptr); assert(listed.calls == 1); return listed;
}
Login LoggedIn() {
    Login login; Api<void(__cdecl*)(void*, DWORD, void*)>("MgOrbitdllGetLoginDetails")(nullptr, 31, &login);
    Api<Pump>("MgOrbitdllUpdate")(nullptr); assert(login.calls == 1); return login;
}
// Opens a writer, names it and commits one payload; returns SetName's result.
bool Save(DWORD save, const wchar_t* name, const std::vector<BYTE>& payload) {
    auto pump = Api<Pump>("MgOrbitdllUpdate");
    Open writer; Api<void(__cdecl*)(void*,DWORD,void*,DWORD,DWORD,bool)>("MgOrbitdllGetSavegameWriter")(nullptr, 32, &writer, 2, save, false);
    pump(nullptr); assert(writer.result == 0 && writer.handle);
    const bool named = Api<bool(__cdecl*)(void*,const wchar_t*)>("MgOrbitdllSaveGameWriterSetName")(writer.handle, name);
    Done written; Api<void(__cdecl*)(void*,DWORD,void*,const void*,DWORD)>("MgOrbitdllSaveGameWriterWrite")(writer.handle, 33, &written, payload.data(), static_cast<DWORD>(payload.size()));
    pump(nullptr); assert(written.count == payload.size());
    Api<void(__cdecl*)(void*,bool)>("MgOrbitdllSaveGameWriterClose")(writer.handle, true);
    return named;
}
std::vector<BYTE> Payload(DWORD save) {
    auto pump = Api<Pump>("MgOrbitdllUpdate");
    Open reader; Api<void(__cdecl*)(void*,DWORD,void*,DWORD,DWORD)>("MgOrbitdllGetSavegameReader")(nullptr, 34, &reader, 2, save);
    pump(nullptr); assert(reader.result == 0 && reader.handle);
    std::vector<BYTE> bytes(4096); Done got;
    Api<void(__cdecl*)(void*,DWORD,void*,DWORD,void*,DWORD)>("MgOrbitdllSaveGameReaderRead")(reader.handle, 35, &got, 0, bytes.data(), 4096);
    pump(nullptr); bytes.resize(got.count);
    Api<void(__cdecl*)(void*)>("MgOrbitdllSaveGameReaderClose")(reader.handle); return bytes;
}

// The narrow login name is the profile name the game shows and looks up as
// <name>@profile.sav; the selected account's saves keep their stable on-disk prefix.
void ProfileChecks(const std::wstring& base) {
    assert(CreateDirectoryW(base.c_str(), nullptr));
    const std::wstring uuid = L"0123abcd-4567-89ef-0123-456789abcdef";
    const auto account = MakeAccount(base, uuid.c_str());
    const std::vector<BYTE> profile = {0x50,0x52,0x4F,0x46,1,2,3}, slot = {9,8,7,6}, other = {0x0E,0x0F};
    Put(account + L"\\1.save", Container(uuid + L"@profile.sav", profile, 0x71));
    Put(account + L"\\2.save", Container(uuid + L"@Dummy text.sav", slot, 0x72));
    Put(account + L"\\3.save", Container(L"Other@profile.sav", other, 0x73));
    const auto disk = Snapshot(account);

    assert(offline::Initialize(account.c_str(), "Sam"));
    auto login = LoggedIn();
    assert(login.identity == "Sam" && login.username == L"Sam");
    auto first = Listed();
    assert((first.ids == std::vector<DWORD>{1, 2, 3}));
    assert((first.names == std::vector<std::wstring>{L"Sam@profile.sav", L"Sam@Dummy text.sav", L"Other@profile.sav"}));
    assert(Snapshot(account) == disk); // initialization and listing never write

    // A new name shows the same saves, byte for byte, without touching disk.
    assert(offline::Initialize(account.c_str(), "Fisher"));
    assert(LoggedIn().identity == "Fisher");
    auto renamed = Listed();
    assert(renamed.ids == first.ids && renamed.sizes == first.sizes);
    assert((renamed.names == std::vector<std::wstring>{L"Fisher@profile.sav", L"Fisher@Dummy text.sav", L"Other@profile.sav"}));
    assert(Payload(1) == profile && Payload(2) == slot && Snapshot(account) == disk);

    // The writer stores the login name as the stable prefix.
    const std::vector<BYTE> progress = {0x50,0x52,0x4F,0x46,4,5,6,7};
    assert(Save(1, L"Fisher@profile.sav", progress));
    auto saved = Bytes(account + L"\\1.save");
    assert(StoredName(saved) == uuid + L"@profile.sav" && saved[20] == 0x71);
    assert(!memcmp(saved.data() + 552, progress.data(), progress.size()));
    assert(Bytes(account + L"\\1.save.noconnect-original") == disk.at(L"1.save"));
    assert(Listed().names[0] == L"Fisher@profile.sav" && Payload(1) == progress);
    assert(Save(4, L"Fisher@New slot.sav", slot) && StoredName(Bytes(account + L"\\4.save")) == uuid + L"@New slot.sav");
    assert(Save(5, L"Other@Slot.sav", slot) && StoredName(Bytes(account + L"\\5.save")) == L"Other@Slot.sav");
    assert(Bytes(account + L"\\3.save") == disk.at(L"3.save"));

    // Names that would not fit after expansion are refused, not truncated.
    std::wstring longName = L"Fisher@" + std::wstring(240, L'x') + L".sav";
    assert(longName.size() < 256);
    auto before = Snapshot(account);
    assert(!Save(1, longName.c_str(), {1}));
    assert(Snapshot(account) == before); // unchanged and no temporary file left

    // The selected profile wins when the login name matches another prefix: that
    // prefix's saves retain reserved ids and can never be overwritten.
    assert(offline::Initialize(account.c_str(), "Other"));
    auto shadowed = Listed();
    assert((shadowed.ids == std::vector<DWORD>{1, 2, 3, 4, 5}));
    assert(shadowed.names[2] == L"@SCC-Reserved-3" && shadowed.names[4] == L"@SCC-Reserved-5");
    assert(shadowed.names[0] == L"Other@profile.sav" && Payload(1) == progress);
    before = Snapshot(account);
    Open protectedWriter;
    Api<void(__cdecl*)(void*,DWORD,void*,DWORD,DWORD,bool)>("MgOrbitdllGetSavegameWriter")(nullptr, 36, &protectedWriter, 2, 3, false);
    Api<Pump>("MgOrbitdllUpdate")(nullptr);
    assert(protectedWriter.result != 0 && !protectedWriter.handle && Snapshot(account) == before);
    Done blockedDelete;
    Api<void(__cdecl*)(void*,DWORD,void*,DWORD,DWORD)>("MgOrbitdllRemoveSavegame")(nullptr, 38, &blockedDelete, 2, 3);
    Api<Pump>("MgOrbitdllUpdate")(nullptr);
    assert(blockedDelete.count != 0 && Snapshot(account) == before);
    DWORD next = 1;
    while (std::find(shadowed.ids.begin(), shadowed.ids.end(), next) != shadowed.ids.end()) ++next;
    assert(next == 6 && Save(next, L"Other@New slot.sav", slot));
    assert(StoredName(Bytes(account + L"\\6.save")) == uuid + L"@New slot.sav");
    assert(Save(1, L"Other@profile.sav", progress) && StoredName(Bytes(account + L"\\1.save")) == uuid + L"@profile.sav");
    assert(Bytes(account + L"\\3.save") == disk.at(L"3.save"));
    Wipe(account); assert(RemoveDirectoryW((base + L"\\" + uuid).c_str()));

    // First use without an account profile adopts the only existing login profile.
    const std::wstring legacyId = L"1111aaaa-2222-bbbb-3333-cccc4444dddd";
    const auto legacy = MakeAccount(base, legacyId.c_str());
    Put(legacy + L"\\1.save", Container(L"IIIIIIlIIlIIIl@profile.sav", profile, 0x74));
    Put(legacy + L"\\2.save", Container(L"IIIIIIlIIlIIIl@Dummy text.sav", slot, 0x75));
    Put(legacy + L"\\2.save.noconnect-original", Container(L"Stale@profile.sav", slot, 0)); // not a save
    const auto legacyDisk = Snapshot(legacy);
    assert(offline::Initialize(legacy.c_str(), "Sam"));
    assert((Listed().names == std::vector<std::wstring>{L"Sam@profile.sav", L"Sam@Dummy text.sav"}));
    assert(Snapshot(legacy) == legacyDisk);
    assert(Save(1, L"Sam@profile.sav", progress) && StoredName(Bytes(legacy + L"\\1.save")) == L"IIIIIIlIIlIIIl@profile.sav");
    Wipe(legacy); assert(RemoveDirectoryW((base + L"\\" + legacyId).c_str()));

    // Several login profiles: none is guessed, and new saves use the account prefix.
    const std::wstring sharedId = L"5555eeee-6666-ffff-7777-000088889999";
    const auto shared = MakeAccount(base, sharedId.c_str());
    Put(shared + L"\\1.save", Container(L"First@profile.sav", profile, 0x76));
    Put(shared + L"\\2.save", Container(L"Second@profile.sav", profile, 0x77));
    const auto sharedDisk = Snapshot(shared);
    assert(offline::Initialize(shared.c_str(), "Sam"));
    assert((Listed().names == std::vector<std::wstring>{L"First@profile.sav", L"Second@profile.sav"}));
    assert(Save(3, L"Sam@profile.sav", profile) && StoredName(Bytes(shared + L"\\3.save")) == sharedId + L"@profile.sav");
    for (auto& file : sharedDisk) assert(Bytes(shared + L"\\" + file.first) == file.second);
    // That profile is now preferred over the others on the next start.
    assert(offline::Initialize(shared.c_str(), "Fisher"));
    assert((Listed().names == std::vector<std::wstring>{L"First@profile.sav", L"Second@profile.sav", L"Fisher@profile.sav"}));
    Wipe(shared); assert(RemoveDirectoryW((base + L"\\" + sharedId).c_str()));

    // The copied test-game mix: a Ubisoft login profile beside saves of an earlier
    // local profile. Outside an account directory "local" is selected; in an account
    // directory the two profiles are ambiguous, so neither is adopted.
    for (const wchar_t* folder : {L"copied-game", L"9999aaaa-8888-bbbb-7777-cccc6666dddd"}) {
        const auto mixed = MakeAccount(base, folder);
        Put(mixed + L"\\1.save", Container(L"IIIIIIlIIlIIIl@profile.sav", profile, 0));
        Put(mixed + L"\\2.save", Container(L"local@profile.sav", profile, 0));
        Put(mixed + L"\\3.save", Container(L"local@Dummy text.sav", slot, 0));
        const auto mixedDisk = Snapshot(mixed);
        assert(offline::Initialize(mixed.c_str(), "Sam"));
        const auto names = Listed().names;
        if (wcslen(folder) == 36) assert((names == std::vector<std::wstring>{L"IIIIIIlIIlIIIl@profile.sav", L"local@profile.sav", L"local@Dummy text.sav"}));
        else assert((names == std::vector<std::wstring>{L"IIIIIIlIIlIIIl@profile.sav", L"Sam@profile.sav", L"Sam@Dummy text.sav"}));
        assert(Snapshot(mixed) == mixedDisk);
        Wipe(mixed); assert(RemoveDirectoryW((base + L"\\" + folder).c_str()));
    }

    // Any save of the account prefix keeps it, even without its profile.
    const std::wstring ownedId = L"aaaa1111-bbbb-2222-cccc-3333dddd4444";
    const auto owned = MakeAccount(base, ownedId.c_str());
    Put(owned + L"\\1.save", Container(L"IIIIIIlIIlIIIl@profile.sav", profile, 0));
    Put(owned + L"\\2.save", Container(ownedId + L"@Dummy text.sav", slot, 0));
    assert(offline::Initialize(owned.c_str(), "Sam"));
    assert((Listed().names == std::vector<std::wstring>{L"IIIIIIlIIlIIIl@profile.sav", L"Sam@Dummy text.sav"}));
    Wipe(owned); assert(RemoveDirectoryW((base + L"\\" + ownedId).c_str()));

    // An unshowable name still reserves its id, and its data remains read-only.
    const auto local = MakeAccount(base, L"not-an-account");
    Put(local + L"\\1.save", Container(L"local@" + std::wstring(240, L'y'), slot, 0));
    Put(local + L"\\2.save", Container(L"local@profile.sav", profile, 0));
    const auto localDisk = Snapshot(local);
    assert(offline::Initialize(local.c_str(), "ABCDEFGHIJKLMNOPQRSTUVWX"));
    auto bounded = Listed();
    assert((bounded.ids == std::vector<DWORD>{1, 2}));
    assert(bounded.names[0] == L"@SCC-Reserved-1" && bounded.names[1] == L"ABCDEFGHIJKLMNOPQRSTUVWX@profile.sav");
    Open tooLong;
    Api<void(__cdecl*)(void*,DWORD,void*,DWORD,DWORD,bool)>("MgOrbitdllGetSavegameWriter")(nullptr, 37, &tooLong, 2, 1, false);
    Api<Pump>("MgOrbitdllUpdate")(nullptr);
    assert(tooLong.result != 0 && !tooLong.handle);
    assert(Snapshot(local) == localDisk);
    Wipe(local); assert(RemoveDirectoryW((base + L"\\not-an-account").c_str()));
}

int wmain() {
    ConnectionChecks();
    wchar_t temp[MAX_PATH], folder[MAX_PATH]; GetTempPathW(MAX_PATH, temp);
    swprintf_s(folder, L"%sSCC-NoConnect-test-%u", temp, GetCurrentProcessId());
    assert(CreateDirectoryW(folder, nullptr));
    assert(offline::Initialize(folder, "  Sam\n[Bad]/\\  Fisher  "));
    const std::wstring root = folder;
    auto pump = Api<Pump>("MgOrbitdllUpdate");
    auto getLogin = Api<void(__cdecl*)(void*, DWORD, void*)>("MgOrbitdllGetLoginDetails");
    Login login; getLogin(nullptr, 1, &login); assert(login.calls == 0); pump(nullptr);
    assert(login.calls == 1 && login.identity == "SamBad Fisher" && login.username == L"SamBad Fisher");
    auto session = Api<void*(__cdecl*)()>("MgOrbitdllGetSession");
    void* other = session(); Login isolated; getLogin(other, 20, &isolated);
    pump(nullptr); assert(isolated.calls == 0); pump(other); assert(isolated.calls == 1);
    // Session handles are opaque allocations with process lifetime in the game.
    delete static_cast<LONG*>(other);
    auto start = Api<bool(__cdecl*)(void*, DWORD, DWORD, const char*, const char*)>("MgOrbitdllStartLauncher");
    assert(!start(nullptr, 2, 1, "en", nullptr));

    // A real-format container, independent of the writer implementation. Reserved
    // header data must survive, and payload starts after the 552-byte metadata.
    std::vector<BYTE> original(552, 0); DWORD header = 548;
    memcpy(original.data(), &header, 4); original[20] = 0x71;
    const wchar_t name[] = L"Original"; memcpy(original.data() + 40, name, sizeof(name));
    const BYTE payload[] = {0xAD,0xBE,0xAD,0x0B,1,2,3,4};
    original.insert(original.end(), payload, payload + sizeof(payload)); Put(root + L"\\1.save", original);
    Put(root + L"\\3.save", {1,2,3}); // unknown format must never be overwritten
    auto list = Api<void(__cdecl*)(void*, DWORD, void*, DWORD)>("MgOrbitdllGetSavegameList");
    List listed; list(nullptr, 2, &listed, 2); assert(listed.calls == 0); pump(nullptr);
    assert(listed.calls == 1 && listed.ids == std::vector<DWORD>{1});
    assert(listed.sizes[0] == sizeof(payload) && listed.names[0] == L"Original");

    auto getReader = Api<void(__cdecl*)(void*,DWORD,void*,DWORD,DWORD)>("MgOrbitdllGetSavegameReader");
    auto read = Api<void(__cdecl*)(void*,DWORD,void*,DWORD,void*,DWORD)>("MgOrbitdllSaveGameReaderRead");
    auto closeReader = Api<void(__cdecl*)(void*)>("MgOrbitdllSaveGameReaderClose");
    Open opened; getReader(nullptr, 3, &opened, 2, 1); assert(opened.calls == 0); pump(nullptr);
    assert(opened.result == 0 && opened.handle);
    BYTE readback[32] = {}; Done rd; read(opened.handle, 4, &rd, 0, readback, 32); assert(rd.calls == 0); pump(nullptr);
    assert(rd.count == sizeof(payload) && !memcmp(readback, payload, sizeof(payload)));
    Done eof; read(opened.handle, 5, &eof, 999, readback, 32); pump(nullptr); assert(eof.count == 0);
    closeReader(opened.handle);

    auto getWriter = Api<void(__cdecl*)(void*,DWORD,void*,DWORD,DWORD,bool)>("MgOrbitdllGetSavegameWriter");
    auto setName = Api<bool(__cdecl*)(void*,const wchar_t*)>("MgOrbitdllSaveGameWriterSetName");
    auto write = Api<void(__cdecl*)(void*,DWORD,void*,const void*,DWORD)>("MgOrbitdllSaveGameWriterWrite");
    auto closeWriter = Api<void(__cdecl*)(void*,bool)>("MgOrbitdllSaveGameWriterClose");
    Open writer; getWriter(nullptr, 6, &writer, 2, 1, false); pump(nullptr); assert(writer.result == 0);
    assert(setName(writer.handle, L"Updated"));
    Done written; write(writer.handle, 7, &written, payload, sizeof(payload)); assert(written.calls == 0); pump(nullptr);
    assert(written.count == sizeof(payload)); closeWriter(writer.handle, true);
    auto saved = Bytes(root + L"\\1.save");
    assert(saved[20] == 0x71 && saved.size() == original.size());
    assert(!memcmp(saved.data() + 552, payload, sizeof(payload)));
    assert(Bytes(root + L"\\1.save.noconnect-original") == original);
    Open again; getWriter(nullptr, 8, &again, 2, 1, false); pump(nullptr); closeWriter(again.handle, false);
    assert(Bytes(root + L"\\1.save") == saved);
    Open bad; getWriter(nullptr, 9, &bad, 2, 3, false); pump(nullptr); closeWriter(bad.handle, true);
    assert(Bytes(root + L"\\3.save") == std::vector<BYTE>({1,2,3}));
    Open rejected; getReader(nullptr, 10, &rejected, 99, 1); pump(nullptr); assert(rejected.result != 0 && !rejected.handle);

    // All disk mutations remain in this one test directory.
    DeleteFileW((root + L"\\1.save").c_str()); DeleteFileW((root + L"\\3.save").c_str());
    DeleteFileW((root + L"\\1.save.noconnect-original").c_str()); assert(RemoveDirectoryW(root.c_str()));
    ProfileChecks(root + L"-profiles");
    assert(RemoveDirectoryW((root + L"-profiles").c_str()));
    puts("PASS: connection guards (native execution, validation and restore), async callback ABI, launcher skip, usernames, save IO and backup, login-name save aliases");
}
