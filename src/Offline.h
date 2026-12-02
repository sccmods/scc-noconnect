#pragma once
#include <windows.h>

namespace offline {
bool Initialize(const wchar_t* directory, const char* username);
FARPROC Resolve(const char* name);
}
