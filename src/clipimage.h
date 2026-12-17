#pragma once

#include <windows.h>

#include <string>
#include <vector>

// What an image or file on the clipboard becomes for a terminal CLI: a path it can attach.
namespace ClipImage {
bool Available();
// Files copied in Explorer, or the clipboard image saved as a PNG under %TEMP%\MiTerminal.
std::vector<std::wstring> FromClipboard(HWND owner);
// Paths ready to paste: quoted when they contain spaces, separated by spaces.
std::wstring AsText(const std::vector<std::wstring>& paths);
}
