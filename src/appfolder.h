#pragma once

#include <windows.h>

#include <string>

// The one folder where MiTerminal keeps its own files: %LOCALAPPDATA%\MiTerminal
//   cries\ (pokémon cries extracted from the .exe), colados\ (pasted images), sessoes.txt (saved sessions).
inline std::wstring AppFolder(const wchar_t* subfolder = nullptr) {
    wchar_t base[MAX_PATH]{};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, ARRAYSIZE(base))) return {};
    std::wstring folder = std::wstring(base) + L"\\MiTerminal";
    CreateDirectoryW(folder.c_str(), nullptr);
    if (subfolder) {
        folder += L"\\";
        folder += subfolder;
        CreateDirectoryW(folder.c_str(), nullptr);
    }
    return folder;
}
