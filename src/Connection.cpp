#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "scc.h"
#include "Connection.h"

namespace connection {
namespace {
// Ubisoft 2015 OrbitInterface: connection lookup, frame polling and save-operation
// guards. Only these consumers use the local adapter. No global pipe/network
// vtable, LAN check, dialog handler or executable on disk is changed.
constexpr DWORD kSites[] = {
    0x40A88B, 0x40A8CF, 0x40A94A, 0x40AA6C, 0x40AAE8, 0x40AB64, 0x40AD73,
    0x40AE8C, 0x40AF64, 0x40B000, 0x40B0E1, 0x40B303, 0x40B494, 0x40B6C8,
};
constexpr BYTE kOriginal[] = {0xFF, 0x50, 0x18}; // call [eax+18h], no stack arguments
constexpr BYTE kLocal[] = {0x32, 0xC0, 0x90};    // xor al,al; nop: local store isn't closed
constexpr size_t kCount = sizeof(kSites) / sizeof(kSites[0]);
constexpr DWORD kTick = 0x79AE98;
constexpr BYTE kTickOriginal[] = {0x55, 0x8D, 0xAC, 0x24, 0x44, 0xFB, 0xFF, 0xFF};

// The original Orbit-only tick sends pipe heartbeat/telemetry messages and
// reports connection loss when they remain unanswered. Local saves have no pipe
// peer. Keep pumping their callbacks without running the remote heartbeat queue.
void __fastcall LocalTick(void* manager, void*, float) {
    using Pump = void*(__thiscall*)(void*);
    void* store = reinterpret_cast<Pump>(0x40AA38)(reinterpret_cast<void*>(0x14A3018));
    if (store) MarkLocalConnected(*reinterpret_cast<DWORD*>(static_cast<BYTE*>(manager) + 0x1FC));
}
}

void MarkLocalConnected(DWORD& flags) { flags = (flags | 0x2000u) & ~0x800u; }

void RestoreSites(const DWORD* sites, size_t count) {
    for (size_t i = 0; i < count; ++i) scc::WriteCode(sites[i], kOriginal, sizeof(kOriginal));
}

bool PatchSites(const DWORD* sites, size_t count) {
    if (!sites || !count) return false;
    for (size_t i = 0; i < count; ++i) {
        // lea ecx,[eax+90h]; mov eax,[ecx]; call [eax+18h]; test al,al
        if (!scc::CheckBytes(sites[i] - 8, "8D 88 90 00 00 00 8B 01 FF 50 18 84 C0")) return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!scc::WriteCode(sites[i], kLocal, sizeof(kLocal))) {
            RestoreSites(sites, i);
            return false;
        }
    }
    return true;
}

bool Install() {
    if (!scc::CheckBytes(kTick, "55 8D AC 24 44 FB FF FF 81 EC 9C 06 00 00 A1 1C 93 34 01")) {
        scc::Log("Orbit heartbeat tick differs; normal startup retained"); return false;
    }
    if (!PatchSites(kSites, kCount)) {
        scc::Log("Orbit connection guards differ or cannot be patched; normal startup retained");
        return false;
    }
    BYTE jump[sizeof(kTickOriginal)] = {0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    const DWORD relative = reinterpret_cast<DWORD>(&LocalTick) - (kTick + 5);
    memcpy(jump + 1, &relative, sizeof(relative));
    if (!scc::WriteCode(kTick, jump, sizeof(jump))) {
        RestoreSites(kSites, kCount);
        scc::Log("could not replace Orbit heartbeat tick; normal startup retained"); return false;
    }
    scc::Log("local Orbit connection guards installed: %u sites", static_cast<unsigned>(kCount));
    scc::Log("local Orbit tick installed: callbacks pumped, remote heartbeat queue skipped");
    return true;
}
void Restore() {
    RestoreSites(kSites, kCount);
    scc::WriteCode(kTick, kTickOriginal, sizeof(kTickOriginal));
}
}
