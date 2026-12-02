#pragma once
#include <windows.h>
#include <stddef.h>

namespace connection {
// Each site is the argument-free IsClosed call in OrbitInterface. Validate all
// surrounding instructions before changing any site; a failed write rolls back.
bool PatchSites(const DWORD* sites, size_t count);
void RestoreSites(const DWORD* sites, size_t count);
void MarkLocalConnected(DWORD& flags);
bool Install();
void Restore();
}
