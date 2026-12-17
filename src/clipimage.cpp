#include "clipimage.h"
#include "appfolder.h"

#include <shellapi.h>
#include <objidl.h>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
using std::min;
using std::max;
#include <gdiplus.h>

namespace {
UINT PngFormat() {
    static const UINT format = RegisterClipboardFormatW(L"PNG");
    return format;
}

std::filesystem::path TempFolder() {
    const auto base = AppFolder(L"colados");
    if (base.empty()) return {};
    std::filesystem::path folder(base);
    std::error_code error;
    // Pasted images are scratch files: forget the ones from earlier days.
    const auto limit = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24);
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        std::error_code stamp;
        if (it->path().filename().wstring().rfind(L"colado-", 0) == 0 &&
            std::filesystem::last_write_time(it->path(), stamp) < limit)
            std::filesystem::remove(it->path(), stamp);
    }
    return folder;
}

std::wstring NewName(const std::filesystem::path& folder) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t name[64]{};
    swprintf_s(name, L"colado-%04d%02d%02d-%02d%02d%02d-%03d.png", now.wYear, now.wMonth, now.wDay,
               now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
    return (folder / name).wstring();
}

bool PngEncoder(CLSID& clsid) {
    UINT count = 0, size = 0;
    if (Gdiplus::GetImageEncodersSize(&count, &size) != Gdiplus::Ok || !size) return false;
    std::vector<BYTE> storage(size);
    auto encoders = reinterpret_cast<Gdiplus::ImageCodecInfo*>(storage.data());
    if (Gdiplus::GetImageEncoders(count, size, encoders) != Gdiplus::Ok) return false;
    for (UINT i = 0; i < count; ++i)
        if (std::wstring_view(encoders[i].MimeType) == L"image/png") { clsid = encoders[i].Clsid; return true; }
    return false;
}

std::wstring SaveDib(const BITMAPINFO* info) {
    const auto folder = TempFolder();
    CLSID png{};
    if (folder.empty() || !PngEncoder(png)) return {};
    const auto& header = info->bmiHeader;
    size_t colors = header.biClrUsed ? header.biClrUsed : (header.biBitCount <= 8 ? (1u << header.biBitCount) : 0);
    size_t offset = header.biSize + colors * sizeof(RGBQUAD) + (header.biCompression == BI_BITFIELDS && header.biSize == sizeof(BITMAPINFOHEADER) ? 12 : 0);
    const auto bits = const_cast<BYTE*>(reinterpret_cast<const BYTE*>(info)) + offset;
    Gdiplus::Bitmap bitmap(info, bits);
    if (bitmap.GetLastStatus() != Gdiplus::Ok) return {};
    const auto path = NewName(folder);
    return bitmap.Save(path.c_str(), &png, nullptr) == Gdiplus::Ok ? path : std::wstring{};
}
}

namespace ClipImage {
bool Available() {
    return IsClipboardFormatAvailable(CF_HDROP) || IsClipboardFormatAvailable(PngFormat()) ||
           IsClipboardFormatAvailable(CF_DIB);
}

std::vector<std::wstring> FromClipboard(HWND owner) {
    std::vector<std::wstring> paths;
    if (!OpenClipboard(owner)) return paths;
    if (const auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP))) {
        const UINT count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
        for (UINT i = 0; i < count && i < 8; ++i) {
            std::wstring file(DragQueryFileW(drop, i, nullptr, 0), L'\0');
            DragQueryFileW(drop, i, file.data(), static_cast<UINT>(file.size() + 1));
            paths.push_back(file);
        }
    } else if (const auto png = GetClipboardData(PngFormat())) {
        const auto size = GlobalSize(png);
        if (const auto data = static_cast<const char*>(GlobalLock(png))) {
            const auto folder = TempFolder();
            if (!folder.empty()) {
                const auto path = NewName(folder);
                std::ofstream file(std::filesystem::path(path), std::ios::binary);
                file.write(data, static_cast<std::streamsize>(size));
                if (file) paths.push_back(path);
            }
            GlobalUnlock(png);
        }
    } else if (const auto dib = GetClipboardData(CF_DIB)) {
        if (const auto info = static_cast<const BITMAPINFO*>(GlobalLock(dib))) {
            const auto path = SaveDib(info);
            if (!path.empty()) paths.push_back(path);
            GlobalUnlock(dib);
        }
    }
    CloseClipboard();
    return paths;
}

std::wstring AsText(const std::vector<std::wstring>& paths) {
    std::wstring text;
    for (const auto& path : paths) {
        text += path.find(L' ') == std::wstring::npos ? path : L"\"" + path + L"\"";
        text += L' ';
    }
    return text;
}
}
