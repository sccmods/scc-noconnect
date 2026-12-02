// Native ABI and storage checks. No game code or Ubisoft client is loaded.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <assert.h>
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
    assert(login.calls == 1 && login.username == L"SamBad Fisher");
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
    puts("PASS: connection guards (native execution, validation and restore), async callback ABI, launcher skip, usernames, save IO and backup");
}
