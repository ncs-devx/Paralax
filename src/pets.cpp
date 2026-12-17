#include "pets.h"
#include "appfolder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

#include <mmsystem.h>
#include <shlwapi.h>
#include <objidl.h>
using std::min;
using std::max;
#include <gdiplus.h>

namespace {
struct Entry { const wchar_t* name; int dex; };
constexpr Entry Roster[] = {
#include "pets_roster.inc"
};

struct Sprite {
    std::unique_ptr<Gdiplus::Image> image;
    IStream* stream = nullptr;
    UINT frames = 1;
    std::vector<UINT> delays;  // milliseconds per frame
    UINT total = 1;
    // Frames already scaled to the slot (and the grey resting frame), so drawing is a plain blit.
    std::vector<std::unique_ptr<Gdiplus::Bitmap>> cooked;
    std::unique_ptr<Gdiplus::Bitmap> resting;
    int cookedSize = 0;
    ~Sprite() { image.reset(); if (stream) stream->Release(); }
};

ULONG_PTR token = 0;
std::map<int, std::unique_ptr<Sprite>> cache;
std::unique_ptr<Gdiplus::Image> images[2];  // agent logos, released before GDI+ shuts down
IStream* streams[2];
}

namespace Pets {
namespace {
Theme currentTheme = Theme::Pokemon;
DanceStyle danceStyle = DanceStyle::Club;
constexpr unsigned danceFrameMs[] = {140, 110, 145};
constexpr ULONGLONG ExpressionInterval = 15000;
constexpr unsigned expressionDurations[] = {1150, 260, 1100, 1450, 1800, 1000, 1100, 900, 900};
constexpr unsigned ExpressionCount = static_cast<unsigned>(std::size(expressionDurations));
struct CharacterFrames {
    int size = 0;
    Theme theme = Theme::Pokemon;
    DanceStyle dance = DanceStyle::Club;
    std::vector<std::unique_ptr<Gdiplus::Bitmap>> active;
    std::vector<std::unique_ptr<Gdiplus::Bitmap>> resting;
    std::array<std::vector<std::unique_ptr<Gdiplus::Bitmap>>, NeonCastSize> expressions;
};
CharacterFrames characterFrames;
int cryTimes = 0, cryVolume = 45;
HWND cryWindow = nullptr;
std::wstring cryFile;
bool cryOpen = false;

int DexOf(const std::wstring& name) {
    for (const auto& entry : Roster) if (name == entry.name) return entry.dex;
    return 0;
}

// The mp3 lives in the .exe; the system player needs a file, written once under %TEMP%.
std::wstring CryPath(int dex) {
    const auto module = GetModuleHandleW(nullptr);
    const auto resource = FindResourceW(module, MAKEINTRESOURCEW(4000 + dex), RT_RCDATA);
    const auto handle = resource ? LoadResource(module, resource) : nullptr;
    const auto bytes = handle ? LockResource(handle) : nullptr;
    if (!bytes) return {};
    const auto folder = AppFolder(L"cries");
    if (folder.empty()) return {};
    const auto path = folder + L"\\" + std::to_wstring(dex) + L".mp3";
    const auto size = SizeofResource(module, resource);
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) || info.nFileSizeLow != size) {
        const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return {};
        DWORD written = 0;
        WriteFile(file, bytes, size, &written, nullptr);
        CloseHandle(file);
    }
    return path;
}

void StartCry() {
    if (cryOpen) mciSendStringW(L"close pokecry", nullptr, 0, nullptr);
    cryOpen = false;
    const auto command = L"open \"" + cryFile + L"\" type mpegvideo alias pokecry";
    if (mciSendStringW(command.c_str(), nullptr, 0, nullptr)) return;
    cryOpen = true;
    const auto level = L"setaudio pokecry volume to " + std::to_wstring(cryVolume * 10);
    mciSendStringW(level.c_str(), nullptr, 0, nullptr);
    mciSendStringW(L"play pokecry from 0 notify", nullptr, 0, cryWindow);
}
}

void SetTheme(Theme theme) {
    currentTheme = theme;
    if (theme != Theme::Pokemon) StopCry();
}

Theme GetTheme() { return currentTheme; }
void SetDanceStyle(DanceStyle style) { danceStyle = style; }
DanceStyle GetDanceStyle() { return danceStyle; }
unsigned DanceFrameMs() { return danceFrameMs[static_cast<size_t>(danceStyle)]; }
bool IdleExpressionActive(ULONGLONG idleMs, unsigned tailMs) {
    if (idleMs < ExpressionInterval) return false;
    const auto index = (idleMs / ExpressionInterval - 1) % ExpressionCount;
    return idleMs % ExpressionInterval < expressionDurations[index] + tailMs;
}

void PlayCry(HWND notify, const std::wstring& name, int times, int volume) {
    const int dex = DexOf(name);
    if (!dex) return;
    cryFile = CryPath(dex);
    if (cryFile.empty()) return;
    cryWindow = notify;
    cryTimes = std::max(1, times);
    cryVolume = std::clamp(volume, 0, 100);
    StartCry();
}

// At start-up: put every cry on disk in the background (about 1 MB), so the first one is instant
// and nothing depends on a temp folder being cleaned. Files already there are left alone.
void Install() {
    std::thread([] {
        for (int dex = 1; dex <= 151; ++dex) CryPath(dex);
    }).detach();
}

void CryDone(bool finished) {
    // Aborted or superseded notifications come from an older sound that was closed on purpose: ignore them.
    if (!finished) return;
    if (cryOpen) mciSendStringW(L"close pokecry", nullptr, 0, nullptr);
    cryOpen = false;
    if (--cryTimes > 0) StartCry();
}

void StopCry() {
    cryTimes = 0;
    if (cryOpen) mciSendStringW(L"close pokecry", nullptr, 0, nullptr);
    cryOpen = false;
}

std::vector<std::wstring> Names() {
    std::vector<std::wstring> names;
    for (const auto& entry : Roster) names.emplace_back(entry.name);
    return names;
}

void Start() {
    Gdiplus::GdiplusStartupInput input;
    Gdiplus::GdiplusStartup(&token, &input, nullptr);
}

void Stop() {
    cache.clear();
    characterFrames = {};
    for (auto& image : images) image.reset();
    for (auto& stream : streams) if (stream) { stream->Release(); stream = nullptr; }  // images must go before GDI+ shuts down
    if (token) Gdiplus::GdiplusShutdown(token);
    token = 0;
}

static Sprite* Load(int dex) {
    if (const auto found = cache.find(dex); found != cache.end()) return found->second.get();
    auto sprite = std::make_unique<Sprite>();
    const auto module = GetModuleHandleW(nullptr);
    const auto resource = FindResourceW(module, MAKEINTRESOURCEW(2000 + dex), RT_RCDATA);
    const auto handle = resource ? LoadResource(module, resource) : nullptr;
    const auto bytes = handle ? LockResource(handle) : nullptr;
    const auto size = resource ? SizeofResource(module, resource) : 0;
    if (bytes && size) {
        sprite->stream = SHCreateMemStream(static_cast<const BYTE*>(bytes), size);
        if (sprite->stream) {
            sprite->image.reset(Gdiplus::Image::FromStream(sprite->stream));
            if (sprite->image && sprite->image->GetLastStatus() != Gdiplus::Ok) sprite->image.reset();
        }
    }
    if (sprite->image) {
        GUID dimension = Gdiplus::FrameDimensionTime;
        sprite->frames = std::max(1u, sprite->image->GetFrameCount(&dimension));
        sprite->delays.assign(sprite->frames, 100);
        const auto length = sprite->image->GetPropertyItemSize(PropertyTagFrameDelay);
        if (length) {
            std::vector<BYTE> storage(length);
            auto item = reinterpret_cast<Gdiplus::PropertyItem*>(storage.data());
            if (sprite->image->GetPropertyItem(PropertyTagFrameDelay, length, item) == Gdiplus::Ok) {
                const auto values = static_cast<const ULONG*>(item->value);
                for (UINT i = 0; i < sprite->frames && i * sizeof(ULONG) < item->length; ++i)
                    sprite->delays[i] = std::max<UINT>(values[i] * 10, 30);
            }
        }
        sprite->total = 0;
        for (const auto delay : sprite->delays) sprite->total += delay;
    }
    return cache.emplace(dex, std::move(sprite)).first->second.get();
}

void DrawLogo(HDC dc, bool codex, int x, int y, int size) {
    if (!token) return;
    const int index = codex ? 1 : 0;
    if (!images[index]) {
        const auto module = GetModuleHandleW(nullptr);
        const auto resource = FindResourceW(module, MAKEINTRESOURCEW(3001 + index), RT_RCDATA);
        const auto handle = resource ? LoadResource(module, resource) : nullptr;
        const auto bytes = handle ? LockResource(handle) : nullptr;
        if (!bytes) return;
        streams[index] = SHCreateMemStream(static_cast<const BYTE*>(bytes), SizeofResource(module, resource));
        if (streams[index]) images[index].reset(Gdiplus::Image::FromStream(streams[index]));
        if (!images[index]) return;
    }
    Gdiplus::Graphics graphics(dc);
    graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    graphics.DrawImage(images[index].get(), Gdiplus::Rect(x, y, size, size));
}

namespace {
struct Sheet {
    int resource, columns, rows, frames;  // 0 columns means one resource per frame
};
struct CharacterAsset {
    Sheet active, idle;
    unsigned frameMs;
    bool pixelArt = false;
    unsigned variants = 1;
};
constexpr CharacterAsset assets[] = {
    {{3003, 4, NeonCastSize, 4 * NeonCastSize}, {3019, NeonCastSize, 1, NeonCastSize}, danceFrameMs[0], false, NeonCastSize},
    {{3004, 8, 1, 8}, {3005, 8, 2, 1}, 100},            // Cozy Witch
    {{3006, 11, 1, 11}, {3007, 5, 1, 1}, 105},          // Michona
    {{3010, 0, 0, 6}, {3016, 1, 1, 1}, 100, true},    // Margery
};

auto LoadImageStream(int id) {
    const auto module = GetModuleHandleW(nullptr);
    const auto resource = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
    const auto found = resource ? LoadResource(module, resource) : nullptr;
    const auto bytes = found ? LockResource(found) : nullptr;
    return std::unique_ptr<IStream, void (*)(IStream*)>(
        bytes ? SHCreateMemStream(static_cast<const BYTE*>(bytes), SizeofResource(module, resource)) : nullptr,
        [](IStream* value) { value->Release(); });
}

std::unique_ptr<Gdiplus::Bitmap> ScaleFrame(Gdiplus::Image& image, Gdiplus::Rect source, int size, bool pixelArt) {
    using namespace Gdiplus;
    if (source.Width <= 0 || source.Height <= 0) return {};
    auto frame = std::make_unique<Bitmap>(size, size, PixelFormat32bppPARGB);
    if (frame->GetLastStatus() != Ok) return {};
    Graphics graphics(frame.get());
    graphics.Clear(Color(0, 0, 0, 0));
    graphics.SetInterpolationMode(pixelArt ? InterpolationModeNearestNeighbor : InterpolationModeHighQualityBicubic);
    graphics.SetPixelOffsetMode(PixelOffsetModeHalf);
    const int room = std::max(1, size - std::max(1, size / 12));
    const int longest = std::max(source.Width, source.Height);
    const int width = std::max(1, MulDiv(room, source.Width, longest));
    const int height = std::max(1, MulDiv(room, source.Height, longest));
    const Rect target((size - width) / 2, (size - height) / 2, width, height);
    if (graphics.DrawImage(&image, target, source.X, source.Y, source.Width, source.Height, UnitPixel) != Ok) return {};
    return frame;
}

bool LoadFrames(const Sheet& sheet, int size, bool pixelArt,
                std::vector<std::unique_ptr<Gdiplus::Bitmap>>& frames) {
    using namespace Gdiplus;
    if (!sheet.columns) {
        for (int index = 0; index < sheet.frames; ++index) {
            if (!LoadFrames({sheet.resource + index, 1, 1, 1}, size, pixelArt, frames)) return false;
        }
        return true;
    }
    const auto stream = LoadImageStream(sheet.resource);
    if (!stream) return false;
    const auto image = std::unique_ptr<Image>(Image::FromStream(stream.get()));
    if (!image || image->GetLastStatus() != Ok) return false;
    for (int index = 0; index < sheet.frames; ++index) {
        const int column = index % sheet.columns, row = index / sheet.columns;
        const int left = column * image->GetWidth() / sheet.columns;
        const int top = row * image->GetHeight() / sheet.rows;
        const int width = (column + 1) * image->GetWidth() / sheet.columns - left;
        const int height = (row + 1) * image->GetHeight() / sheet.rows - top;
        auto frame = ScaleFrame(*image, {left, top, width, height}, size, pixelArt);
        if (!frame) return false;
        frames.push_back(std::move(frame));
    }
    return true;
}

bool DrawCharacter(HDC dc, const std::wstring& name, int x, int y, int size, bool working,
                   ULONGLONG now, unsigned castVariant, ULONGLONG idleMs) {
    if (size < 1) return false;
    auto asset = assets[static_cast<int>(currentTheme) - 1];
    const auto style = currentTheme == Theme::Neon ? danceStyle : DanceStyle::Club;
    if (currentTheme == Theme::Neon) {
        if (style == DanceStyle::Funk) asset.active.resource = 3017;
        if (style == DanceStyle::HipHop) asset.active.resource = 3018;
        asset.frameMs = DanceFrameMs();
    }
    if (characterFrames.size != size || characterFrames.theme != currentTheme || characterFrames.dance != style) {
        CharacterFrames decoded;
        if (!LoadFrames(asset.active, size, asset.pixelArt, decoded.active)) return false;
        if (asset.idle.frames && !LoadFrames(asset.idle, size, asset.pixelArt, decoded.resting)) return false;
        decoded.size = size;
        decoded.theme = currentTheme;
        decoded.dance = style;
        characterFrames = std::move(decoded);
    }
    const size_t count = characterFrames.active.size() / asset.variants;
    const size_t first = (castVariant % asset.variants) * count;
    const size_t phase = std::hash<std::wstring>{}(name) % count;
    const auto frame = first + (working ? (now / asset.frameMs + phase) % count : 0);
    const auto& rests = characterFrames.resting;
    auto* image = !working && !rests.empty() ? rests[castVariant % rests.size()].get() : characterFrames.active[frame].get();
    Gdiplus::Graphics graphics(dc);
    if (currentTheme == Theme::Neon && !working && IdleExpressionActive(idleMs)) {
        const unsigned variant = castVariant % NeonCastSize;
        const auto index = (idleMs / ExpressionInterval - 1) % ExpressionCount;
        const auto elapsed = idleMs % ExpressionInterval;
        const auto duration = expressionDurations[index];
        if (elapsed < 35 || elapsed + 35 >= duration)
            return graphics.DrawImage(image, x, y, size, size) == Gdiplus::Ok;
        const double progress = static_cast<double>(elapsed) / duration;
        auto& expressions = characterFrames.expressions[variant];
        if (expressions.empty()) {
            std::vector<std::unique_ptr<Gdiplus::Bitmap>> decoded;
            if (LoadFrames({3020 + static_cast<int>(variant), 3, 3, ExpressionCount}, size, false, decoded))
                expressions = std::move(decoded);
        }
        if (!expressions.empty()) {
            const int bounce = index == 1 ? 0 : static_cast<int>(std::round(std::sin(progress * 3.14159265) * size / 25.0));
            graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            return graphics.DrawImage(expressions[index].get(), x - bounce / 2, y - bounce, size + bounce, size + bounce) == Gdiplus::Ok;
        }
    }
    return graphics.DrawImage(image, x, y, size, size) == Gdiplus::Ok;
}
}  // namespace

bool Draw(HDC dc, const std::wstring& name, int x, int y, int size, bool working, ULONGLONG now, bool alert,
          unsigned castVariant, ULONGLONG idleMs) {
    if (currentTheme != Theme::Pokemon && token) {
        return DrawCharacter(dc, name, x, y, size, working, now, castVariant, idleMs);
    }
    if (!token || name.empty()) return false;
    int dex = DexOf(name);
    if (!dex) dex = Roster[std::hash<std::wstring>{}(name) % std::size(Roster)].dex;
    const auto sprite = Load(dex);
    if (!sprite || !sprite->image) return false;
    UINT frame = 0;
    if (working && sprite->total) {
        auto elapsed = static_cast<UINT>(now % sprite->total);
        while (frame + 1 < sprite->frames && elapsed >= sprite->delays[frame]) elapsed -= sprite->delays[frame++];
    }
    if (sprite->cookedSize != size) {
        // First draw at this size: scale every frame once (smooth, bottom-centred) instead of on every repaint.
        sprite->cooked.clear();
        sprite->resting.reset();
        GUID dimension = Gdiplus::FrameDimensionTime;
        const auto width = static_cast<float>(sprite->image->GetWidth());
        const auto height = static_cast<float>(sprite->image->GetHeight());
        const float scale = std::min(1.0f, std::min(size / width, size / height));
        const int drawWidth = std::max(1, static_cast<int>(width * scale)), drawHeight = std::max(1, static_cast<int>(height * scale));
        const Gdiplus::Rect target((size - drawWidth) / 2, size - drawHeight, drawWidth, drawHeight);
        for (UINT index = 0; index < sprite->frames; ++index) {
            sprite->image->SelectActiveFrame(&dimension, index);
            auto bitmap = std::make_unique<Gdiplus::Bitmap>(size, size, PixelFormat32bppPARGB);
            Gdiplus::Graphics graphics(bitmap.get());
            graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
            graphics.DrawImage(sprite->image.get(), target);
            if (index == 0) {
                // Still and washed out: the pet is resting.
                const Gdiplus::ColorMatrix gray = {{
                    {0.30f, 0.30f, 0.30f, 0, 0}, {0.55f, 0.55f, 0.55f, 0, 0}, {0.11f, 0.11f, 0.11f, 0, 0},
                    {0, 0, 0, 0.55f, 0}, {0.04f, 0.04f, 0.04f, 0, 1}}};
                Gdiplus::ImageAttributes attributes;
                attributes.SetColorMatrix(&gray);
                auto still = std::make_unique<Gdiplus::Bitmap>(size, size, PixelFormat32bppPARGB);
                Gdiplus::Graphics stillGraphics(still.get());
                stillGraphics.DrawImage(bitmap.get(), Gdiplus::Rect(0, 0, size, size), 0, 0, size, size,
                                        Gdiplus::UnitPixel, &attributes);
                sprite->resting = std::move(still);
            }
            sprite->cooked.push_back(std::move(bitmap));
        }
        sprite->cookedSize = size;
    }
    Gdiplus::Graphics graphics(dc);
    graphics.SetCompositingMode(Gdiplus::CompositingModeSourceOver);
    graphics.DrawImage(working ? sprite->cooked[frame].get() : alert ? sprite->cooked[0].get() : sprite->resting.get(), x, y, size, size);
    return true;
}
}
