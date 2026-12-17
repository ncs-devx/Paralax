#include <windows.h>
#include <appmodel.h>
#include <shellapi.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shobjidl.h>
#include <mmsystem.h>
#include <windowsx.h>

#undef small

#include "appfolder.h"
#include "clipimage.h"
#include "codexlog.h"
#include "mailbox.h"
#include "pets.h"
#include "terminal.h"
#include "resource.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <cstring>
#include <ctime>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string_view>

namespace {
constexpr wchar_t MainClass[] = L"MiTerminal.Window";
constexpr wchar_t TerminalClass[] = L"MiTerminal.Terminal";
constexpr int DefaultSidebarWidth = 280;
constexpr int MinimumSidebarWidth = 180;
constexpr int MinimumContentWidth = 360;
int preferredSidebarWidth = DefaultSidebarWidth;
int sidebarWidth = DefaultSidebarWidth;
bool sidebarRight = false;
bool editingLayout = false;
constexpr int LayoutScale = 10000;
constexpr int EditorBar = 43;
constexpr int ShortcutLimit = 8;
enum Part { SessionsPart, WorkspacePart, MetricsPart, HomePart, NewPart, ClosePart,
            InboxPart, SettingsPart, TitlePart, FolderPart, QueuePart, ActivityPart, PartCount };
constexpr const wchar_t* PartNames[] = {L"Sessões", L"Home / Terminal", L"Métricas", L"Botão Home",
    L"Nova sessão", L"Encerrar sessão", L"Caixa de entrada", L"Configurações", L"Título",
    L"Pasta do projeto", L"Painel da fila", L"Atividade recente"};
struct Placement {
    RECT bounds{};
    DWORD moved = 0;
    DWORD hidden = 0;
};
struct LayoutShortcut {
    wchar_t name[49]{};
    DWORD action = 0;
    Placement placement{};
};
struct LayoutData {
    DWORD version = 1;
    std::array<Placement, PartCount> parts{};
    std::array<LayoutShortcut, ShortcutLimit> shortcuts{};
    LayoutData() { parts[QueuePart].hidden = parts[ActivityPart].hidden = 1; }
};
constexpr int FirstHomeCard = PartCount + ShortcutLimit;
constexpr int HomeCardCount = 6;
constexpr int FirstCustomCard = FirstHomeCard + HomeCardCount;
constexpr int CustomCardLimit = 8;
constexpr int ItemCount = FirstCustomCard + CustomCardLimit;
constexpr const wchar_t* HomeCardNames[] = {L"Trabalhando", L"Aguardando", L"Pede aprovação",
    L"Não vistos", L"Limites do Claude", L"Limites do Codex"};
enum CardMetric : DWORD { ContextTokens = 1, PendingMessages, AverageResponse };
enum CardFilter : DWORD { AllSessions, CodexSessions, ClaudeSessions };
struct CustomCard {
    wchar_t name[49]{};
    DWORD metric = 0;
    DWORD filter = AllSessions;
    Placement placement{};
};
std::array<Placement, HomeCardCount> homeCardLayout{};
std::array<CustomCard, CustomCardLimit> customCards{};
bool editingHomeCards = false;
LayoutData customLayout{};
std::array<RECT, PartCount> baseRects{};
std::array<HWND, ShortcutLimit> shortcutWindows{};
int editItem = -1;
int dragItem = -1;
bool dragResize = false;
POINT dragOrigin{};
RECT dragBounds{};
HWND editDone, editAdd, editReset, editHome, queuePanel, activityPanel;
constexpr int TerminalPadding = 8;
constexpr int SessionHeight = 84;
constexpr UINT TrayMessage = WM_APP + 1;
constexpr UINT ShowMessage = WM_APP + 2;
constexpr UINT ShowPanel = WM_APP + 4;  // test hook: 1 settings, 2 queue, 3 close dialog
constexpr wchar_t HomeClass[] = L"MiTerminal.Home";
constexpr int HomeId = 107;
constexpr int LayoutId = 108;
constexpr int EditDoneId = 140, EditAddId = 141, EditResetId = 142, EditHomeId = 143, ShortcutId = 160;
constexpr int AddId = 101, ListId = 102, EndId = 103, PathId = 104, InboxId = 105, SettingsId = 106;
constexpr int ResumeCodexId = 116, ResumeClaudeId = 117;
constexpr int MenuFolder = 130, MenuQueue = 131, MenuResume = 132, MenuEnd = 133;
constexpr int IconSlot = 68, PetSlot = 60;
constexpr int CodexId = 110, ClaudeId = 111, ShowId = 112, QuitId = 113;
constexpr int SystemQuitId = 0x1000;
COLORREF WindowBackground = RGB(16, 19, 18);
COLORREF SidebarBackground = RGB(24, 29, 26);
COLORREF HeaderBackground = WindowBackground;
constexpr COLORREF HeaderMuted = RGB(158, 178, 164);
constexpr int HeaderBand = 40;
constexpr int MeterGap = 18, BarWidth = 52, MeterRow = 26;
constexpr const wchar_t* CharacterThemes[] = {L"Pokémon", L"Boate Neon", L"Cozy Witch", L"Michona", L"Margery"};
constexpr const wchar_t* DanceStyles[] = {L"Boate clássico", L"Funk brasileiro", L"Hip-hop"};

struct Session {
    std::wstring name;
    std::wstring agent;
    std::wstring folder;
    std::unique_ptr<Terminal> terminal;
    unsigned castVariant = 0;
    bool running = true;
    TerminalActivity activity = TerminalActivity::Starting;
    DWORD subprocesses = 0;
    std::wstring mailboxToken;
    size_t pending = 0;
    Usage usage;
    struct Staged { std::vector<unsigned> ids; ULONGLONG at; };
    std::optional<Staged> staged;
    std::unique_ptr<CodexLog> codexLog;
    // News the user has not seen yet: finished a job, or asks for an approval. Same for Claude Code and Codex.
    enum class Attention { None, Finished, Approval } attention = Attention::None;
    bool approval = false;       // a permission question is on screen now
    int approvalTicks = 0;
    bool seenPrompt = false;     // reached a prompt at least once
    bool engaged = false;        // the user typed here, or a queued message was delivered: only then does "finished" mean something (start-up work does not)
    ULONGLONG runningSince = 0;  // when the current stretch of work began
    ULONGLONG responseTotalMs = 0;
    unsigned responsesMeasured = 0;
    ULONGLONG activitySince = GetTickCount64();  // when the current activity state began (Home shows "há 3 min")
    std::wstring lastDebug;      // last line written to MITERMINAL_DEBUG_LOG
};

HWND window, terminalView, list, add, end, openInbox, settingsButton, title, path, homeView, homeButton, layoutButton;
HFONT glyphFont;
int terminalFontSize = 17;
HFONT uiFont, titleFont, smallFont;
HICON appIcon, appIconSmall;
HWND tooltip;
int headerHeight = 40;
std::array<HFONT, 4> terminalFonts{};
std::array<HFONT, 2> terminalFallbackFonts{};
HBRUSH background, sidebar, canvas, headerBrush;
int cellWidth = 9, cellHeight = 19;
int active = -1;
bool homeMode = true;  // the Home dashboard is shown instead of a chat
int homeScroll = 0;
bool trayAdded = false;
bool soundOn = true, toastOn = true, cryOn = false;
int soundVolume = 45;  // 0-100, for the beep and for the cry
std::wstring toastToken;
HICON badgeIcon = nullptr;
bool reportingDrag = false;
UINT taskbarCreated = 0;
std::vector<Session> sessions;
std::unique_ptr<Mailbox> mailbox;

Session* Current() { return homeMode || active < 0 ? nullptr : &sessions[static_cast<size_t>(active)]; }

// What happened lately, newest first; shown on the Home dashboard.
struct HomeEvent { SYSTEMTIME at; std::wstring text; COLORREF color; };
std::deque<HomeEvent> homeEvents;
void LogEvent(const std::wstring& text, COLORREF color) {
    HomeEvent event{};
    GetLocalTime(&event.at);
    event.text = text;
    event.color = color;
    homeEvents.push_front(std::move(event));
    if (homeEvents.size() > 60) homeEvents.pop_back();
    if (homeMode && homeView) InvalidateRect(homeView, nullptr, FALSE);
}

void ShowWindowAgain() {
    ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window);
    SetFocus(terminalView);
}

NOTIFYICONDATAW TrayData() {
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = window;
    data.uID = 1;
    return data;
}

bool AddTrayIcon() {
    auto data = TrayData();
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    data.uCallbackMessage = TrayMessage;
    data.hIcon = appIconSmall ? appIconSmall : LoadIconW(nullptr, IDI_APPLICATION);
    lstrcpyW(data.szTip, L"Paralax");
    return Shell_NotifyIconW(NIM_ADD, &data) != FALSE;
}

std::wstring PickFolder() {
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog)))) return {};
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dialog->SetTitle(L"Escolher a pasta da sessão");
    std::wstring folder;
    if (SUCCEEDED(dialog->Show(window))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR value = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &value))) {
                folder = value;
                CoTaskMemFree(value);
            }
            item->Release();
        }
    }
    dialog->Release();
    return folder;
}

std::wstring PickName() {
    static const auto pokemon = Pets::Names();
    static const std::vector<std::wstring> performers{L"Luna", L"Íris", L"Jade", L"Vênus", L"Rubi", L"Nina", L"Safira", L"Dália"};
    const auto& names = Pets::GetTheme() == Pets::Theme::Pokemon ? pokemon : performers;
    static std::mt19937 random(std::random_device{}());
    std::vector<std::wstring> available;
    for (const auto& name : names) {
        if (std::ranges::none_of(sessions, [&](const Session& session) { return session.name == name; }))
            available.emplace_back(name);
    }
    if (available.empty()) {
        unsigned number = 1;
        for (;;) {
            auto name = L"Sessão " + std::to_wstring(number++);
            if (std::ranges::none_of(sessions, [&](const Session& session) { return session.name == name; }))
                return name;
        }
    }
    return available[std::uniform_int_distribution<size_t>(0, available.size() - 1)(random)];
}

std::wstring FindExecutableOnPath(const wchar_t* file) {
    const DWORD size = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (!size) return {};
    std::wstring executablePath(size, L'\0');
    const DWORD copied = GetEnvironmentVariableW(L"PATH", executablePath.data(), size);
    if (!copied || copied >= size) return {};
    std::wstring result(32768, L'\0');
    const DWORD length = SearchPathW(executablePath.c_str(), file, nullptr,
                                     static_cast<DWORD>(result.size()), result.data(), nullptr);
    if (!length || length >= result.size()) return {};
    result.resize(length);
    return result;
}

std::wstring FindPackagedCodex() {
    constexpr wchar_t family[] = L"OpenAI.Codex_2p2nqsd0c76g0";
    UINT32 count = 0, length = 0;
    if (GetPackagesByPackageFamily(family, &count, nullptr, &length, nullptr) != ERROR_INSUFFICIENT_BUFFER ||
        !count || !length) return {};
    std::vector<PWSTR> names(count);
    std::vector<wchar_t> nameBuffer(length);
    if (GetPackagesByPackageFamily(family, &count, names.data(), &length, nameBuffer.data()) != ERROR_SUCCESS) return {};
    for (UINT32 index = 0; index < count; ++index) {
        UINT32 chars = 0;
        if (GetPackagePathByFullName(names[index], &chars, nullptr) != ERROR_INSUFFICIENT_BUFFER || !chars) continue;
        std::wstring path(chars, L'\0');
        if (GetPackagePathByFullName(names[index], &chars, path.data()) != ERROR_SUCCESS) continue;
        path.resize(wcslen(path.c_str()));
        path += L"\\app\\resources\\codex.exe";
        const auto attributes = GetFileAttributesW(path.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return path;
    }
    return {};
}

std::wstring ClaudeInFolder(const std::filesystem::path& folder) {
    if (folder.empty() || !folder.is_absolute()) return {};
    const auto path = folder / L"claude.exe";
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)
        ? path.wstring() : std::wstring{};
}

std::wstring FindLocalClaude() {
    wchar_t profile[32768]{};
    const auto length = GetEnvironmentVariableW(L"USERPROFILE", profile, ARRAYSIZE(profile));
    if (length && length < ARRAYSIZE(profile)) {
        auto installed = ClaudeInFolder(std::filesystem::path(profile) / L".local" / L"bin");
        if (!installed.empty()) return installed;
    }
    wchar_t module[32768]{};
    const auto size = GetModuleFileNameW(nullptr, module, ARRAYSIZE(module));
    if (!size || size >= ARRAYSIZE(module)) return {};
    auto folder = std::filesystem::path(module).parent_path();
    if ((folder.filename() == L"A" || folder.filename() == L"B") && folder.parent_path().filename() == L"build")
        folder = folder.parent_path().parent_path();
    return ClaudeInFolder(folder / L"tools");
}

std::wstring FindExecutable(const wchar_t* file) {
    auto found = FindExecutableOnPath(file);
    if (found.empty() && _wcsicmp(file, L"codex.exe") == 0) found = FindPackagedCodex();
    if (found.empty() && _wcsicmp(file, L"claude.exe") == 0) found = FindLocalClaude();
    return found;
}

std::pair<int, int> TerminalSize() {
    RECT rect{};
    GetClientRect(terminalView, &rect);
    return {std::clamp<int>((rect.bottom - 2 * TerminalPadding) / cellHeight, 2, 500),
            std::clamp<int>((rect.right - 2 * TerminalPadding) / cellWidth, 2, 500)};
}

void SyncSidebar() {
    const auto top = SendMessageW(list, LB_GETTOPINDEX, 0, 0);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    for (const auto& session : sessions) {
        const auto label = session.name + L"  ·  " + session.agent;
        SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
    if (top > 0) SendMessageW(list, LB_SETTOPINDEX, top, 0);
}

int ClientWidth() {
    RECT rect{};
    GetClientRect(window, &rect);
    return rect.right;
}

int ContentLeft() { return sidebarRight ? 0 : sidebarWidth; }
int ContentRight(int width) { return sidebarRight ? width - sidebarWidth : width; }
int SidebarLeft(int width) { return sidebarRight ? width - sidebarWidth : 0; }
HWND PartWindow(int part) {
    switch (part) {
        case SessionsPart: return list;
        case WorkspacePart: return homeMode ? homeView : terminalView;
        case HomePart: return homeButton;
        case NewPart: return add;
        case ClosePart: return end;
        case InboxPart: return openInbox;
        case SettingsPart: return settingsButton;
        case TitlePart: return title;
        case FolderPart: return path;
        case QueuePart: return queuePanel;
        case ActivityPart: return activityPanel;
        default: return nullptr;
    }
}

Placement& PlacementFor(int item) {
    if (item >= FirstCustomCard) return customCards[item - FirstCustomCard].placement;
    if (item >= FirstHomeCard) return homeCardLayout[item - FirstHomeCard];
    return item < PartCount ? customLayout.parts[item] : customLayout.shortcuts[item - PartCount].placement;
}

RECT HomeCardRect(int index, int width, int height) {
    const auto& item = PlacementFor(FirstHomeCard + index);
    if (item.moved) {
        const auto& r = item.bounds;
        return {MulDiv(r.left, width, LayoutScale), MulDiv(r.top, height, LayoutScale),
                MulDiv(r.right, width, LayoutScale), MulDiv(r.bottom, height, LayoutScale)};
    }
    if (index >= HomeCardCount) return {};
    constexpr int pad = 20, gap = 12;
    const int available = width - 2 * pad - (width >= 1060 ? 310 + gap : 0);
    if (index < 4) {
        const auto tileWidth = std::max(1, (available - 3 * gap) / 4);
        const auto x = pad + index * (tileWidth + gap);
        return {x, 48, x + tileWidth, 122};
    }
    const int half = std::max(1, (available - gap) / 2);
    const int x = pad + (index - 4) * (half + gap);
    return {x, 134, x + half, 212};
}

RECT PartRect(int item) {
    const auto& placement = PlacementFor(item);
    if (item < PartCount && !placement.moved) return baseRects[item];
    RECT client{};
    GetClientRect(window, &client);
    const auto& r = placement.bounds;
    return {MulDiv(r.left, client.right, LayoutScale), MulDiv(r.top, client.bottom, LayoutScale),
            MulDiv(r.right, client.right, LayoutScale), MulDiv(r.bottom, client.bottom, LayoutScale)};
}

void MoveControl(HWND control, const RECT& r) {
    if (control) MoveWindow(control, r.left, r.top, std::max<LONG>(1, r.right - r.left),
                            std::max<LONG>(1, r.bottom - r.top), TRUE);
}

void LayoutPart(int part, int x, int y, int width, int height) {
    baseRects[part] = {x, y, x + width, y + height};
    const auto rect = PartRect(part);
    MoveControl(PartWindow(part), rect);
    if (part == WorkspacePart) MoveControl(homeMode ? terminalView : homeView, rect);
}

void ApplyPartVisibility() {
    for (int part = 0; part < PartCount; ++part) {
        if (const auto control = PartWindow(part))
            ShowWindow(control, editingLayout || PlacementFor(part).hidden ? SW_HIDE : SW_SHOWNA);
    }
    ShowWindow(homeMode ? terminalView : homeView, SW_HIDE);
    for (int index = 0; index < ShortcutLimit; ++index) {
        const auto& shortcut = customLayout.shortcuts[index];
        const auto control = shortcutWindows[index];
        if (!control) continue;
        SetWindowTextW(control, shortcut.name);
        ShowWindow(control, !editingLayout && shortcut.name[0] && !shortcut.placement.hidden ? SW_SHOWNA : SW_HIDE);
        if (shortcut.name[0]) MoveControl(control, PartRect(PartCount + index));
    }
    ShowWindow(layoutButton, editingLayout ? SW_HIDE : SW_SHOWNA);
    for (const auto control : {editDone, editReset, editHome}) ShowWindow(control, editingLayout ? SW_SHOWNA : SW_HIDE);
    ShowWindow(editAdd, editingLayout ? SW_SHOWNA : SW_HIDE);
}

void InvalidateHeader() {
    if (customLayout.parts[MetricsPart].moved) {
        const auto rect = PartRect(MetricsPart);
        InvalidateRect(window, &rect, FALSE);
    }
    const RECT band{ContentLeft(), 0, ContentRight(ClientWidth()), headerHeight + 10};
    InvalidateRect(window, &band, FALSE);
}

std::wstring Tokens(long long value) {
    wchar_t text[32]{};
    if (value >= 1000000) swprintf_s(text, L"%.1fM", value / 1000000.0);
    else if (value >= 1000) swprintf_s(text, L"%lldk", (value + 500) / 1000);
    else swprintf_s(text, L"%lld", value);
    return text;
}

// Three meters: context, 5 h limit and weekly limit. All information is always shown; when it
// does not fit beside the title it moves to its own row(s), and labels shorten before anything is dropped.
struct Meter { std::wstring label, shortLabel, percent, detail; double left; };
struct Placed { int x, y, width; Meter meter; };
struct HeaderPlan {
    int height = 40;
    bool bars = true;
    bool sameRow = true;
    int titleRoom = 0;
    int metersLeft = 0;
    std::vector<Placed> placed;
};
HeaderPlan headerPlan;

int TextWidth(const std::wstring& text) {
    static HDC dc = [] { const auto result = CreateCompatibleDC(nullptr); SelectObject(result, smallFont); return result; }();
    SIZE size{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
    return size.cx;
}

std::vector<Meter> CurrentMeters() {
    std::vector<Meter> meters;
    const auto session = Current();
    if (!session) return meters;
    const auto& u = session->usage;
    const auto percent = [](double left) {
        return left < 0 ? std::wstring(L"sem dado") : std::to_wstring(static_cast<int>(left + 0.5)) + L"%";
    };
    std::wstring context;
    if (u.contextTokens >= 0 && u.contextSize > 0) context = Tokens(u.contextTokens) + L" de " + Tokens(u.contextSize);
    const auto reset = [](double left, const std::wstring& when) {
        if (left < 0 || when.empty()) return std::wstring{};
        return when == L"renovado" ? std::wstring(L"janela renovada") : L"reinicia " + when;
    };
    meters.push_back({L"CONTEXTO", L"CTX", percent(u.contextLeft), u.contextLeft < 0 ? L"" : context, u.contextLeft});
    meters.push_back({L"LIMITE 5 H", L"5H", percent(u.fiveLeft), reset(u.fiveLeft, u.fiveReset), u.fiveLeft});
    meters.push_back({L"LIMITE SEMANAL", L"7D", percent(u.weekLeft), reset(u.weekLeft, u.weekReset), u.weekLeft});
    return meters;
}

HeaderPlan PlanHeader(int clientWidth) {
    HeaderPlan plan;
    const int left = ContentLeft() + 16, right = ContentRight(clientWidth) - 20;
    const int available = std::max(1, right - left);
    const auto meters = CurrentMeters();
    plan.metersLeft = left;
    plan.titleRoom = available - IconSlot;
    if (meters.empty()) return plan;
    // Tier 0: full labels with bars. Tier 1: short labels with bars. Tier 2: short labels, text only.
    const auto widths = [&](int tier) {
        std::vector<int> result;
        for (const auto& meter : meters)
            result.push_back(TextWidth(tier == 0 ? meter.label : meter.shortLabel) + 8 +
                             (tier < 2 ? BarWidth + 8 : 0) + TextWidth(meter.percent) +
                             (meter.detail.empty() ? 0 : TextWidth(L"  ·  " + meter.detail)));
        return result;
    };
    const auto total = [](const std::vector<int>& list) {
        int sum = static_cast<int>(list.size() - 1) * MeterGap;
        for (const auto value : list) sum += value;
        return sum;
    };
    const auto place = [&](int tier, const std::vector<int>& list, int x, int y) {
        for (size_t i = 0; i < meters.size(); ++i) {
            Meter meter = meters[i];
            if (tier > 0) meter.label = meter.shortLabel;
            plan.placed.push_back({x, y, list[i], meter});
            x += list[i] + MeterGap;
        }
    };
    // Preferred first: everything beside the title, then on a row of its own, shortening labels and
    // finally dropping the bars (never the numbers).
    constexpr int TitleMinimum = 520;
    struct Choice { int tier; bool sameRow; };
    for (const auto choice : {Choice{0, true}, Choice{1, true}, Choice{0, false}, Choice{1, false}, Choice{2, false}}) {
        const auto list = widths(choice.tier);
        const int needed = total(list) + (choice.sameRow ? TitleMinimum : 0);
        if (needed > available) continue;
        plan.bars = choice.tier < 2;
        plan.sameRow = choice.sameRow;
        if (choice.sameRow) {
            plan.height = HeaderBand;
            plan.titleRoom = available - IconSlot - total(list) - 14;
            place(choice.tier, list, right - total(list), (HeaderBand - MeterRow) / 2);
        } else {
            plan.height = HeaderBand - 4 + MeterRow + 4;
            place(choice.tier, list, left, HeaderBand - 4);
        }
        return plan;
    }
    plan.sameRow = false;
    // Very narrow: text-only meters flow onto as many rows as needed.
    const auto list = widths(2);
    plan.bars = false;
    int x = left, y = HeaderBand - 4;
    for (size_t i = 0; i < meters.size(); ++i) {
        if (x > left && x + list[i] > right) { x = left; y += MeterRow; }
        Meter meter = meters[i];
        meter.label = meter.shortLabel;
        plan.placed.push_back({x, y, list[i], meter});
        x += list[i] + MeterGap;
    }
    plan.height = y + MeterRow + 4;
    return plan;
}

void PaintMeter(HDC dc, const Placed& item, bool bars) {
    const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    const auto& meter = item.meter;
    const int top = item.y + (MeterRow - 17) / 2;
    int cursor = item.x;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, HeaderMuted);
    RECT area{cursor, top, cursor + TextWidth(meter.label) + 4, top + 17};
    DrawTextW(dc, meter.label.c_str(), -1, &area, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
    cursor += TextWidth(meter.label) + 8;
    const auto level = meter.left > 50 ? RGB(88, 190, 130) : meter.left > 20 ? RGB(230, 168, 52) : RGB(238, 98, 98);
    if (bars) {
        const RECT track{cursor, top + 5, cursor + BarWidth, top + 12};
        SetDCBrushColor(dc, RGB(44, 56, 49));
        FillRect(dc, &track, brush);
        if (meter.left >= 0) {
            const RECT fill{cursor, top + 5, cursor + static_cast<int>(BarWidth * meter.left / 100), top + 12};
            SetDCBrushColor(dc, level);
            FillRect(dc, &fill, brush);
        }
        cursor += BarWidth + 8;
    }
    SetTextColor(dc, meter.left < 0 ? HeaderMuted : meter.left > 50 ? TerminalForeground : level);
    area = {cursor, top, item.x + item.width + 4, top + 17};
    DrawTextW(dc, meter.percent.c_str(), -1, &area, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
    if (!meter.detail.empty()) {
        SetTextColor(dc, HeaderMuted);
        area.left = cursor + TextWidth(meter.percent);
        const auto detail = L"  ·  " + meter.detail;
        DrawTextW(dc, detail.c_str(), -1, &area, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
    }
}

void PaintHeader(HDC dc, int width) {
    RECT band{ContentLeft(), 0, ContentRight(width), headerHeight + 6};
    FillRect(dc, &band, headerBrush);
    const auto& placement = PlacementFor(MetricsPart);
    if (placement.hidden) return;
    const auto savedDC = SaveDC(dc);
    if (placement.moved) {
        const auto target = PartRect(MetricsPart);
        const auto source = baseRects[MetricsPart];
        FillRect(dc, &target, headerBrush);
        IntersectClipRect(dc, target.left, target.top, target.right, target.bottom);
        SetMapMode(dc, MM_ANISOTROPIC);
        SetWindowOrgEx(dc, source.left, source.top, nullptr);
        SetWindowExtEx(dc, std::max<LONG>(1, source.right - source.left),
                       std::max<LONG>(1, source.bottom - source.top), nullptr);
        SetViewportOrgEx(dc, target.left, target.top, nullptr);
        SetViewportExtEx(dc, target.right - target.left, target.bottom - target.top, nullptr);
    }
    const auto saved = SelectObject(dc, smallFont);
    for (const auto& item : headerPlan.placed) PaintMeter(dc, item, headerPlan.bars);
    SelectObject(dc, saved);
    RestoreDC(dc, savedDC);
}

std::wstring MeterTip() {
    const auto session = Current();
    if (!session) return L"Contexto e limites da conta aparecem aqui quando a sessão informa.";
    const auto& u = session->usage;
    const auto line = [](const wchar_t* name, double left, const std::wstring& extra) {
        auto text = std::wstring(name) + L": ";
        if (left < 0) return text + L"sem dado";
        text += std::to_wstring(static_cast<int>(left + 0.5)) + L"% livre";
        return extra.empty() ? text : text + L"  ·  " + extra;
    };
    std::wstring context;
    if (u.contextTokens >= 0 && u.contextSize > 0) context = Tokens(u.contextTokens) + L" de " + Tokens(u.contextSize) + L" usados";
    return line(L"Contexto (CTX)", u.contextLeft, context) + L"\n" +
           line(L"Limite de 5 horas (5H)", u.fiveLeft, u.fiveReset.empty() ? L"" : (u.fiveReset == L"renovado" ? L"janela renovada" : L"reinicia " + u.fiveReset)) + L"\n" +
           line(L"Limite semanal (7D)", u.weekLeft, u.weekReset.empty() ? L"" : (u.weekReset == L"renovado" ? L"janela renovada" : L"reinicia " + u.weekReset));
}

HICON MakeIcon(int size, int badge = 0) {
    const auto dragon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1),
                                                     IMAGE_ICON, size, size, 0));
    if (!badge && dragon) return dragon;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB};
    void* bits = nullptr;
    const auto dc = CreateCompatibleDC(nullptr);
    const auto color = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dc || !color || !bits) {
        if (color) DeleteObject(color);
        if (dc) DeleteDC(dc);
        return dragon;
    }
    const auto original = SelectObject(dc, color);
    memset(bits, 0, static_cast<size_t>(size) * size * 4);
    const auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
    const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, TerminalCursor);
    RoundRect(dc, 0, 0, size + 1, size + 1, size / 3, size / 3);
    SelectObject(dc, brush);
    SelectObject(dc, pen);
    const auto font = CreateFontW(-size * 62 / 100, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
                                  0, 0, ANTIALIASED_QUALITY, FIXED_PITCH, L"Consolas");
    const auto oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(12, 14, 15));
    RECT area{0, 0, size, size};
    DrawTextW(dc, L">_", -1, &area, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
    SelectObject(dc, oldFont);
    DeleteObject(font);
    if (dragon) {
        DrawIconEx(dc, 0, 0, dragon, size, size, 0, nullptr, DI_NORMAL);
        DestroyIcon(dragon);
    }
    if (badge > 0) {
        // Count of sessions waiting for the user: red disc with the number, bottom right.
        const int diameter = std::max(8, size * 11 / 20);
        const auto red = CreateSolidBrush(RGB(224, 72, 62));
        const auto oldBrush = SelectObject(dc, red);
        Ellipse(dc, size - diameter, size - diameter, size, size);
        SelectObject(dc, oldBrush);
        DeleteObject(red);
        const auto number = CreateFontW(-diameter * 78 / 100, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
                                        0, 0, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        const auto oldNumber = SelectObject(dc, number);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT disc{size - diameter, size - diameter, size, size};
        const auto text = std::to_wstring(std::min(badge, 9));
        DrawTextW(dc, text.c_str(), -1, &disc, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        SelectObject(dc, oldNumber);
        DeleteObject(number);
    }
    GdiFlush();
    auto pixels = static_cast<uint32_t*>(bits);
    for (int i = 0; i < size * size; ++i) if (pixels[i] & 0xffffff) pixels[i] |= 0xff000000;
    const auto mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO icon{TRUE, 0, 0, mask, color};
    const auto result = CreateIconIndirect(&icon);
    DeleteObject(mask);
    SelectObject(dc, original);
    DeleteObject(color);
    DeleteDC(dc);
    return result;
}

void ResizeCurrent();

void LayoutAll(bool force) {
    RECT client{};
    GetClientRect(window, &client);
    const int width = client.right, height = client.bottom;
    if (width <= MinimumSidebarWidth || height <= 0) return;
    sidebarWidth = std::clamp(preferredSidebarWidth, MinimumSidebarWidth,
                              std::max(MinimumSidebarWidth, width - MinimumContentWidth));
    const int side = SidebarLeft(width);
    const int content = ContentLeft();
    const int contentWidth = ContentRight(width) - content;
    const int oldHeight = headerHeight;
    headerPlan = PlanHeader(width);
    headerHeight = headerPlan.height;
    LayoutPart(HomePart, side + 8, 6, 28, 28);
    LayoutPart(NewPart, side + 42, 6, sidebarWidth - 50, 28);
    LayoutPart(SessionsPart, side + (sidebarRight ? 5 : 0), 40, sidebarWidth - 5, std::max(20, height - 40 - 42));
    LayoutPart(SettingsPart, side + 8, height - 36, 28, 28);
    MoveWindow(layoutButton, side + 42, height - 36, sidebarWidth - 50, 28, TRUE);
    const int buttonTop = (HeaderBand - 28) / 2;
    LayoutPart(ClosePart, content + 14, buttonTop, 28, 28);
    LayoutPart(InboxPart, content + 46, buttonTop, 28, 28);
    const int left = content + 14 + IconSlot;
    const int room = std::max(1, headerPlan.titleRoom);
    const int titleWidth = std::min(250, room);
    LayoutPart(TitlePart, left, (HeaderBand - 26) / 2, titleWidth, 26);
    SendMessageW(title, WM_SETFONT, reinterpret_cast<WPARAM>(titleFont), TRUE);
    LayoutPart(FolderPart, left + titleWidth + 8, (HeaderBand - 20) / 2, std::max(1, room - titleWidth - 8), 20);
    SendMessageW(path, WM_SETFONT, reinterpret_cast<WPARAM>(smallFont), TRUE);
    baseRects[MetricsPart] = {content + 16, 0, ContentRight(width) - 14, headerHeight + 6};
    if (!headerPlan.placed.empty()) {
        TOOLINFOW tool{sizeof(tool)};
        tool.hwnd = window;
        tool.uId = 1;
        int first = width, top = headerPlan.height, last = 0;
        for (const auto& item : headerPlan.placed) {
            first = std::min(first, item.x);
            last = std::max(last, item.x + item.width);
            top = std::min<int>(top, item.y);
        }
        baseRects[MetricsPart] = {first - 6, top, last + 6, headerPlan.height};
        if (tooltip) {
            tool.rect = PlacementFor(MetricsPart).hidden || editingLayout ? RECT{} : PartRect(MetricsPart);
            SendMessageW(tooltip, TTM_NEWTOOLRECT, 0, reinterpret_cast<LPARAM>(&tool));
        }
    }
    const int view = headerHeight + 6;
    const int widgetWidth = std::min(310, std::max(150, contentWidth / 3));
    const int widgetLeft = ContentRight(width) - widgetWidth - 13;
    const int widgetHeight = std::max(60, (height - view - 20) / 2);
    LayoutPart(QueuePart, widgetLeft, view, widgetWidth, widgetHeight);
    LayoutPart(ActivityPart, widgetLeft, view + widgetHeight + 8, widgetWidth, widgetHeight);
    if (force || oldHeight != headerHeight) {
        LayoutPart(WorkspacePart, content + 13, view, std::max(1, contentWidth - 25), std::max(1, height - view - 12));
        InvalidateRect(homeView, nullptr, FALSE);
        ResizeCurrent();
        InvalidateRect(terminalView, nullptr, FALSE);
    }
    const RECT band{content, 0, ContentRight(width), std::max(oldHeight, headerHeight) + 10};
    InvalidateRect(window, &band, FALSE);
}

void Refresh() {
    LayoutAll(false);
    SendMessageW(list, LB_SETCURSEL, homeMode ? -1 : active, 0);
    InvalidateRect(list, nullptr, FALSE);
    const auto session = Current();
    const auto heading = session ? session->name + L"  ·  " + session->agent : homeMode ? L"Home" : L"Paralax";
    SetWindowTextW(title, heading.c_str());
    SetWindowTextW(path, session ? session->folder.c_str()
                                 : homeMode ? L"Visão geral de todas as sessões" : L"Escolha uma IA e a pasta do projeto.");
    if (homeView) {
        ApplyPartVisibility();
        InvalidateRect(homeView, nullptr, FALSE);
        InvalidateRect(homeButton, nullptr, FALSE);
    }
    EnableWindow(end, session != nullptr);
    EnableWindow(openInbox, session != nullptr);
    InvalidateRect(openInbox, nullptr, FALSE);
    InvalidateRect(terminalView, nullptr, FALSE);
}

void ResizeCurrent();

// ---- Unseen news: a session finished its job or asks for an approval while the user was not looking.
// Same logic for every AI: it only depends on the terminal activity and the approval prompt on screen.
bool Looking(const Session& session) {
    return &session == Current() && IsWindowVisible(window) && !IsIconic(window) && GetForegroundWindow() == window;
}

void UpdateAttentionUi() {
    static int shown = -1;
    int count = 0;
    for (const auto& session : sessions) if (session.attention != Session::Attention::None) ++count;
    if (count == shown) return;
    shown = count;
    SetWindowTextW(window, count ? (L"(" + std::to_wstring(count) + L") Paralax").c_str() : L"Paralax");
    if (!trayAdded) return;
    auto data = TrayData();
    data.uFlags = NIF_ICON | NIF_TIP;
    const auto icon = count ? MakeIcon(GetSystemMetrics(SM_CXSMICON), count) : nullptr;
    data.hIcon = icon ? icon : appIconSmall;
    const auto tip = count ? std::to_wstring(count) + (count == 1 ? L" sessão aguardando você" : L" sessões aguardando você")
                           : std::wstring(L"Paralax");
    lstrcpynW(data.szTip, tip.c_str(), ARRAYSIZE(data.szTip));
    Shell_NotifyIconW(NIM_MODIFY, &data);
    if (badgeIcon) DestroyIcon(badgeIcon);
    badgeIcon = icon;
}

// Two short synthesized tones (no sound files): rising pair = finished, three quick notes = asks for approval.
std::vector<BYTE> MakeTone(std::initializer_list<std::pair<double, int>> notes, int volume) {
    constexpr int Rate = 22050;
    std::vector<int16_t> samples;
    for (const auto& [frequency, milliseconds] : notes) {
        const int count = Rate * milliseconds / 1000;
        for (int i = 0; i < count; ++i) {
            const double t = static_cast<double>(i) / count;
            const double envelope = std::sin(3.14159265358979 * std::min(1.0, t * 1.15)) * (1.0 - t * 0.35);
            samples.push_back(static_cast<int16_t>(std::sin(2 * 3.14159265358979 * frequency * i / Rate) * envelope * (0.5 * volume / 100.0) * 32767));
        }
        samples.insert(samples.end(), Rate * 25 / 1000, 0);
    }
    const uint32_t dataBytes = static_cast<uint32_t>(samples.size() * 2);
    std::vector<BYTE> wav(44 + dataBytes);
    const auto put32 = [&](size_t at, uint32_t value) { memcpy(&wav[at], &value, 4); };
    const auto put16 = [&](size_t at, uint16_t value) { memcpy(&wav[at], &value, 2); };
    memcpy(&wav[0], "RIFF", 4); put32(4, 36 + dataBytes); memcpy(&wav[8], "WAVEfmt ", 8);
    put32(16, 16); put16(20, 1); put16(22, 1); put32(24, Rate); put32(28, Rate * 2); put16(32, 2); put16(34, 16);
    memcpy(&wav[36], "data", 4); put32(40, dataBytes);
    memcpy(&wav[44], samples.data(), dataBytes);
    return wav;
}

// One sound for every news (finished or asks for approval): the colour of the row tells them apart.
void PlayAttentionSound(int volume) {
    static std::vector<BYTE> tone;  // must outlive the asynchronous playback
    PlaySoundW(nullptr, nullptr, SND_PURGE);
    tone = MakeTone({{659.0, 90}, {880.0, 150}}, volume);
    PlaySoundW(reinterpret_cast<LPCWSTR>(tone.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

void ShowToast(const Session& session, Session::Attention kind) {
    auto data = TrayData();
    data.uFlags = NIF_INFO;
    data.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON | NIIF_RESPECT_QUIET_TIME;
    data.hBalloonIcon = appIcon;
    const auto head = session.name + (kind == Session::Attention::Approval ? L" pede aprovação" : L" terminou");
    const auto slash = session.folder.find_last_of(L"\\/");
    const auto folder = slash == std::wstring::npos ? session.folder : session.folder.substr(slash + 1);
    const auto body = session.agent + L" · " + folder;
    lstrcpynW(data.szInfoTitle, head.c_str(), ARRAYSIZE(data.szInfoTitle));
    lstrcpynW(data.szInfo, body.c_str(), ARRAYSIZE(data.szInfo));
    toastToken = session.mailboxToken;
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

void RaiseAttention(Session& session, Session::Attention kind) {
    if (kind == Session::Attention::Approval) LogEvent(session.name + L" pede aprovação", RGB(255, 140, 80));
    else LogEvent(session.name + L" terminou", RGB(255, 190, 70));
    if (Looking(session)) return;
    session.attention = kind;
    static ULONGLONG lastSound = 0;
    const auto now = GetTickCount64();
    if (soundOn && now - lastSound > 1200) {
        lastSound = now;
        // The pokémon of the session says it was this one (or the beep): the same single sound for any news.
        if (cryOn && Pets::GetTheme() == Pets::Theme::Pokemon) Pets::PlayCry(window, session.name, 1, soundVolume);
        else PlayAttentionSound(soundVolume);
    }
    const bool windowAway = !IsWindowVisible(window) || IsIconic(window) || GetForegroundWindow() != window;
    if (toastOn && trayAdded && windowAway) ShowToast(session, kind);
    InvalidateRect(list, nullptr, FALSE);
    UpdateAttentionUi();
}

void ClearSeen() {
    bool changed = false;
    for (auto& session : sessions) {
        if (session.attention == Session::Attention::None) continue;
        if (Looking(session) || (session.attention == Session::Attention::Approval && !session.approval)) {
            session.attention = Session::Attention::None;
            changed = true;
        }
    }
    if (changed) InvalidateRect(list, nullptr, FALSE);
    UpdateAttentionUi();
}

std::string ToUtf8(const std::wstring& text);

// Test hooks (same names as the Mac app): MITERMINAL_NO_DELIVERY=1 keeps messages queued;
// MITERMINAL_DEBUG_LOG=<file> gets one line per state change of each session.
bool DeliveryDisabled() {
    static const bool disabled = GetEnvironmentVariableW(L"MITERMINAL_NO_DELIVERY", nullptr, 0) > 0;
    return disabled;
}

void DebugLog(Session& session, TerminalActivity activity) {
    static const std::wstring path = [] {
        wchar_t value[MAX_PATH]{};
        return GetEnvironmentVariableW(L"MITERMINAL_DEBUG_LOG", value, ARRAYSIZE(value)) ? std::wstring(value) : std::wstring{};
    }();
    if (path.empty()) return;
    static const wchar_t* names[] = {L"iniciando", L"em atividade", L"aguardando", L"quieta", L"encerrada"};
    static const wchar_t* news[] = {L"-", L"terminou", L"aprovacao"};
    const auto state = std::wstring(names[static_cast<int>(activity)]) + L" aprovacao=" + (session.approval ? L"sim" : L"nao") +
                       L" novidade=" + news[static_cast<int>(session.attention)] + L" fila=" + std::to_wstring(session.pending);
    if (state == session.lastDebug) return;
    session.lastDebug = state;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t stamp[32]{};
    swprintf_s(stamp, L"%02d:%02d:%02d.%03d ", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
    const auto line = ToUtf8(stamp + session.name + L" (" + session.agent + L") " + state + L"\r\n");
    const auto file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    CloseHandle(file);
}

// Called every tick for each session with the activity just read.
void WatchForNews(Session& session, TerminalActivity activity) {
    const auto now = GetTickCount64();
    if (session.terminal->LastUserInput()) session.engaged = true;
    session.approvalTicks = activity != TerminalActivity::Ended && session.terminal->NeedsApproval() ? session.approvalTicks + 1 : 0;
    const bool asking = session.approvalTicks >= 2;  // two ticks in a row: ignore a passing screen
    if (asking && !session.approval) RaiseAttention(session, Session::Attention::Approval);
    session.approval = asking;
    if (activity == TerminalActivity::Running) {
        if (!session.runningSince) session.runningSince = now;
    } else if (activity == TerminalActivity::Waiting || activity == TerminalActivity::Ended) {
        if (activity == TerminalActivity::Waiting && !asking && session.seenPrompt && session.engaged && session.runningSince) {
            const auto elapsed = now - session.runningSince;
            session.responseTotalMs += elapsed;
            ++session.responsesMeasured;
            if (elapsed >= 3000) RaiseAttention(session, Session::Attention::Finished);
        }
        if (activity == TerminalActivity::Waiting) session.seenPrompt = true;
        session.runningSince = 0;
    }
}

void ResizeCurrent() {
    if (auto session = Current()) {
        const auto [rows, columns] = TerminalSize();
        session->terminal->Resize(rows, columns);
    }
}

// Runs only for a session with pending messages. Two steps: type the text when the field is provably
// free, then press Enter once the user is still idle. The user's own input always wins.
void Deliver(Session& session) {
    constexpr ULONGLONG SettleTime = 250;
    auto& terminal = *session.terminal;
    if (session.staged) {
        auto staged = std::move(*session.staged);
        session.staged.reset();
        if (GetTickCount64() - staged.at < SettleTime) {
            session.staged = std::move(staged);
            return;
        }
        if (terminal.SafeToSubmit(staged.at)) {
            terminal.InjectEnter();
            mailbox->MarkDelivered(session.mailboxToken, staged.ids);
            LogEvent(L"Mensagem entregue a " + session.name, RGB(84, 208, 230));
        } else {
            // The text is already in the field: leave it for the user and never type it again.
            mailbox->MarkStaged(session.mailboxToken, staged.ids);
        }
        return;
    }
    if (!terminal.ReadyForDelivery()) return;
    // Text typed earlier without Enter: if the field is empty again, either the user sent it
    // (it is in the transcript) or erased it (then it goes back to the queue).
    if (const auto left = mailbox->StagedIds(session.mailboxToken); !left.empty()) {
        bool sent = true;
        for (const auto id : left)
            sent = sent && terminal.ScreenContains((L"[id " + std::to_wstring(id) + L" de ").c_str());
        if (sent) { mailbox->MarkDelivered(session.mailboxToken, left); LogEvent(L"Mensagem entregue a " + session.name, RGB(84, 208, 230)); }
        else mailbox->Unstage(session.mailboxToken, left);
        return;
    }
    auto batch = mailbox->NextDelivery(session.mailboxToken);
    if (!batch) return;
    terminal.Inject(batch->text.c_str());
    session.engaged = true;
    session.staged = Session::Staged{std::move(batch->ids), GetTickCount64()};
}

void DarkTitleBar(HWND handle) {
    const BOOL dark = TRUE;
    const COLORREF caption = RGB(12, 14, 15), text = TerminalForeground, border = RGB(53, 67, 58);
    DwmSetWindowAttribute(handle, 20, &dark, sizeof(dark));
    DwmSetWindowAttribute(handle, 35, &caption, sizeof(caption));
    DwmSetWindowAttribute(handle, 36, &text, sizeof(text));
    DwmSetWindowAttribute(handle, 34, &border, sizeof(border));
}

// MiTerminal's own popup (replaces the grey Windows message box): dark, same buttons as the main window.
struct BoxState {
    std::vector<std::wstring> buttons;
    int result = -1, focus = 0;
    std::vector<HWND> controls;
    HWND body = nullptr;
    HBRUSH brush = nullptr;
    std::vector<HWND> edits;
    std::vector<std::pair<std::wstring, std::wstring>>* fields = nullptr;
    std::vector<std::pair<std::wstring, bool>>* checks = nullptr;
    int* volume = nullptr;
    HWND volumeLabel = nullptr;
    void (*preview)(int) = nullptr;
};

LRESULT CALLBACK BoxProc(HWND handle, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<BoxState*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
    switch (message) {
        case WM_COMMAND:
            if (state && state->checks && LOWORD(wParam) >= 2000) {
                auto& entry = (*state->checks)[LOWORD(wParam) - 2000];
                entry.second = !entry.second;
                InvalidateRect(reinterpret_cast<HWND>(lParam), nullptr, FALSE);
                return 0;
            }
            if (state && LOWORD(wParam) >= 1000) {
                state->result = LOWORD(wParam) - 1000;
                DestroyWindow(handle);
                return 0;
            }
            break;
        case WM_HSCROLL:
            if (state && state->volume) {
                *state->volume = static_cast<int>(SendMessageW(reinterpret_cast<HWND>(lParam), TBM_GETPOS, 0, 0));
                const auto text = L"Volume do som: " + std::to_wstring(*state->volume) + L"%";
                SetWindowTextW(state->volumeLabel, text.c_str());
                if (LOWORD(wParam) == TB_ENDTRACK && state->preview) state->preview(*state->volume);
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(handle);
            return 0;
        case WM_DESTROY:
            // The edits still exist here: keep what was typed.
            if (state && state->fields)
                for (size_t index = 0; index < state->edits.size(); ++index) {
                    wchar_t value[1024]{};
                    GetWindowTextW(state->edits[index], value, ARRAYSIZE(value));
                    (*state->fields)[index].second = value;
                }
            break;
        case WM_ERASEBKGND: {
            RECT area{};
            GetClientRect(handle, &area);
            FillRect(reinterpret_cast<HDC>(wParam), &area, state->brush);
            return 1;
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC: {
            const auto dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, TerminalForeground);
            SetBkColor(dc, WindowBackground);
            return reinterpret_cast<LRESULT>(state->brush);
        }
        case WM_DRAWITEM: {
            const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
            if (item.CtlID >= 2000) {
                const auto& entry = (*state->checks)[item.CtlID - 2000];
                const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
                SetDCBrushColor(item.hDC, WindowBackground);
                FillRect(item.hDC, &item.rcItem, brush);
                const RECT box{item.rcItem.left, item.rcItem.top + 4, item.rcItem.left + 18, item.rcItem.top + 22};
                SetDCBrushColor(item.hDC, RGB(28, 37, 31));
                FillRect(item.hDC, &box, brush);
                SetDCBrushColor(item.hDC, RGB(72, 134, 96));
                FrameRect(item.hDC, &box, brush);
                if (entry.second) {
                    const auto pen = CreatePen(PS_SOLID, 2, TerminalCursor);
                    const auto old = SelectObject(item.hDC, pen);
                    MoveToEx(item.hDC, box.left + 4, box.top + 9, nullptr);
                    LineTo(item.hDC, box.left + 8, box.top + 13);
                    LineTo(item.hDC, box.left + 14, box.top + 5);
                    SelectObject(item.hDC, old);
                    DeleteObject(pen);
                }
                SetBkMode(item.hDC, TRANSPARENT);
                SetTextColor(item.hDC, TerminalForeground);
                const auto font = SelectObject(item.hDC, smallFont);
                RECT label{item.rcItem.left + 28, item.rcItem.top, item.rcItem.right, item.rcItem.bottom};
                DrawTextW(item.hDC, entry.first.c_str(), -1, &label, DT_WORDBREAK | DT_NOPREFIX);
                SelectObject(item.hDC, font);
                return TRUE;
            }
            const int index = static_cast<int>(item.CtlID) - 1000;
            const bool primary = index == 0, focused = state && state->focus == index;
            const bool pressed = (item.itemState & ODS_SELECTED) != 0;
            const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
            SetDCBrushColor(item.hDC, pressed ? RGB(46, 68, 55) : primary ? RGB(36, 56, 44) : RGB(28, 37, 31));
            FillRect(item.hDC, &item.rcItem, brush);
            SetDCBrushColor(item.hDC, focused || primary ? RGB(72, 134, 96) : RGB(53, 67, 58));
            FrameRect(item.hDC, &item.rcItem, brush);
            SetBkMode(item.hDC, TRANSPARENT);
            SetTextColor(item.hDC, primary ? TerminalCursor : TerminalForeground);
            const auto old = SelectObject(item.hDC, uiFont);
            auto area = item.rcItem;
            DrawTextW(item.hDC, state->buttons[index].c_str(), -1, &area,
                      DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
            SelectObject(item.hDC, old);
            return TRUE;
        }
    }
    return DefWindowProcW(handle, message, wParam, lParam);
}

// Returns the index of the clicked button, or -1 when closed with Esc / the X.
int StyledBox(const std::wstring& title, const std::wstring& text, std::vector<std::wstring> buttons,
              std::vector<std::pair<std::wstring, std::wstring>>* fields = nullptr,
              std::vector<std::pair<std::wstring, bool>>* checks = nullptr, int* volume = nullptr,
              void (*preview)(int) = nullptr) {
    static bool registered = false;
    const auto instance = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSW cls{};
        cls.lpfnWndProc = BoxProc;
        cls.hInstance = instance;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hIcon = appIcon;
        cls.lpszClassName = L"MiTerminal.Box";
        RegisterClassW(&cls);
        registered = true;
    }
    BoxState state;
    state.buttons = std::move(buttons);
    state.fields = fields;
    state.checks = checks;
    state.volume = volume;
    state.preview = preview;
    state.brush = CreateSolidBrush(WindowBackground);

    // Measure the text to size the popup: wide enough for the buttons, tall enough for the text (scrolls past 340 px).
    const auto dc = GetDC(window);
    const auto old = SelectObject(dc, uiFont);
    int buttonsWidth = 0;
    for (const auto& label : state.buttons) {
        SIZE size{};
        GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &size);
        buttonsWidth += size.cx + 40 + 10;
    }
    const int clientWidth = std::clamp(std::max(fields || checks ? 520 : 420, buttonsWidth + 48), 420, 900);
    RECT measure{0, 0, clientWidth - 48, 0};
    DrawTextW(dc, text.c_str(), -1, &measure, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, old);
    ReleaseDC(window, dc);
    const bool scrolls = measure.bottom > 340;
    const int textHeight = std::min<int>(340, measure.bottom) + 6;
    const int fieldCount = fields ? static_cast<int>(fields->size()) : 0;
    const int checkCount = checks ? static_cast<int>(checks->size()) : 0;
    const int clientHeight = 22 + textHeight + fieldCount * 66 + checkCount * 46 + (volume ? 64 : 0) + 22 + 34 + 20;

    RECT frame{0, 0, clientWidth, clientHeight};
    constexpr DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&frame, style, FALSE, WS_EX_DLGMODALFRAME);
    RECT owner{};
    GetWindowRect(IsWindowVisible(window) && !IsIconic(window) ? window : GetDesktopWindow(), &owner);
    const int width = frame.right - frame.left, height = frame.bottom - frame.top;
    const auto handle = CreateWindowExW(WS_EX_DLGMODALFRAME, L"MiTerminal.Box", title.c_str(), style,
                                        owner.left + (owner.right - owner.left - width) / 2,
                                        owner.top + (owner.bottom - owner.top - height) / 3, width, height,
                                        window, nullptr, instance, nullptr);
    if (!handle) { DeleteObject(state.brush); return -1; }
    SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
    DarkTitleBar(handle);
    if (appIconSmall) SendMessageW(handle, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(appIconSmall));
    state.body = CreateWindowExW(0, L"EDIT", text.c_str(),
                                 WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | (scrolls ? WS_VSCROLL : 0),
                                 24, 22, clientWidth - 48, textHeight, handle, nullptr, instance, nullptr);
    SendMessageW(state.body, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);
    for (int index = 0; index < fieldCount; ++index) {
        const int top = 22 + textHeight + 12 + index * 66;
        const auto label = CreateWindowExW(0, L"STATIC", (*fields)[index].first.c_str(), WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                                           24, top, clientWidth - 48, 20, handle, nullptr, instance, nullptr);
        SendMessageW(label, WM_SETFONT, reinterpret_cast<WPARAM>(smallFont), TRUE);
        const auto edit = CreateWindowExW(0, L"EDIT", (*fields)[index].second.c_str(),
                                          WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL,
                                          24, top + 22, clientWidth - 48, 26, handle, nullptr, instance, nullptr);
        SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);
        SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(6, 6));
        state.edits.push_back(edit);
    }
    for (int index = 0; index < checkCount; ++index) {
        const int top = 22 + textHeight + 12 + fieldCount * 66 + index * 46;
        CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP, 24, top, clientWidth - 48, 40, handle,
                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(2000 + index)), instance, nullptr);
    }
    if (volume) {
        const int top = 22 + textHeight + 12 + fieldCount * 66 + checkCount * 46;
        state.volumeLabel = CreateWindowExW(0, L"STATIC", (L"Volume do som: " + std::to_wstring(*volume) + L"%").c_str(),
                                            WS_CHILD | WS_VISIBLE | SS_NOPREFIX, 24, top, clientWidth - 48, 20, handle, nullptr, instance, nullptr);
        SendMessageW(state.volumeLabel, WM_SETFONT, reinterpret_cast<WPARAM>(smallFont), TRUE);
        const auto slider = CreateWindowExW(0, TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_NOTICKS | TBS_HORZ,
                                            20, top + 22, clientWidth - 40, 28, handle, nullptr, instance, nullptr);
        SendMessageW(slider, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
        SendMessageW(slider, TBM_SETPAGESIZE, 0, 10);
        SendMessageW(slider, TBM_SETPOS, TRUE, *volume);
    }
    int x = clientWidth - 24;
    for (int index = static_cast<int>(state.buttons.size()) - 1; index >= 0; --index) {
        const auto dcw = GetDC(handle);
        const auto oldFont = SelectObject(dcw, uiFont);
        SIZE size{};
        GetTextExtentPoint32W(dcw, state.buttons[index].c_str(), static_cast<int>(state.buttons[index].size()), &size);
        SelectObject(dcw, oldFont);
        ReleaseDC(handle, dcw);
        const int buttonWidth = size.cx + 40;
        x -= buttonWidth;
        state.controls.push_back(CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                                                 x, clientHeight - 20 - 34, buttonWidth, 34, handle,
                                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(1000 + index)), instance, nullptr));
        x -= 10;
    }
    std::ranges::reverse(state.controls);
    ShowWindow(handle, SW_SHOW);
    EnableWindow(window, FALSE);
    SetForegroundWindow(handle);
    if (!state.edits.empty()) SetFocus(state.edits.front());

    MSG message{};
    while (IsWindow(handle) && GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (message.message == WM_KEYDOWN && GetAncestor(message.hwnd, GA_ROOT) == handle) {
            const int count = static_cast<int>(state.buttons.size());
            if (message.wParam == VK_ESCAPE) { DestroyWindow(handle); break; }
            if (message.wParam == VK_RETURN) { state.result = state.focus; DestroyWindow(handle); break; }
            const bool typing = std::ranges::find(state.edits, message.hwnd) != state.edits.end();
            if (typing && message.wParam == VK_TAB) {
                const auto next = message.hwnd == state.edits.back() ? state.edits.front() : state.edits[std::ranges::find(state.edits, message.hwnd) - state.edits.begin() + 1];
                SetFocus(next);
                continue;
            }
            if (!typing && (message.wParam == VK_TAB || message.wParam == VK_LEFT || message.wParam == VK_RIGHT)) {
                const bool back = message.wParam == VK_LEFT || (message.wParam == VK_TAB && GetKeyState(VK_SHIFT) < 0);
                state.focus = (state.focus + (back ? count - 1 : 1)) % count;
                for (const auto control : state.controls) InvalidateRect(control, nullptr, FALSE);
                continue;
            }
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    EnableWindow(window, TRUE);
    SetForegroundWindow(window);
    if (IsWindow(handle)) DestroyWindow(handle);
    DeleteObject(state.brush);
    return state.result;
}

// Extra command-line arguments added every time an AI starts; kept in HKCU\\Software\\MiTerminal.
std::wstring LaunchOption(bool codex) {
    const wchar_t* name = codex ? L"ArgsCodex" : L"ArgsClaude";
    wchar_t value[1024]{};
    DWORD size = sizeof(value) - sizeof(wchar_t);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\MiTerminal", name, RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS)
        return value;
    return codex ? L"" : L"--chrome";  // first run: Claude Code opens with the Chrome integration
}

void SaveLaunchOption(bool codex, const std::wstring& value) {
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\MiTerminal", codex ? L"ArgsCodex" : L"ArgsClaude", REG_SZ,
                    value.c_str(), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}

void ApplyZoom(int size);
void StartSession(bool codex, bool resume, std::wstring chosen, std::wstring resumeId, std::wstring wantedName);

constexpr wchar_t SettingsKey[] = L"Software\\MiTerminal";
constexpr const wchar_t* ColorKeys[] = {L"AppearanceBackground", L"AppearancePanels", L"AppearanceText", L"AppearanceAccent"};
constexpr std::array<COLORREF, 4> ClassicColors{RGB(12, 14, 15), RGB(24, 29, 26), RGB(222, 230, 224), RGB(143, 236, 183)};
constexpr std::array<COLORREF, 4> CopperColors{RGB(19, 18, 17), RGB(28, 25, 23), RGB(241, 232, 223), RGB(237, 162, 127)};

void SaveLayout() {
    const DWORD width = preferredSidebarWidth, right = sidebarRight;
    RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"LayoutSidebarWidth", REG_DWORD, &width, sizeof(width));
    RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"LayoutSidebarRight", REG_DWORD, &right, sizeof(right));
    RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"CustomLayout", REG_BINARY, &customLayout, sizeof(customLayout));
    RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"HomeCardLayout", REG_BINARY, &homeCardLayout, sizeof(homeCardLayout));
    RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"HomeCustomCards", REG_BINARY, &customCards, sizeof(customCards));
}

void LoadLayout() {
    DWORD width = DefaultSidebarWidth, size = sizeof(width);
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"LayoutSidebarWidth", RRF_RT_REG_DWORD,
                     nullptr, &width, &size) == ERROR_SUCCESS)
        preferredSidebarWidth = std::clamp<DWORD>(width, MinimumSidebarWidth, 1600);
    DWORD right = 0;
    size = sizeof(right);
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"LayoutSidebarRight", RRF_RT_REG_DWORD,
                     nullptr, &right, &size) == ERROR_SUCCESS)
        sidebarRight = right != 0;
    LayoutData saved{};
    size = sizeof(saved);
    const auto validate = [](Placement& item) {
        const auto& r = item.bounds;
        if (r.left < 0 || r.top < 0 || r.right > LayoutScale || r.bottom > LayoutScale ||
            r.left >= r.right || r.top >= r.bottom) item.moved = 0;
    };
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"CustomLayout", RRF_RT_REG_BINARY,
                     nullptr, &saved, &size) == ERROR_SUCCESS && size == sizeof(saved) && saved.version == 1) {
        for (auto& item : saved.parts) validate(item);
        for (auto& shortcut : saved.shortcuts) {
            shortcut.name[48] = 0;
            validate(shortcut.placement);
            if (!shortcut.placement.moved || shortcut.action < 1 || shortcut.action > 7) shortcut = {};
        }
        customLayout = saved;
    }
    decltype(homeCardLayout) cards{};
    size = sizeof(cards);
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"HomeCardLayout", RRF_RT_REG_BINARY,
                     nullptr, &cards, &size) == ERROR_SUCCESS && size == sizeof(cards)) {
        for (auto& item : cards) validate(item);
        homeCardLayout = cards;
    }
    decltype(customCards) savedCards{};
    size = sizeof(savedCards);
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"HomeCustomCards", RRF_RT_REG_BINARY,
                     nullptr, &savedCards, &size) == ERROR_SUCCESS && size == sizeof(savedCards)) {
        for (auto& card : savedCards) {
            card.name[48] = 0;
            validate(card.placement);
            if (card.metric < ContextTokens || card.metric > AverageResponse || card.filter > ClaudeSessions ||
                !card.placement.moved) card = {};
        }
        customCards = savedCards;
    }
}

void ApplyLayout() {
    LayoutAll(true);
    ApplyPartVisibility();
    if (!editingLayout) {
        for (int part = HomePart; part < PartCount; ++part)
            SetWindowPos(PartWindow(part), HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        for (const auto control : shortcutWindows)
            SetWindowPos(control, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(layoutButton, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void EditLayout() {
    if (dragItem >= 0) ReleaseCapture();
    editingLayout = !editingLayout;
    if (!editingLayout) SaveLayout();
    editingHomeCards = false;
    SetWindowTextW(editHome, L"Cards da Home");
    SetWindowTextW(editAdd, L"Adicionar atalho");
    editItem = -1;
    ApplyLayout();
    SetFocus(window);
}

const wchar_t* ItemName(int item) {
    if (item >= FirstCustomCard) return customCards[item - FirstCustomCard].name;
    if (item >= FirstHomeCard) return HomeCardNames[item - FirstHomeCard];
    return item < PartCount ? PartNames[item] : customLayout.shortcuts[item - PartCount].name;
}

RECT EditorRect(int item) {
    RECT client{};
    GetClientRect(window, &client);
    const int available = std::max<LONG>(1, client.bottom - EditorBar);
    if (item >= FirstHomeCard) {
        RECT home{};
        GetClientRect(homeView, &home);
        const int width = std::max<LONG>(1, home.right);
        const int height = std::max<LONG>(1, home.bottom);
        const auto r = HomeCardRect(item - FirstHomeCard, width, height);
        return {MulDiv(r.left, client.right, width), EditorBar + MulDiv(r.top, available, height),
                MulDiv(r.right, client.right, width), EditorBar + MulDiv(r.bottom, available, height)};
    }
    auto r = PartRect(item);
    r.top = EditorBar + MulDiv(r.top, available, std::max<LONG>(1, client.bottom));
    r.bottom = EditorBar + MulDiv(r.bottom, available, std::max<LONG>(1, client.bottom));
    return r;
}

int EditorHit(POINT point) {
    if (point.y < EditorBar) return -1;
    if (editItem >= 0 && !PlacementFor(editItem).hidden) {
        const auto r = EditorRect(editItem);
        if (PtInRect(&r, point) && point.x >= r.right - 11 && point.y >= r.bottom - 11) return editItem;
    }
    int best = -1;
    long area = LONG_MAX;
    for (int item = editingHomeCards ? FirstHomeCard : 0; item < (editingHomeCards ? ItemCount : FirstHomeCard); ++item) {
        if (!ItemName(item)[0] || PlacementFor(item).hidden) continue;
        const auto r = EditorRect(item);
        const auto size = (r.right - r.left) * (r.bottom - r.top);
        if (size <= area && PtInRect(&r, point)) { best = item; area = size; }
    }
    return best;
}

bool ResizeGrip(const RECT& r, POINT point) {
    return point.x >= r.right - 11 && point.y >= r.bottom - 11;
}

void DragLayout(POINT point) {
    RECT client{};
    GetClientRect(window, &client);
    if (client.right < 1 || client.bottom <= EditorBar) return;
    auto r = dragBounds;
    const LONG dx = point.x - dragOrigin.x;
    const LONG dy = point.y - dragOrigin.y;
    if (!dx && !dy && !PlacementFor(dragItem).moved) return;
    if (dragResize) {
        const LONG minWidth = dragItem >= FirstHomeCard ? 100 : 26;
        const LONG minHeight = dragItem >= FirstHomeCard ? 64 : 21;
        r.right = std::clamp(r.right + dx, std::min(client.right, r.left + minWidth), client.right);
        r.bottom = std::clamp(r.bottom + dy, std::min(client.bottom, r.top + minHeight), client.bottom);
    } else {
        const LONG x = std::clamp(r.left + dx, 0L, std::max(0L, client.right - (r.right - r.left)));
        const LONG y = std::clamp(r.top + dy, LONG(EditorBar), std::max(LONG(EditorBar), client.bottom - (r.bottom - r.top)));
        OffsetRect(&r, x - r.left, y - r.top);
    }
    auto& item = PlacementFor(dragItem);
    item.moved = 1;
    item.bounds = {MulDiv(r.left, LayoutScale, client.right), MulDiv(r.top - EditorBar, LayoutScale, client.bottom - EditorBar),
                   MulDiv(r.right, LayoutScale, client.right), MulDiv(r.bottom - EditorBar, LayoutScale, client.bottom - EditorBar)};
    InvalidateRect(window, nullptr, FALSE);
}

void PaintLayoutEditor(HDC dc, const RECT& client) {
    const auto old = SelectObject(dc, smallFont);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, TerminalForeground);
    RECT hint{522, 0, client.right - 8, EditorBar};
    DrawTextW(dc, L"Arraste pelo corpo ou pelo canto. Clique direito para ocultar ou mostrar.", -1, &hint,
              DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    const auto paintItem = [&](int item) {
        if (!ItemName(item)[0] || PlacementFor(item).hidden) return;
        auto r = EditorRect(item);
        SetDCBrushColor(dc, item == editItem ? TerminalCursor : RGB(96, 103, 97));
        const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        FrameRect(dc, &r, brush);
        const RECT grip{r.right - 10, r.bottom - 10, r.right, r.bottom};
        FillRect(dc, &grip, brush);
        InflateRect(&r, -4, -2);
        DrawTextW(dc, ItemName(item), -1, &r, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    };
    for (int item = editingHomeCards ? FirstHomeCard : 0; item < (editingHomeCards ? ItemCount : FirstHomeCard); ++item)
        if (item != editItem) paintItem(item);
    if (editItem >= 0) paintItem(editItem);
    SelectObject(dc, old);
}

void ConfigureHomeCard(int index, POINT screen);

void EditorMenu(POINT screen) {
    POINT point = screen;
    ScreenToClient(window, &point);
    const int item = EditorHit(point);
    const auto menu = CreatePopupMenu();
    if (item >= 0) {
        AppendMenuW(menu, MF_STRING, 1, L"Ocultar este item");
        AppendMenuW(menu, MF_STRING, 2, item >= PartCount && item < FirstHomeCard ? L"Excluir atalho" : L"Restaurar posição");
        if (item >= FirstCustomCard) {
            AppendMenuW(menu, MF_STRING, 3, L"Configurar card");
            AppendMenuW(menu, MF_STRING, 4, L"Excluir card");
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    for (int index = editingHomeCards ? FirstHomeCard : 0; index < (editingHomeCards ? ItemCount : FirstHomeCard); ++index) {
        if (ItemName(index)[0] && PlacementFor(index).hidden) {
            const auto caption = L"Mostrar " + std::wstring(ItemName(index));
            AppendMenuW(menu, MF_STRING, 10 + index, caption.c_str());
        }
    }
    const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, window, nullptr);
    DestroyMenu(menu);
    if (choice == 1) PlacementFor(item).hidden = 1;
    else if (choice == 2 && item >= FirstCustomCard) {
        auto& placement = PlacementFor(item);
        const int index = item - FirstCustomCard;
        const LONG x = 250 + (index % 4) * 2450, y = 4400 + (index / 4) * 1800;
        placement = {{x, y, x + 2250, y + 1550}, 1, 0};
    }
    else if (choice == 2 && (item < PartCount || item >= FirstHomeCard)) PlacementFor(item) = {};
    else if (choice == 2) customLayout.shortcuts[item - PartCount] = {};
    else if (choice == 3 && item >= FirstCustomCard) { ConfigureHomeCard(item - FirstCustomCard, screen); return; }
    else if (choice == 4 && item >= FirstCustomCard) customCards[item - FirstCustomCard] = {};
    else if (choice >= 10) PlacementFor(choice - 10).hidden = 0;
    editItem = choice >= 10 ? int(choice) - 10 : -1;
    InvalidateRect(window, nullptr, FALSE);
}

constexpr const wchar_t* MetricNames[] = {L"Tokens de contexto", L"Mensagens pendentes", L"Tempo médio de resposta"};
constexpr const wchar_t* FilterNames[] = {L"Todas as sessões", L"Só Codex", L"Só Claude"};

void ConfigureHomeCard(int index, POINT screen) {
    auto& card = customCards[index];
    const auto menu = CreatePopupMenu();
    for (UINT i = 0; i < ARRAYSIZE(MetricNames); ++i)
        AppendMenuW(menu, MF_STRING | (card.metric == i + 1 ? MF_CHECKED : 0), i + 1, MetricNames[i]);
    const auto metric = TrackPopupMenu(menu, TPM_RETURNCMD, screen.x, screen.y, 0, window, nullptr);
    DestroyMenu(menu);
    if (!metric) return;
    std::vector<std::pair<std::wstring, std::wstring>> fields{
        {L"Nome do card", card.name[0] ? card.name : MetricNames[metric - 1]}};
    const int filter = StyledBox(L"Configurar card", L"Escolha quais sessões entram neste card. O botão salva a escolha.",
        {FilterNames[0], FilterNames[1], FilterNames[2], L"Cancelar"}, &fields);
    if (filter < 0 || filter > ClaudeSessions) return;
    auto name = fields.front().second;
    const auto start = name.find_first_not_of(L" \t");
    if (start == std::wstring::npos || name.size() > 48) {
        StyledBox(L"Configurar card", L"Use um nome de 1 a 48 caracteres.", {L"OK"});
        return;
    }
    name = name.substr(start, name.find_last_not_of(L" \t") - start + 1);
    if (!card.name[0]) {
        const LONG x = 250 + (index % 4) * 2450, y = 4400 + (index / 4) * 1800;
        card.placement = {{x, y, x + 2250, y + 1550}, 1, 0};
    }
    wcscpy_s(card.name, name.c_str());
    card.metric = metric;
    card.filter = filter;
    editItem = FirstCustomCard + index;
    InvalidateRect(window, nullptr, FALSE);
}

void AddHomeCard() {
    const auto empty = std::ranges::find_if(customCards, [](const auto& card) { return !card.name[0]; });
    if (empty == customCards.end()) {
        StyledBox(L"Novo card", L"Você pode ter até oito cards próprios. Exclua um pelo menu de clique direito.", {L"OK"});
        return;
    }
    RECT button{};
    GetWindowRect(editAdd, &button);
    ConfigureHomeCard(static_cast<int>(empty - customCards.begin()), {button.left, button.bottom});
}

void AddLayoutShortcut() {
    auto available = std::ranges::find_if(customLayout.shortcuts, [](const auto& entry) { return !entry.name[0]; });
    if (available == customLayout.shortcuts.end()) {
        StyledBox(L"Atalhos", L"Os oito espaços de atalho estão ocupados. Exclua um atalho no menu de clique direito.", {L"OK"});
        return;
    }
    constexpr const wchar_t* actions[] = {L"Abrir Home", L"Nova sessão", L"Abrir Codex", L"Abrir Claude",
                                          L"Caixa de entrada", L"Abrir pasta", L"Configurações"};
    const auto menu = CreatePopupMenu();
    for (UINT i = 0; i < ARRAYSIZE(actions); ++i) AppendMenuW(menu, MF_STRING, i + 1, actions[i]);
    RECT pos{};
    GetWindowRect(editAdd, &pos);
    const auto action = TrackPopupMenu(menu, TPM_RETURNCMD, pos.left, pos.bottom, 0, window, nullptr);
    DestroyMenu(menu);
    if (!action) return;
    std::vector<std::pair<std::wstring, std::wstring>> fields{{L"Nome do atalho", actions[action - 1]}};
    if (StyledBox(L"Novo atalho", L"Escolha um nome para o botão no layout.", {L"Criar", L"Cancelar"}, &fields) != 0) return;
    const auto& name = fields[0].second;
    if (name.empty() || name.size() > 48) {
        StyledBox(L"Novo atalho", L"Use um nome de 1 a 48 caracteres.", {L"OK"});
        return;
    }
    wcscpy_s(available->name, name.c_str());
    available->action = action;
    available->placement = {{4200, 4400, 6600, 5050}, 1, 0};
    editItem = PartCount + static_cast<int>(available - customLayout.shortcuts.begin());
    InvalidateRect(window, nullptr, FALSE);
}

void SetColors(const std::array<COLORREF, 4>& colors) {
    TerminalBackground = colors[0];
    WindowBackground = HeaderBackground = colors[0] == ClassicColors[0] ? RGB(16, 19, 18) : colors[0];
    SidebarBackground = colors[1];
    TerminalForeground = colors[2];
    TerminalCursor = colors[3];
}

void LoadAppearance() {
    auto colors = ClassicColors;
    for (size_t i = 0; i < colors.size(); ++i) {
        DWORD value = 0, size = sizeof(value);
        if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, ColorKeys[i], RRF_RT_REG_DWORD,
                         nullptr, &value, &size) == ERROR_SUCCESS && value <= 0xffffff)
            colors[i] = value;
    }
    SetColors(colors);
    DWORD characters = 0, size = sizeof(characters);
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"CharacterTheme", RRF_RT_REG_DWORD,
                     nullptr, &characters, &size) == ERROR_SUCCESS && characters < ARRAYSIZE(CharacterThemes))
        Pets::SetTheme(static_cast<Pets::Theme>(characters));
    DWORD dance = 0;
    size = sizeof(dance);
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"NeonDanceStyle", RRF_RT_REG_DWORD,
                     nullptr, &dance, &size) == ERROR_SUCCESS && dance < ARRAYSIZE(DanceStyles))
        Pets::SetDanceStyle(static_cast<Pets::DanceStyle>(dance));
}

std::wstring FormatColor(COLORREF color) {
    wchar_t text[8]{};
    swprintf_s(text, L"#%02X%02X%02X", unsigned(GetRValue(color)), unsigned(GetGValue(color)), unsigned(GetBValue(color)));
    return text;
}

std::optional<COLORREF> ParseColor(std::wstring_view text) {
    if (text.size() != 7 || text.front() != L'#') return std::nullopt;
    unsigned value = 0;
    for (const auto ch : text.substr(1)) {
        unsigned digit;
        if (ch >= L'0' && ch <= L'9') digit = ch - L'0';
        else if (ch >= L'a' && ch <= L'f') digit = ch - L'a' + 10;
        else if (ch >= L'A' && ch <= L'F') digit = ch - L'A' + 10;
        else return std::nullopt;
        value = (value << 4) | digit;
    }
    return RGB(value >> 16, value >> 8, value);
}

void ShowAppearance() {
    auto characters = Pets::GetTheme();
    auto dance = Pets::GetDanceStyle();
    std::vector<std::pair<std::wstring, std::wstring>> fields{
        {L"Fundo", FormatColor(TerminalBackground)}, {L"Painéis", FormatColor(SidebarBackground)},
        {L"Texto", FormatColor(TerminalForeground)}, {L"Destaque", FormatColor(TerminalCursor)},
        {L"Tamanho da fonte (10 a 40 px)", std::to_wstring(terminalFontSize)}};
    for (;;) {
        const auto description = std::wstring(L"Personagens: ") +
            CharacterThemes[static_cast<size_t>(characters)] +
            L". Dança do Boate Neon: " + DanceStyles[static_cast<size_t>(dance)] +
            L". Use #RRGGBB para personalizar as cores.";
        const int choice = StyledBox(L"Aparência", description,
            {L"Salvar", L"Terminal Cobre", L"Clássico", L"Personagens", L"Dança", L"Voltar"}, &fields);
        if (choice < 0 || choice == 5) return;
        if (choice == 4) {
            const int selected = StyledBox(L"Dança do Boate Neon", L"Escolha o estilo das três dançarinas.",
                {DanceStyles[0], DanceStyles[1], DanceStyles[2], L"Voltar"});
            if (selected >= 0 && static_cast<size_t>(selected) < ARRAYSIZE(DanceStyles))
                dance = static_cast<Pets::DanceStyle>(selected);
            continue;
        }
        if (choice == 3) {
            std::vector<std::wstring> choices(std::begin(CharacterThemes), std::end(CharacterThemes));
            choices.emplace_back(L"Voltar");
            const int selected = StyledBox(L"Tema dos personagens",
                L"Boate Neon dança quando a sessão trabalha e mostra um retrato enquanto aguarda.",
                std::move(choices));
            if (selected >= 0 && static_cast<size_t>(selected) < ARRAYSIZE(CharacterThemes))
                characters = static_cast<Pets::Theme>(selected);
            continue;
        }
        if (choice == 1 || choice == 2) {
            const auto& preset = choice == 1 ? CopperColors : ClassicColors;
            for (size_t i = 0; i < preset.size(); ++i) fields[i].second = FormatColor(preset[i]);
            continue;
        }
        std::array<COLORREF, 4> colors{};
        bool valid = true;
        for (size_t i = 0; i < colors.size(); ++i) {
            const auto color = ParseColor(fields[i].second);
            if (!color) { valid = false; break; }
            colors[i] = *color;
        }
        int fontSize = 0;
        const auto& font = fields.back().second;
        if (font.size() == 2 && font[0] >= L'0' && font[0] <= L'9' && font[1] >= L'0' && font[1] <= L'9')
            fontSize = 10 * (font[0] - L'0') + font[1] - L'0';
        if (!valid || fontSize < 10 || fontSize > 40) {
            StyledBox(L"Aparência", L"Use cores no formato #RRGGBB e uma fonte de 10 a 40 px.", {L"OK"});
            continue;
        }
        SetColors(colors);
        Pets::SetTheme(characters);
        Pets::SetDanceStyle(dance);
        const DWORD themeValue = static_cast<DWORD>(characters);
        RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"CharacterTheme", REG_DWORD, &themeValue, sizeof(themeValue));
        const DWORD danceValue = static_cast<DWORD>(dance);
        RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"NeonDanceStyle", REG_DWORD, &danceValue, sizeof(danceValue));
        for (size_t i = 0; i < colors.size(); ++i)
            RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, ColorKeys[i], REG_DWORD, &colors[i], sizeof(colors[i]));
        for (auto [brush, color] : {std::pair{&background, WindowBackground}, std::pair{&sidebar, SidebarBackground},
                                  std::pair{&canvas, TerminalBackground}, std::pair{&headerBrush, HeaderBackground}}) {
            const auto replacement = CreateSolidBrush(color);
            if (!replacement) continue;
            if (brush == &background) SetClassLongPtrW(window, GCLP_HBRBACKGROUND, reinterpret_cast<LONG_PTR>(replacement));
            if (*brush) DeleteObject(*brush);
            *brush = replacement;
        }
        ApplyZoom(fontSize);
        DarkTitleBar(window);
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        return;
    }
}

void ShowConnections() {
    for (;;) {
        const auto codex = FindExecutable(L"codex.exe");
        const auto claude = FindExecutable(L"claude.exe");
        const auto status = [](const std::wstring& exe) {
            return exe.empty() ? L"Cliente não encontrado" : L"Instalado · login não verificado";
        };
        const auto text = std::wstring(L"Codex (ChatGPT) · ") + status(codex) + L"\r\n\r\nClaude Code · " +
            status(claude) + L"\r\n\r\nAbra uma sessão para entrar com a sua conta no próprio cliente.";
        const int choice = StyledBox(L"Conexões", text, {L"Atualizar status", L"Abrir Codex", L"Abrir Claude", L"Voltar"});
        if (choice < 0 || choice == 3) return;
        if (choice == 0) continue;
        StartSession(choice == 1, false, {}, {}, {});
        return;
    }
}

void ShowSettings() {
    std::vector<std::pair<std::wstring, std::wstring>> fields{
        {L"Argumentos extras do Claude Code", LaunchOption(false)},
        {L"Argumentos extras do Codex", LaunchOption(true)}};
    std::vector<std::pair<std::wstring, bool>> checks{
        {L"Tocar um som quando uma sessão terminar ou pedir aprovação sem você ver", soundOn},
        {L"Usar o grito do pokémon da sessão no lugar do bip", cryOn},
        {L"Mostrar notificação do Windows quando isso acontecer com a janela fora de foco", toastOn}};
    int volume = soundVolume;
    for (;;) {
        const auto choice = StyledBox(L"Configurações",
            L"Argumentos extras abrem junto com a IA em toda sessão nova (exemplo: --chrome no Claude Code).",
            {L"Salvar", L"Cancelar", L"Aparência", L"Conexões"}, &fields, &checks, &volume, [](int level) {
                if (cryOn && Pets::GetTheme() == Pets::Theme::Pokemon)
                    Pets::PlayCry(window, Current() ? Current()->name : L"Pikachu", 1, level);
                else PlayAttentionSound(level);
            });
        if (choice == 0) break;
        if (choice == 2) ShowAppearance();
        else if (choice == 3) ShowConnections();
        else return;
    }
    SaveLaunchOption(false, fields[0].second);
    SaveLaunchOption(true, fields[1].second);
    soundVolume = volume;
    const DWORD level = static_cast<DWORD>(volume);
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\MiTerminal", L"Volume", REG_DWORD, &level, sizeof(level));
    soundOn = checks[0].second;
    cryOn = checks[1].second;
    toastOn = checks[2].second;
    const DWORD sound = soundOn, toast = toastOn, cry = cryOn;
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\MiTerminal", L"SoundCry", REG_DWORD, &cry, sizeof(cry));
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\MiTerminal", L"Sound", REG_DWORD, &sound, sizeof(sound));
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\MiTerminal", L"Toast", REG_DWORD, &toast, sizeof(toast));
}

void StartSession(bool codex, bool resume = false, std::wstring chosen = {}, std::wstring resumeId = {},
                  std::wstring wantedName = {}) {
    const std::wstring folder = chosen.empty() ? PickFolder() : chosen;
    if (folder.empty()) return;
    const auto executable = FindExecutable(codex ? L"codex.exe" : L"claude.exe");
    const std::wstring agent = codex ? L"Codex" : L"Claude";
    if (executable.empty()) {
        const auto error = L"O cliente do " + agent + L" não foi encontrado. Instale a CLI ou consulte Configurações → Conexões.";
        StyledBox(L"Paralax", error, {L"OK"});
        return;
    }
    const auto [rows, columns] = TerminalSize();
    const auto name = !wantedName.empty() && std::ranges::none_of(sessions, [&](const Session& s) { return s.name == wantedName; })
                          ? wantedName : PickName();
    std::wstring token;
    try {
        wchar_t host[32768]{};
        const auto length = GetModuleFileNameW(nullptr, host, ARRAYSIZE(host));
        if (!length || length >= ARRAYSIZE(host)) throw std::runtime_error("GetModuleFileName");
        token = mailbox->Register(name, agent);
        auto command = L"\"" + executable + L"\"" + mailbox->LaunchArguments(codex, host, token, name, resume, resumeId) +
                       (LaunchOption(codex).empty() ? std::wstring{} : L" " + LaunchOption(codex));
        auto terminal = std::make_unique<Terminal>(executable, std::move(command), folder, rows, columns);
        Session session{name, agent, folder, std::move(terminal)};
        std::array<unsigned, Pets::NeonCastSize> castUsage{};
        for (const auto& existing : sessions) ++castUsage[existing.castVariant];
        session.castVariant = static_cast<unsigned>(std::ranges::min_element(castUsage) - castUsage.begin());
        session.mailboxToken = token;
        if (codex) {
            session.codexLog = std::make_unique<CodexLog>(folder);
            if (!resumeId.empty()) session.codexLog->Pin(resumeId);
        }
        LogEvent(name + L" iniciou (" + agent + L")", RGB(143, 236, 183));
        sessions.push_back(std::move(session));
        active = static_cast<int>(sessions.size()) - 1;
        homeMode = false;
        SyncSidebar();
        Refresh();
        SetFocus(terminalView);
    } catch (const std::exception& error) {
        if (!token.empty()) mailbox->Remove(token);
        StyledBox(L"Paralax", std::wstring(error.what(), error.what() + strlen(error.what())), {L"OK"});
    }
}

// ---- Save on exit / go back to where I was. One text file, one line per session:
//   agent <TAB> name <TAB> conversation id <TAB> folder      (first line: "v1 <selected session>")
std::wstring SessionsFile() {
    const auto folder = AppFolder();
    return folder.empty() ? std::wstring{} : folder + L"\\sessoes.txt";
}

std::string ToUtf8(const std::wstring& text) {
    if (text.empty()) return {};
    std::string bytes(WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), bytes.data(), static_cast<int>(bytes.size()), nullptr, nullptr);
    return bytes;
}

std::wstring FromUtf8(const std::string& bytes) {
    if (bytes.empty()) return {};
    std::wstring text(MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(), static_cast<int>(text.size()));
    return text;
}

void SaveSessions() {
    const auto path = SessionsFile();
    if (path.empty()) return;
    std::string out = "v1 " + std::to_string(std::max(0, active)) + "\n";
    int saved = 0;
    for (const auto& session : sessions) {
        if (session.activity == TerminalActivity::Ended) continue;
        // The id lets each session reopen its own conversation, even with two in the same folder.
        const auto id = session.agent == L"Codex" ? (session.codexLog ? session.codexLog->ConversationId() : std::wstring{})
                                                   : mailbox->Conversation(session.mailboxToken);
        out += ToUtf8(session.agent + L"\t" + session.name + L"\t" + id + L"\t" + session.folder) + "\n";
        ++saved;
    }
    if (!saved) { DeleteFileW(path.c_str()); return; }
    const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, out.data(), static_cast<DWORD>(out.size()), &written, nullptr);
    CloseHandle(file);
}

// Reopens what "Sair e salvar" left. The file is consumed: a normal exit afterwards leaves nothing to restore.
void RestoreSessions() {
    const auto path = SessionsFile();
    if (path.empty()) return;
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    std::string bytes(1 << 20, '\0');
    DWORD read = 0;
    ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    bytes.resize(read);
    DeleteFileW(path.c_str());
    std::wstringstream lines(FromUtf8(bytes));
    std::wstring line;
    int selected = 0;
    bool first = true;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (first) {
            first = false;
            if (line.rfind(L"v1 ", 0) != 0) return;
            selected = _wtoi(line.c_str() + 3);
            continue;
        }
        std::vector<std::wstring> parts;
        size_t start = 0;
        for (int field = 0; field < 3; ++field) {
            const auto tab = line.find(L'\t', start);
            if (tab == std::wstring::npos) break;
            parts.push_back(line.substr(start, tab - start));
            start = tab + 1;
        }
        if (parts.size() != 3) continue;
        const auto folder = line.substr(start);
        const auto attributes = GetFileAttributesW(folder.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        StartSession(parts[0] == L"Codex", false, folder, parts[2], parts[1]);
    }
    if (!sessions.empty()) {
        active = std::clamp(selected, 0, static_cast<int>(sessions.size()) - 1);
        homeMode = true;  // the app opens on Home; a click on a card goes to the chat
        Refresh();
    }
}

void EndSession() {
    auto session = Current();
    if (!session) return;
    const auto question = L"Encerrar " + session->name + L" e os processos dessa sessão?";
    if (session->running && StyledBox(L"Encerrar sessão", question, {L"Não, voltar", L"Encerrar"}) != 1) return;
    mailbox->Remove(session->mailboxToken);
    sessions.erase(sessions.begin() + active);
    active = std::min(active, static_cast<int>(sessions.size()) - 1);
    if (sessions.empty()) homeMode = true;
    SyncSidebar();
    Refresh();
    ResizeCurrent();
    SetFocus(terminalView);
}

void Quit() {
    if (std::ranges::none_of(sessions, &Session::running) ||
        StyledBox(L"Paralax", L"Encerrar todas as sessões e sair?", {L"Não, voltar", L"Sair"}) == 1)
        DestroyWindow(window);
}

void AskToClose() {
    const bool running = std::ranges::any_of(sessions, &Session::running);
    std::vector<std::wstring> buttons;
    if (running) buttons.push_back(L"Salvar e sair");
    buttons.push_back(running ? L"Sair sem salvar" : L"Sair");
    if (trayAdded) buttons.push_back(L"Manter na bandeja");
    buttons.push_back(L"Cancelar");
    const auto choice = StyledBox(L"Fechar o Paralax?",
                                  running ? L"Sair encerra os terminais em execução. \"Salvar e sair\" guarda as sessões (IA, pasta, nome e conversa) para reabrir do mesmo ponto na próxima vez."
                                          : L"Nenhuma sessão em execução.", buttons);
    if (choice < 0) return;
    const auto& label = buttons[choice];
    if (label == L"Salvar e sair") { SaveSessions(); DestroyWindow(window); }
    else if (label == L"Sair" || label == L"Sair sem salvar") DestroyWindow(window);
    else if (label == L"Manter na bandeja") ShowWindow(window, SW_HIDE);
}

void ShowQueue() {
    if (auto session = Current())
        StyledBox(L"Fila de Msg/Int · " + session->name, mailbox->Preview(session->mailboxToken), {L"Fechar"});
}

void RefreshLayoutPanels() {
    if (editingLayout) return;
    const auto update = [](HWND target, const std::wstring& text, std::wstring& cached) {
        if (text == cached) return;
        cached = text;
        SetWindowTextW(target, cached.c_str());
    };
    if (IsWindowVisible(queuePanel)) {
        static std::wstring cached;
        const auto current = Current();
        auto text = current ? L"Fila · " + current->name + L"\r\n\r\n" + mailbox->Preview(current->mailboxToken)
                            : std::wstring(L"Fila\r\n\r\nSelecione uma sessão.");
        for (size_t offset = 0; (offset = text.find(L'\n', offset)) != std::wstring::npos; ++offset)
            if (offset == 0 || text[offset - 1] != L'\r') text.insert(offset++, 1, L'\r');
        update(queuePanel, text, cached);
    }
    if (IsWindowVisible(activityPanel)) {
        static std::wstring cached;
        std::wstring text = L"Atividade recente\r\n\r\n";
        if (homeEvents.empty()) text += L"Nenhuma atividade nesta execução.";
        for (const auto& entry : homeEvents) text += entry.text + L"\r\n";
        update(activityPanel, text, cached);
    }
}

void OpenCurrentFolder() {
    if (auto session = Current())
        ShellExecuteW(window, L"open", session->folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void SessionMenu(POINT screen) {
    POINT local = screen;
    ScreenToClient(list, &local);
    const auto hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, MAKELPARAM(local.x, local.y));
    if (HIWORD(hit) || LOWORD(hit) >= sessions.size()) return;
    active = LOWORD(hit);
    homeMode = false;
    ResizeCurrent();
    Refresh();
    const auto session = Current();
    const auto menu = CreatePopupMenu();
    if (!menu || !session) return;
    const auto queue = L"Fila de Msg/Int" + (session->pending ? L" (" + std::to_wstring(session->pending) + L")" : std::wstring{});
    AppendMenuW(menu, MF_STRING, MenuFolder, L"Abrir pasta");
    AppendMenuW(menu, MF_STRING, MenuQueue, queue.c_str());
    AppendMenuW(menu, MF_STRING, MenuResume, L"Retomar conversa aqui (nova sessão nesta pasta)…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, MenuEnd, L"Encerrar sessão");
    SetForegroundWindow(window);
    const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, window, nullptr);
    DestroyMenu(menu);
    if (choice == MenuFolder) OpenCurrentFolder();
    if (choice == MenuQueue) ShowQueue();
    if (choice == MenuResume) StartSession(session->agent == L"Codex", true, session->folder);
    if (choice == MenuEnd) EndSession();
}

void AddMenu() {
    const auto menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, CodexId, L"Codex");
    AppendMenuW(menu, MF_STRING, ClaudeId, L"Claude Code");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ResumeCodexId, L"Retomar conversa do Codex…");
    AppendMenuW(menu, MF_STRING, ResumeClaudeId, L"Retomar conversa do Claude Code…");
    RECT rect{};
    GetWindowRect(add, &rect);
    const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN, rect.left, rect.bottom, 0, window, nullptr);
    DestroyMenu(menu);
    if (choice == CodexId || choice == ClaudeId) StartSession(choice == CodexId);
    if (choice == ResumeCodexId || choice == ResumeClaudeId) StartSession(choice == ResumeCodexId, true);
}

void BuildTerminalFonts() {
    for (const auto font : terminalFonts) if (font) DeleteObject(font);
    for (const auto font : terminalFallbackFonts) if (font) DeleteObject(font);
    for (unsigned variant = 0; variant < terminalFonts.size(); ++variant) {
        terminalFonts[variant] = CreateFontW(-terminalFontSize, 0, 0, 0, variant & 1 ? FW_BOLD : FW_NORMAL,
                                             variant & 2 ? TRUE : FALSE, 0, 0, DEFAULT_CHARSET,
                                             0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
    }
    constexpr const wchar_t* fallbackFamilies[] = {L"Segoe UI Symbol", L"Segoe UI Emoji"};
    for (size_t index = 0; index < terminalFallbackFonts.size(); ++index) {
        terminalFallbackFonts[index] = CreateFontW(-terminalFontSize, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                                   0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, fallbackFamilies[index]);
    }
}

void MeasureCells() {
    const auto dc = GetDC(window);
    const auto font = SelectObject(dc, terminalFonts.front());
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    cellWidth = std::max<int>(1, metrics.tmAveCharWidth);
    cellHeight = metrics.tmHeight + 1;
    SelectObject(dc, font);
    ReleaseDC(window, dc);
}

// Ctrl + / Ctrl - / Ctrl 0 and Ctrl + wheel change the terminal text size; the choice is remembered.
void ApplyZoom(int size) {
    size = std::clamp(size, 10, 40);
    if (size == terminalFontSize) return;
    terminalFontSize = size;
    BuildTerminalFonts();
    MeasureCells();
    DWORD value = static_cast<DWORD>(size);
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\MiTerminal", L"TerminalFontSize", REG_DWORD, &value, sizeof(value));
    ResizeCurrent();
    InvalidateRect(terminalView, nullptr, FALSE);
}

// Returns the new size for a zoom shortcut, or 0 when the key is not one.
int ZoomForKey(WPARAM key) {
    if (GetKeyState(VK_CONTROL) >= 0 || GetKeyState(VK_MENU) < 0) return 0;
    if (key == VK_OEM_PLUS || key == VK_ADD) return terminalFontSize + 1;
    if (key == VK_OEM_MINUS || key == VK_SUBTRACT) return terminalFontSize - 1;
    if (key == '0' || key == VK_NUMPAD0) return 17;
    return 0;
}

void PaintTerminal(HWND view) {
    PAINTSTRUCT paint{};
    const auto dc = BeginPaint(view, &paint);
    RECT area{};
    GetClientRect(view, &area);
    const auto buffer = CreateCompatibleDC(dc);
    const auto bitmap = CreateCompatibleBitmap(dc, area.right, area.bottom);
    if (buffer && bitmap) {
        const auto original = SelectObject(buffer, bitmap);
        FillRect(buffer, &area, canvas);
        if (const auto session = Current()) {
            SelectObject(buffer, terminalFonts.front());
            const int saved = SaveDC(buffer);
            if (saved) {
                const auto [rows, columns] = TerminalSize();
                SetViewportOrgEx(buffer, TerminalPadding, TerminalPadding, nullptr);
                IntersectClipRect(buffer, 0, 0, columns * cellWidth, rows * cellHeight);
                session->terminal->Draw(buffer, cellWidth, cellHeight, GetFocus() == view,
                                        terminalFonts, terminalFallbackFonts);
                RestoreDC(buffer, saved);
            }
        }
        BitBlt(dc, 0, 0, area.right, area.bottom, buffer, 0, 0, SRCCOPY);
        SelectObject(buffer, original);
    }
    if (bitmap) DeleteObject(bitmap);
    if (buffer) DeleteDC(buffer);
    EndPaint(view, &paint);
}

VTermKey MapKey(WPARAM key) {
    switch (key) {
        case VK_RETURN: return VTERM_KEY_ENTER;
        case VK_TAB: return VTERM_KEY_TAB;
        case VK_BACK: return VTERM_KEY_BACKSPACE;
        case VK_ESCAPE: return VTERM_KEY_ESCAPE;
        case VK_UP: return VTERM_KEY_UP;
        case VK_DOWN: return VTERM_KEY_DOWN;
        case VK_LEFT: return VTERM_KEY_LEFT;
        case VK_RIGHT: return VTERM_KEY_RIGHT;
        case VK_HOME: return VTERM_KEY_HOME;
        case VK_END: return VTERM_KEY_END;
        case VK_PRIOR: return VTERM_KEY_PAGEUP;
        case VK_NEXT: return VTERM_KEY_PAGEDOWN;
        case VK_INSERT: return VTERM_KEY_INS;
        case VK_DELETE: return VTERM_KEY_DEL;
        default: break;
    }
    if (key >= VK_F1 && key <= VK_F12) return static_cast<VTermKey>(VTERM_KEY_FUNCTION(key - VK_F1 + 1));
    return VTERM_KEY_NONE;
}

void Paste(Terminal& terminal) {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        // An image or copied files: the CLIs attach whatever file path shows up in the field.
        const auto text = ClipImage::AsText(ClipImage::FromClipboard(window));
        if (!text.empty()) terminal.Paste(text.c_str());
        return;
    }
    if (!OpenClipboard(window)) return;
    if (const auto handle = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto text = static_cast<const wchar_t*>(GlobalLock(handle))) {
            terminal.Paste(text);
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
}

void Copy(const Terminal& terminal) {
    const auto text = terminal.HasSelection() ? terminal.SelectedText() : terminal.VisibleText();
    const auto bytes = (text.size() + 1) * sizeof(wchar_t);
    if (!OpenClipboard(window)) return;
    if (const auto handle = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (const auto buffer = GlobalLock(handle)) {
            memcpy(buffer, text.c_str(), bytes);
            GlobalUnlock(handle);
            EmptyClipboard();
            if (!SetClipboardData(CF_UNICODETEXT, handle)) GlobalFree(handle);
        } else {
            GlobalFree(handle);
        }
    }
    CloseClipboard();
}

enum class ClipboardAction { None, Copy, Paste };

ClipboardAction ClipboardShortcut(const Terminal& terminal, WPARAM key) {
    const bool control = GetKeyState(VK_CONTROL) < 0;
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    if (GetKeyState(VK_MENU) < 0) return ClipboardAction::None;
    if ((control && key == 'V') || (shift && key == VK_INSERT)) return ClipboardAction::Paste;
    if ((control && key == 'C' && (shift || terminal.HasSelection())) || (control && key == VK_INSERT))
        return ClipboardAction::Copy;
    return ClipboardAction::None;
}

void TerminalMenu(HWND view, LPARAM position, Terminal& terminal) {
    POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
    if (position == -1) {
        point = {12, 12};
        ClientToScreen(view, &point);
    }
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, 1, terminal.HasSelection() ? L"Copiar seleção" : L"Copiar tela");
    AppendMenuW(menu, MF_STRING | (IsClipboardFormatAvailable(CF_UNICODETEXT) || ClipImage::Available() ? MF_ENABLED : MF_GRAYED),
                2, L"Colar");
    const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, view, nullptr);
    DestroyMenu(menu);
    if (choice == 1) Copy(terminal);
    if (choice == 2) Paste(terminal);
    InvalidateRect(view, nullptr, FALSE);
}

// Files dropped on the window become paths in the field, as in any terminal; the CLI attaches images.
void DropFiles(HDROP drop) {
    std::vector<std::wstring> paths;
    const UINT count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
    for (UINT i = 0; i < count && i < 16; ++i) {
        std::wstring file(DragQueryFileW(drop, i, nullptr, 0), L'\0');
        DragQueryFileW(drop, i, file.data(), static_cast<UINT>(file.size() + 1));
        paths.push_back(file);
    }
    DragFinish(drop);
    if (const auto session = Current()) {
        const auto text = ClipImage::AsText(paths);
        if (!text.empty()) session->terminal->Paste(text.c_str());
        SetFocus(terminalView);
    }
}

LRESULT CALLBACK TerminalProc(HWND view, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_PAINT) {
        PaintTerminal(view);
        return 0;
    }
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_DROPFILES) {
        DropFiles(reinterpret_cast<HDROP>(wParam));
        return 0;
    }
    if (message == WM_LBUTTONDOWN) SetFocus(view);
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS) InvalidateRect(view, nullptr, FALSE);
    if (message == WM_CAPTURECHANGED) reportingDrag = false;
    if (const auto session = Current()) {
        auto& terminal = *session->terminal;
        if (message == WM_LBUTTONDOWN || message == WM_MOUSEMOVE || message == WM_LBUTTONUP) {
            const int row = (GET_Y_LPARAM(lParam) - TerminalPadding) / cellHeight;
            const int column = (GET_X_LPARAM(lParam) - TerminalPadding + cellWidth / 2) / cellWidth;
            const bool shift = (wParam & MK_SHIFT) != 0;
            const auto modifiers = static_cast<VTermModifier>(
                ((wParam & MK_CONTROL) ? VTERM_MOD_CTRL : 0) | (shift ? VTERM_MOD_SHIFT : 0) |
                (GetKeyState(VK_MENU) < 0 ? VTERM_MOD_ALT : 0));
            if (message == WM_LBUTTONDOWN) {
                reportingDrag = terminal.ReportsMouse() && !shift;
                SetCapture(view);
                if (reportingDrag) {
                    terminal.ClearSelection();
                    terminal.MouseMove(row, (GET_X_LPARAM(lParam) - TerminalPadding) / cellWidth, modifiers);
                    terminal.MouseButton(1, true, modifiers);
                } else {
                    terminal.BeginSelection(row, column);
                }
            } else if (GetCapture() == view) {
                if (reportingDrag) {
                    terminal.MouseMove(row, (GET_X_LPARAM(lParam) - TerminalPadding) / cellWidth, modifiers);
                    if (message == WM_LBUTTONUP) terminal.MouseButton(1, false, modifiers);
                } else {
                    terminal.ExtendSelection(row, column);
                }
                if (message == WM_LBUTTONUP) ReleaseCapture();
            } else if (message == WM_MOUSEMOVE && terminal.ReportsMouse() && !shift) {
                terminal.MouseMove(row, (GET_X_LPARAM(lParam) - TerminalPadding) / cellWidth, modifiers);
            } else {
                return 0;
            }
            InvalidateRect(view, nullptr, FALSE);
            return 0;
        }
        if (message == WM_CONTEXTMENU) {
            SetFocus(view);
            TerminalMenu(view, lParam, terminal);
            return 0;
        }
        if (message == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL)) {
            ApplyZoom(terminalFontSize + (GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? 1 : -1));
            return 0;
        }
        if (message == WM_MOUSEWHEEL) {
            const int steps = GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
            if (terminal.ReportsMouse() && !(GET_KEYSTATE_WPARAM(wParam) & MK_SHIFT)) {
                POINT position{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(view, &position);
                const auto modifiers = static_cast<VTermModifier>(
                    GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL ? VTERM_MOD_CTRL : 0);
                terminal.MouseMove((position.y - TerminalPadding) / cellHeight,
                                   (position.x - TerminalPadding) / cellWidth, modifiers);
                for (int step = 0; step < std::abs(steps); ++step)
                    terminal.MouseButton(steps > 0 ? 4 : 5, true, modifiers);
            } else {
                terminal.Scroll(steps * 3);
            }
            InvalidateRect(view, nullptr, FALSE);
            return 0;
        }
        if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) {
            if (const auto zoom = ZoomForKey(wParam)) {
                ApplyZoom(zoom);
                return 0;
            }
            const auto clipboard = ClipboardShortcut(terminal, wParam);
            if (clipboard != ClipboardAction::None) {
                if (clipboard == ClipboardAction::Paste) Paste(terminal);
                else Copy(terminal);
                InvalidateRect(view, nullptr, FALSE);
                return 0;
            }
            const bool control = GetKeyState(VK_CONTROL) < 0;
            const bool shift = GetKeyState(VK_SHIFT) < 0;
            const bool alt = GetKeyState(VK_MENU) < 0;
            const auto key = MapKey(wParam);
            if (key != VTERM_KEY_NONE && !(alt && key == VTERM_KEY_FUNCTION(4))) {
                terminal.Key(key, static_cast<VTermModifier>(
                    (control ? VTERM_MOD_CTRL : 0) | (shift ? VTERM_MOD_SHIFT : 0) | (alt ? VTERM_MOD_ALT : 0)));
                InvalidateRect(view, nullptr, FALSE);
                return 0;
            }
        }
        if (message == WM_CHAR || message == WM_SYSCHAR) {
            terminal.Character(static_cast<wchar_t>(wParam), message == WM_SYSCHAR ? VTERM_MOD_ALT : VTERM_MOD_NONE);
            InvalidateRect(view, nullptr, FALSE);
            return 0;
        }
    }
    return DefWindowProcW(view, message, wParam, lParam);
}

// ---- Home: a dashboard of every session. Cards open the chat; nothing here types into a terminal.
namespace Home {
constexpr COLORREF Back = RGB(9, 13, 15), CardBack = RGB(15, 22, 25), Line = RGB(34, 58, 64), Cyan = RGB(84, 208, 230),
                   Amber = RGB(255, 190, 70), Orange = RGB(255, 140, 80), Muted = RGB(128, 152, 160), Blue = RGB(150, 176, 210);
HFONT mono = nullptr, big = nullptr, caption = nullptr;
std::vector<std::pair<RECT, size_t>> hits;
std::vector<std::pair<RECT, size_t>> pets;
int contentHeight = 0;

void Fill(HDC dc, const RECT& rect, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void Frame(HDC dc, const RECT& r, COLORREF color) {
    Fill(dc, {r.left, r.top, r.right, r.top + 1}, color);
    Fill(dc, {r.left, r.bottom - 1, r.right, r.bottom}, color);
    Fill(dc, {r.left, r.top, r.left + 1, r.bottom}, color);
    Fill(dc, {r.right - 1, r.top, r.right, r.bottom}, color);
}

// Thin "HUD" corners over the frame.
void Brackets(HDC dc, const RECT& r, COLORREF color, int length = 10) {
    Fill(dc, {r.left, r.top, r.left + length, r.top + 2}, color);
    Fill(dc, {r.left, r.top, r.left + 2, r.top + length}, color);
    Fill(dc, {r.right - length, r.top, r.right, r.top + 2}, color);
    Fill(dc, {r.right - 2, r.top, r.right, r.top + length}, color);
    Fill(dc, {r.left, r.bottom - 2, r.left + length, r.bottom}, color);
    Fill(dc, {r.left, r.bottom - length, r.left + 2, r.bottom}, color);
    Fill(dc, {r.right - length, r.bottom - 2, r.right, r.bottom}, color);
    Fill(dc, {r.right - 2, r.bottom - length, r.right, r.bottom}, color);
}

void Text(HDC dc, HFONT font, const std::wstring& value, int x, int y, int width, COLORREF color, UINT flags = DT_LEFT) {
    if (value.empty() || width <= 0) return;
    const auto previous = SelectObject(dc, font);
    SetTextColor(dc, color);
    RECT area{x, y, x + width, y + 40};
    DrawTextW(dc, value.c_str(), static_cast<int>(value.size()), &area, flags | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, previous);
}

void Bar(HDC dc, int x, int y, int width, int height, double left, COLORREF color) {
    Fill(dc, {x, y, x + width, y + height}, RGB(28, 40, 44));
    const int filled = static_cast<int>(width * std::clamp(left, 0.0, 100.0) / 100.0);
    if (filled > 0) Fill(dc, {x, y, x + filled, y + height}, color);
}

COLORREF LeftColor(double left) { return left >= 40 ? TerminalCursor : left >= 15 ? Amber : Orange; }

std::wstring Elapsed(ULONGLONG since) {
    const auto seconds = (GetTickCount64() - since) / 1000;
    if (seconds < 60) return std::to_wstring(seconds) + L" s";
    if (seconds < 3600) return std::to_wstring(seconds / 60) + L" min";
    return std::to_wstring(seconds / 3600) + L" h " + std::to_wstring(seconds % 3600 / 60) + L" min";
}

void Tile(HDC dc, const RECT& r, const wchar_t* label, int value, COLORREF color) {
    Fill(dc, r, CardBack);
    Frame(dc, r, Line);
    Fill(dc, {r.left, r.top, r.left + 3, r.bottom}, value ? color : Line);
    Text(dc, caption, label, r.left + 14, r.top + 8, r.right - r.left - 20, Muted);
    Text(dc, big, std::to_wstring(value), r.left + 14, r.top + 26, r.right - r.left - 20, value ? color : Muted);
}

std::wstring ReadCard(const CustomCard& card) {
    long long tokens = 0;
    unsigned tokenSources = 0;
    size_t pending = 0;
    ULONGLONG elapsed = 0;
    unsigned measured = 0;
    for (const auto& session : sessions) {
        if (card.filter == CodexSessions && session.agent != L"Codex") continue;
        if (card.filter == ClaudeSessions && session.agent != L"Claude") continue;
        if (session.usage.contextTokens >= 0) {
            tokens += session.usage.contextTokens;
            ++tokenSources;
        }
        pending += session.pending;
        elapsed += session.responseTotalMs;
        measured += session.responsesMeasured;
    }
    switch (card.metric) {
        case ContextTokens: return tokenSources ? Tokens(tokens) : L"—";
        case PendingMessages: return std::to_wstring(pending);
        case AverageResponse: {
            if (!measured) return L"—";
            const auto tenths = static_cast<ULONGLONG>(std::round(elapsed / (100.0 * measured)));
            return std::to_wstring(tenths / 10) + L"," + std::to_wstring(tenths % 10) + L" s";
        }
        default: return L"—";
    }
}

void PaintCustomCard(HDC dc, const RECT& r, const CustomCard& card) {
    Fill(dc, r, CardBack);
    Frame(dc, r, Line);
    Fill(dc, {r.left, r.top, r.left + 3, r.bottom}, TerminalCursor);
    const int width = r.right - r.left - 20;
    const auto value = ReadCard(card);
    const bool large = r.bottom - r.top >= 78 && width >= 125 && value.size() < 8;
    Text(dc, caption, card.name, r.left + 12, r.top + 6, width, Muted);
    Text(dc, large ? big : titleFont, value, r.left + 12, r.top + 22, width, TerminalCursor);
    const auto label = std::wstring(MetricNames[card.metric - 1]) + L" · " + FilterNames[card.filter];
    if (r.bottom - r.top >= (large ? 77 : 60))
        Text(dc, mono, label, r.left + 12, r.top + (large ? 59 : 44), width, Muted);
}

void LimitPanel(HDC dc, const RECT& r, const wchar_t* agent, bool codex) {
    Fill(dc, r, CardBack);
    Frame(dc, r, Line);
    Pets::DrawLogo(dc, codex, r.left + 12, r.top + 10, 16);
    Text(dc, caption, std::wstring(agent) + L"  ·  LIMITES DA CONTA", r.left + 36, r.top + 11, r.right - r.left - 48, Muted);
    const Usage* source = nullptr;
    for (const auto& session : sessions)
        if ((session.agent == L"Codex") == codex && (session.usage.fiveLeft >= 0 || session.usage.weekLeft >= 0)) { source = &session.usage; break; }
    if (!source) {
        Text(dc, mono, L"sem dado ainda", r.left + 14, r.top + 36, r.right - r.left - 28, Muted);
        return;
    }
    const auto row = [&](int y, const wchar_t* label, double left, const std::wstring& reset) {
        Text(dc, mono, label, r.left + 14, y, 30, Muted);
        const int barWidth = std::max(40, std::min(150, static_cast<int>(r.right - r.left) / 3));
        Bar(dc, r.left + 46, y + 6, barWidth, 6, left, LeftColor(left));
        const auto percent = left < 0 ? std::wstring(L"--") : std::to_wstring(static_cast<int>(left + 0.5)) + L"%";
        Text(dc, mono, percent, r.left + 54 + barWidth, y, 44, TerminalForeground);
        const auto when = left < 0 || reset.empty() ? std::wstring{} : reset == L"renovado" ? L"janela renovada" : L"reinicia " + reset;
        Text(dc, mono, when, r.left + 100 + barWidth, y, r.right - (r.left + 108 + barWidth), Muted);
    };
    row(r.top + 32, L"5H", source->fiveLeft, source->fiveReset);
    row(r.top + 52, L"7D", source->weekLeft, source->weekReset);
}

void Card(HDC dc, const RECT& r, size_t index, bool animate) {
    const auto& session = sessions[index];
    const bool working = session.activity == TerminalActivity::Running || session.activity == TerminalActivity::Starting;
    const auto news = session.attention;
    COLORREF frame = Line, state = Muted;
    std::wstring label = L"Sem saída recente";
    switch (session.activity) {
        case TerminalActivity::Starting: label = L"Iniciando"; state = RGB(143, 191, 245); break;
        case TerminalActivity::Running: label = L"Em atividade"; state = Cyan; break;
        case TerminalActivity::Waiting: label = L"Aguardando interação"; state = RGB(243, 201, 124); break;
        case TerminalActivity::Quiet: break;
        case TerminalActivity::Ended: label = session.subprocesses ? L"Tarefas ativas" : L"Encerrada"; break;
    }
    if (working) frame = RGB(40, 98, 110);
    if (session.approval || news == Session::Attention::Approval) { label = L"Pede aprovação"; state = RGB(255, 160, 100); frame = Orange; }
    else if (news == Session::Attention::Finished) { label = L"Terminou · não visto"; state = RGB(255, 205, 100); frame = Amber; }
    Fill(dc, r, news == Session::Attention::Finished ? RGB(34, 29, 14) : news == Session::Attention::Approval ? RGB(38, 24, 15) : CardBack);
    Frame(dc, r, frame);
    Brackets(dc, r, frame == Line ? RGB(60, 104, 112) : frame);
    const int width = r.right - r.left;
    Pets::DrawLogo(dc, session.agent == L"Codex", r.left + 14, r.top + 12, 18);
    Text(dc, uiFont, session.name, r.left + 40, r.top + 10, width - 40 - PetSlot - 20, TerminalForeground);
    auto trimmed = session.folder;
    while (trimmed.size() > 3 && (trimmed.back() == L'\\' || trimmed.back() == L'/')) trimmed.pop_back();
    const auto slash = trimmed.find_last_of(L"\\/");
    Text(dc, smallFont, slash == std::wstring::npos ? trimmed : trimmed.substr(slash + 1), r.left + 40, r.top + 32, width - 40 - PetSlot - 20, Blue);
    const RECT petArea{r.right - PetSlot - 12, r.top + 8, r.right - 12, r.top + 8 + PetSlot};
    const auto tick = GetTickCount64();
    Pets::Draw(dc, session.name, petArea.left, petArea.top, PetSlot, working, tick,
               news != Session::Attention::None, session.castVariant, tick - session.activitySince);
    if (animate && (working || Pets::GetTheme() == Pets::Theme::Neon)) pets.push_back({petArea, index});
    const RECT dot{r.left + 15, r.top + 58, r.left + 21, r.top + 64};
    Fill(dc, dot, state);
    Text(dc, smallFont, label, r.left + 27, r.top + 52, width - 27 - PetSlot - 20, state);
    const auto& u = session.usage;
    if (u.contextLeft >= 0) {
        Text(dc, mono, L"CTX", r.left + 14, r.top + 78, 30, Muted);
        const int barWidth = width - 14 - 46 - 56;
        Bar(dc, r.left + 46, r.top + 84, barWidth, 5, u.contextLeft, LeftColor(u.contextLeft));
        Text(dc, mono, std::to_wstring(static_cast<int>(u.contextLeft + 0.5)) + L"%", r.left + 52 + barWidth, r.top + 78, 46, TerminalForeground);
    }
    if (session.terminal) {
        const auto& lines = session.terminal->PreviewLines(3);
        for (size_t i = 0; i < lines.size(); ++i)
            Text(dc, mono, lines[i], r.left + 14, r.top + 100 + static_cast<int>(i) * 16, width - 28, RGB(150, 168, 160));
    }
    std::wstring footer = L"há " + Elapsed(session.activitySince);
    if (session.subprocesses) footer += L"  ·  " + std::to_wstring(session.subprocesses) + (session.subprocesses == 1 ? L" tarefa" : L" tarefas");
    if (session.pending) footer += L"  ·  fila " + std::to_wstring(session.pending);
    Text(dc, smallFont, footer, r.left + 14, r.bottom - 24, width - 28, Muted);
}

void Paint(HDC dc, int width, int height, int scroll, bool animate) {
    hits.clear();
    pets.clear();
    RECT all{0, 0, width, height};
    Fill(dc, all, Back);
    constexpr int Pad = 20, Gap = 12, CardHeight = 178, CardMin = 320, TimelineWidth = 310;
    const bool timeline = width >= 1060;
    const int contentWidth = width - 2 * Pad - (timeline ? TimelineWidth + Gap : 0);
    int y = 16 - scroll;
    Text(dc, caption, L"PAINEL  ·  VISÃO GERAL", Pad, y, contentWidth, Cyan);
    Fill(dc, {Pad, y + 20, Pad + contentWidth, y + 21}, Line);
    int working = 0, waiting = 0, approval = 0, unseen = 0;
    for (const auto& session : sessions) {
        const bool work = session.activity == TerminalActivity::Running || session.activity == TerminalActivity::Starting;
        const bool ask = session.approval || session.attention == Session::Attention::Approval;
        working += work;
        approval += ask;
        waiting += session.activity == TerminalActivity::Waiting && !ask;
        unseen += session.attention != Session::Attention::None;
    }
    const wchar_t* labels[] = {L"TRABALHANDO", L"AGUARDANDO", L"PEDE APROVAÇÃO", L"NÃO VISTOS"};
    const int values[] = {working, waiting, approval, unseen};
    const COLORREF colors[] = {Cyan, RGB(243, 201, 124), Orange, Amber};
    LONG cardsBottom = 48;
    for (int index = 0; index < HomeCardCount + CustomCardLimit; ++index) {
        const int item = FirstHomeCard + index;
        if (!ItemName(item)[0] || PlacementFor(item).hidden) continue;
        cardsBottom = std::max(cardsBottom, HomeCardRect(index, width, height).bottom);
    }
    y = cardsBottom - scroll + 22;
    Text(dc, caption, L"SESSÕES", Pad, y, 200, Cyan);
    Fill(dc, {Pad + 70, y + 8, Pad + contentWidth, y + 9}, Line);
    y += 24;
    if (sessions.empty()) {
        Text(dc, uiFont, L"Nenhuma sessão aberta. Use \"+ Nova sessão\" para começar.", Pad, y + 8, contentWidth, Muted);
        y += 40;
    } else {
        const int columns = std::max(1, (contentWidth + Gap) / (CardMin + Gap));
        const int cardWidth = (contentWidth - (columns - 1) * Gap) / columns;
        for (size_t i = 0; i < sessions.size(); ++i) {
            const int column = static_cast<int>(i) % columns, row = static_cast<int>(i) / columns;
            const RECT rect{Pad + column * (cardWidth + Gap), y + row * (CardHeight + Gap),
                            Pad + column * (cardWidth + Gap) + cardWidth, y + row * (CardHeight + Gap) + CardHeight};
            Card(dc, rect, i, animate);
            hits.push_back({rect, i});
        }
        y += (static_cast<int>(sessions.size() + columns - 1) / columns) * (CardHeight + Gap);
    }
    contentHeight = y + scroll + Pad;
    if (timeline) {
        const int x = width - Pad - TimelineWidth;
        const RECT panel{x, 16, x + TimelineWidth, std::max(120, height - Pad)};
        Fill(dc, panel, CardBack);
        Frame(dc, panel, Line);
        Text(dc, caption, L"ATIVIDADE RECENTE", x + 14, 28, TimelineWidth - 28, Cyan);
        Fill(dc, {x + 14, 48, x + TimelineWidth - 14, 49}, Line);
        int row = 58;
        if (homeEvents.empty())
            Text(dc, smallFont, L"Nada aconteceu ainda.", x + 14, row, TimelineWidth - 28, Muted);
        for (const auto& event : homeEvents) {
            if (row + 20 > panel.bottom - 8) break;
            wchar_t stamp[8]{};
            swprintf_s(stamp, L"%02d:%02d", event.at.wHour, event.at.wMinute);
            Fill(dc, {x + 14, row + 7, x + 19, row + 12}, event.color);
            Text(dc, mono, stamp, x + 26, row, 46, Muted);
            Text(dc, smallFont, event.text, x + 76, row, TimelineWidth - 76 - 12, TerminalForeground);
            row += 24;
        }
    }
    for (int index = 0; index < HomeCardCount + CustomCardLimit; ++index) {
        const int item = FirstHomeCard + index;
        if (!ItemName(item)[0] || PlacementFor(item).hidden) continue;
        auto rect = HomeCardRect(index, width, height);
        OffsetRect(&rect, 0, -scroll);
        if (rect.bottom <= 0 || rect.top >= height) continue;
        const auto state = SaveDC(dc);
        IntersectClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
        if (index < 4) Tile(dc, rect, labels[index], values[index], colors[index]);
        else if (index < HomeCardCount) LimitPanel(dc, rect, index == 4 ? L"CLAUDE" : L"CODEX", index == 5);
        else PaintCustomCard(dc, rect, customCards[index - HomeCardCount]);
        RestoreDC(dc, state);
    }
}
}  // namespace Home

void ShowChat(size_t index) {
    active = static_cast<int>(index);
    homeMode = false;
    ResizeCurrent();
    Refresh();
    SetFocus(terminalView);
    ClearSeen();
}

void ShowHome() {
    homeMode = true;
    homeScroll = 0;
    Refresh();
    SetFocus(homeView);
}

int HomeHit(POINT point) {
    for (const auto& [rect, index] : Home::hits)
        if (PtInRect(&rect, point)) return static_cast<int>(index);
    return -1;
}

LRESULT CALLBACK HomeProc(HWND view, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(view, &paint);
            RECT area{};
            GetClientRect(view, &area);
            homeScroll = std::clamp(homeScroll, 0, std::max(0, Home::contentHeight - static_cast<int>(area.bottom)));
            const auto buffer = CreateCompatibleDC(dc);
            const auto bitmap = CreateCompatibleBitmap(dc, area.right, area.bottom);
            if (buffer && bitmap) {
                const auto original = SelectObject(buffer, bitmap);
                SetBkMode(buffer, TRANSPARENT);
                Home::Paint(buffer, area.right, area.bottom, homeScroll, true);
                BitBlt(dc, paint.rcPaint.left, paint.rcPaint.top, paint.rcPaint.right - paint.rcPaint.left,
                       paint.rcPaint.bottom - paint.rcPaint.top, buffer, paint.rcPaint.left, paint.rcPaint.top, SRCCOPY);
                SelectObject(buffer, original);
            }
            if (bitmap) DeleteObject(bitmap);
            if (buffer) DeleteDC(buffer);
            EndPaint(view, &paint);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            const int index = HomeHit({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            if (index >= 0) ShowChat(static_cast<size_t>(index));
            return 0;
        }
        case WM_MOUSEWHEEL:
            homeScroll = std::max(0, homeScroll - GET_WHEEL_DELTA_WPARAM(wParam) / 2);
            InvalidateRect(view, nullptr, FALSE);
            return 0;
        case WM_SETCURSOR: {
            POINT point{};
            GetCursorPos(&point);
            ScreenToClient(view, &point);
            SetCursor(LoadCursorW(nullptr, HomeHit(point) >= 0 ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
    }
    return DefWindowProcW(view, message, wParam, lParam);
}

void PaintIconButton(const DRAWITEMSTRUCT& item) {
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool trash = item.CtlID == EndId, gear = item.CtlID == SettingsId, house = item.CtlID == HomeId;
    const auto session = Current();
    const bool alert = !trash && !gear && !house && session && session->pending;
    const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    SetDCBrushColor(item.hDC, pressed ? RGB(46, 68, 55) : RGB(28, 37, 31));
    FillRect(item.hDC, &item.rcItem, brush);
    SetDCBrushColor(item.hDC, house && homeMode ? TerminalCursor : RGB(53, 67, 58));
    FrameRect(item.hDC, &item.rcItem, brush);
    SetBkMode(item.hDC, TRANSPARENT);
    const auto font = SelectObject(item.hDC, glyphFont);
    SetTextColor(item.hDC, gear ? RGB(159, 173, 164) : disabled ? RGB(90, 101, 94) : alert ? RGB(246, 201, 124) : trash ? RGB(238, 130, 130) : TerminalForeground);
    auto area = item.rcItem;
    DrawTextW(item.hDC, trash ? L"\xE74D" : gear ? L"\xE713" : house ? L"\xE80F" : L"\xEA8F", -1, &area, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
    SelectObject(item.hDC, font);
    if (alert) {
        const RECT badge{item.rcItem.right - 14, item.rcItem.top - 1, item.rcItem.right + 1, item.rcItem.top + 13};
        SetDCBrushColor(item.hDC, RGB(246, 201, 124));
        FillRect(item.hDC, &badge, brush);
        const auto small = SelectObject(item.hDC, smallFont);
        SetTextColor(item.hDC, RGB(24, 20, 8));
        auto bounds = badge;
        const auto count = std::to_wstring(std::min<size_t>(session->pending, 99));
        DrawTextW(item.hDC, count.c_str(), -1, &bounds, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        SelectObject(item.hDC, small);
    }
}

void PaintButton(const DRAWITEMSTRUCT& item) {
    if (item.CtlID == EndId || item.CtlID == InboxId || item.CtlID == SettingsId || item.CtlID == HomeId) {
        PaintIconButton(item);
        return;
    }
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool accent = item.CtlID == AddId;
    const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    SetDCBrushColor(item.hDC, pressed ? RGB(46, 68, 55) : RGB(28, 37, 31));
    FillRect(item.hDC, &item.rcItem, brush);
    SetDCBrushColor(item.hDC, accent && !disabled ? RGB(72, 134, 96) : RGB(53, 67, 58));
    FrameRect(item.hDC, &item.rcItem, brush);
    SetTextColor(item.hDC, disabled ? RGB(120, 131, 124) : accent ? TerminalCursor : TerminalForeground);
    SetBkMode(item.hDC, TRANSPARENT);
    const auto font = SelectObject(item.hDC, uiFont);
    wchar_t caption[64]{};
    GetWindowTextW(item.hwndItem, caption, ARRAYSIZE(caption));
    auto area = item.rcItem;
    DrawTextW(item.hDC, caption, -1, &area, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
    SelectObject(item.hDC, font);
    if (item.itemState & ODS_FOCUS) {
        InflateRect(&area, -4, -4);
        DrawFocusRect(item.hDC, &area);
    }
}

void PaintSessionInto(const DRAWITEMSTRUCT& item) {
    const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    const bool selected = item.itemState & ODS_SELECTED;
    const auto* current = item.itemID < sessions.size() ? &sessions[item.itemID] : nullptr;
    // Unseen news tints the row softly (green: finished, amber: asks for approval); nothing blinks.
    const auto news = current ? current->attention : Session::Attention::None;
    // Warm colours for unseen news (amber: finished, orange: asks for approval), never red, so it is not
    // mistaken for an error and never looks like the green "selected" row. News wins over selection.
    SetDCBrushColor(item.hDC, news == Session::Attention::Finished ? RGB(66, 52, 16)
                              : news == Session::Attention::Approval ? RGB(72, 40, 20)
                              : selected ? RGB(35, 49, 41) : SidebarBackground);
    FillRect(item.hDC, &item.rcItem, brush);
    if (item.itemID >= sessions.size()) return;
    const auto& session = sessions[item.itemID];
    auto label = L"Sem saída recente";
    auto color = RGB(159, 173, 164);
    switch (session.activity) {
        case TerminalActivity::Starting: label = L"Iniciando"; color = RGB(143, 191, 245); break;
        case TerminalActivity::Running: label = L"Em atividade"; color = TerminalCursor; break;
        case TerminalActivity::Waiting: label = L"Aguardando interação"; color = RGB(243, 201, 124); break;
        case TerminalActivity::Quiet: break;
        case TerminalActivity::Ended:
            label = session.subprocesses ? L"Tarefas ativas" : L"Encerrada";
            break;
    }
    if (session.approval) { label = L"Pede aprovação"; color = RGB(255, 160, 100); }
    else if (news == Session::Attention::Finished) { label = L"Terminou · não visto"; color = RGB(255, 205, 100); }
    if (selected || news != Session::Attention::None) {
        const RECT edge{item.rcItem.left, item.rcItem.top, item.rcItem.left + (news != Session::Attention::None ? 5 : 2), item.rcItem.bottom};
        SetDCBrushColor(item.hDC, news == Session::Attention::Approval ? RGB(255, 140, 80)
                                  : news == Session::Attention::Finished ? RGB(255, 190, 70) : TerminalCursor);
        FillRect(item.hDC, &edge, brush);
    }
    SetBkMode(item.hDC, TRANSPARENT);
    const auto font = SelectObject(item.hDC, uiFont);
    const bool working = session.activity == TerminalActivity::Running || session.activity == TerminalActivity::Starting;
    const auto tick = GetTickCount64();
    Pets::Draw(item.hDC, session.name, item.rcItem.right - PetSlot - 8, item.rcItem.top + 4,
               PetSlot, working, tick, news != Session::Attention::None, session.castVariant, tick - session.activitySince);
    const auto text = [&](std::wstring_view value, int y, int left, COLORREF tint, int right = PetSlot + 16) {
        RECT area{item.rcItem.left + left, item.rcItem.top + y,
                  item.rcItem.right - right, item.rcItem.top + y + 17};
        SetTextColor(item.hDC, tint);
        DrawTextW(item.hDC, value.data(), static_cast<int>(value.size()), &area,
                  DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    };
    SelectObject(item.hDC, smallFont);
    Pets::DrawLogo(item.hDC, session.agent == L"Codex", item.rcItem.left + 14, item.rcItem.top + 9, 18);
    text(session.name, 8, 38, TerminalForeground);
    const RECT dot{item.rcItem.left + 15, item.rcItem.top + 33,
                   item.rcItem.left + 21, item.rcItem.top + 39};
    SetDCBrushColor(item.hDC, color);
    FillRect(item.hDC, &dot, brush);
    text(label, 28, 27, color);
    {
        // Project folder name, so each pet can be matched to its project at a glance.
        auto trimmed = session.folder;
        while (trimmed.size() > 3 && (trimmed.back() == L'\\' || trimmed.back() == L'/')) trimmed.pop_back();
        const auto slash = trimmed.find_last_of(L"\\/");
        const auto folder = slash == std::wstring::npos ? trimmed : trimmed.substr(slash + 1);
        if (!folder.empty()) text(folder, 46, 14, RGB(150, 176, 210));
    }
    std::wstring detail;
    if (session.running && (!selected || !IsWindowVisible(window) || IsIconic(window))) detail = L"Em 2º plano";
    if (session.subprocesses) {
        if (!detail.empty()) detail += L" · ";
        // "Em 2º plano · 3 tarefas" already says where they run; alone, spell it out so nothing gets cut.
        detail += std::to_wstring(session.subprocesses);
        detail += session.subprocesses == 1 ? L" tarefa" : L" tarefas";
        if (detail.find(L"Em 2º plano") == std::wstring::npos) detail += L" em 2º plano";
    }
    if (!detail.empty()) text(detail, 64, 14, RGB(159, 173, 164), 8);
    SelectObject(item.hDC, uiFont);
    if (session.pending) {
        const RECT badge{item.rcItem.right - PetSlot - 12, item.rcItem.top + 4, item.rcItem.right - PetSlot + 8, item.rcItem.top + 20};
        SetDCBrushColor(item.hDC, RGB(73, 65, 36));
        FillRect(item.hDC, &badge, brush);
        SetTextColor(item.hDC, RGB(246, 201, 124));
        auto bounds = badge;
        const auto count = std::to_wstring(session.pending);
        DrawTextW(item.hDC, count.c_str(), -1, &bounds, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
    }
    SelectObject(item.hDC, font);
}

// Rows are drawn off-screen and copied at once, so the animated pets do not make the list flicker.
void PaintSession(const DRAWITEMSTRUCT& item) {
    const int width = item.rcItem.right - item.rcItem.left, height = item.rcItem.bottom - item.rcItem.top;
    const auto memory = CreateCompatibleDC(item.hDC);
    const auto bitmap = CreateCompatibleBitmap(item.hDC, width, height);
    if (!memory || !bitmap) {
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
        PaintSessionInto(item);
        return;
    }
    const auto original = SelectObject(memory, bitmap);
    DRAWITEMSTRUCT local = item;
    local.hDC = memory;
    OffsetRect(&local.rcItem, -item.rcItem.left, -item.rcItem.top);
    PaintSessionInto(local);
    BitBlt(item.hDC, item.rcItem.left, item.rcItem.top, width, height, memory, 0, 0, SRCCOPY);
    SelectObject(memory, original);
    DeleteObject(bitmap);
    DeleteDC(memory);
}

HWND Control(const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
    auto handle = CreateWindowExW(0, cls, text, WS_VISIBLE | WS_CHILD | style,
                                  0, 0, 0, 0, window,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                  GetModuleHandleW(nullptr), nullptr);
    SendMessageW(handle, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);
    return handle;
}

// The session list repaints often for the pets; skipping the erase over the rows avoids flicker.
LRESULT CALLBACK ListProc(HWND control, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    if (message == WM_ERASEBKGND) {
        RECT client{};
        GetClientRect(control, &client);
        const auto top = static_cast<int>(SendMessageW(control, LB_GETTOPINDEX, 0, 0));
        const auto count = static_cast<int>(SendMessageW(control, LB_GETCOUNT, 0, 0));
        RECT below = client;
        below.top = std::max(0, count - top) * SessionHeight;
        if (below.top < below.bottom) FillRect(reinterpret_cast<HDC>(wParam), &below, sidebar);
        return 1;
    }
    return DefSubclassProc(control, message, wParam, lParam);
}

LRESULT CALLBACK WindowProc(HWND handle, UINT message, WPARAM wParam, LPARAM lParam) {
    if (taskbarCreated && message == taskbarCreated) {
        trayAdded = AddTrayIcon();
        return 0;
    }
    switch (message) {
        case WM_CREATE: {
            window = handle;
            const auto systemMenu = GetSystemMenu(handle, FALSE);
            AppendMenuW(systemMenu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(systemMenu, MF_STRING, SystemQuitId, L"Sair e encerrar sessões");
            homeButton = Control(L"BUTTON", L"", BS_OWNERDRAW, HomeId);
            add = Control(L"BUTTON", L"+ Nova sessão", BS_OWNERDRAW, AddId);
            list = Control(L"LISTBOX", L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT |
                           LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | WS_VSCROLL, ListId);
            SendMessageW(list, LB_SETITEMHEIGHT, 0, SessionHeight);
            end = Control(L"BUTTON", L"", BS_OWNERDRAW, EndId);
            openInbox = Control(L"BUTTON", L"", BS_OWNERDRAW, InboxId);
            settingsButton = Control(L"BUTTON", L"", BS_OWNERDRAW, SettingsId);
            layoutButton = Control(L"BUTTON", L"Editar layout", BS_PUSHBUTTON | WS_TABSTOP, LayoutId);
            SendMessageW(layoutButton, WM_SETFONT, reinterpret_cast<WPARAM>(smallFont), TRUE);
            editDone = Control(L"BUTTON", L"Concluir", BS_PUSHBUTTON | WS_TABSTOP, EditDoneId);
            editAdd = Control(L"BUTTON", L"Adicionar atalho", BS_PUSHBUTTON | WS_TABSTOP, EditAddId);
            editReset = Control(L"BUTTON", L"Restaurar layout", BS_PUSHBUTTON | WS_TABSTOP, EditResetId);
            editHome = Control(L"BUTTON", L"Cards da Home", BS_PUSHBUTTON | WS_TABSTOP, EditHomeId);
            MoveWindow(editDone, 8, 7, 80, 27, FALSE);
            MoveWindow(editAdd, 95, 7, 141, 27, FALSE);
            MoveWindow(editReset, 243, 7, 135, 27, FALSE);
            MoveWindow(editHome, 385, 7, 127, 27, FALSE);
            for (const auto control : {editDone, editAdd, editReset, editHome})
                SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(smallFont), TRUE);
            for (int index = 0; index < ShortcutLimit; ++index) {
                shortcutWindows[index] = Control(L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, ShortcutId + index);
                SendMessageW(shortcutWindows[index], WM_SETFONT, reinterpret_cast<WPARAM>(smallFont), TRUE);
            }
            constexpr DWORD panelStyle = ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_BORDER | WS_TABSTOP;
            queuePanel = Control(L"EDIT", L"", panelStyle, 0);
            activityPanel = Control(L"EDIT", L"", panelStyle, 0);
            for (const auto control : {queuePanel, activityPanel})
                SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(smallFont), TRUE);
            title = Control(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS | SS_NOPREFIX, 0);
            path = Control(L"STATIC", L"", SS_PATHELLIPSIS | SS_NOPREFIX | SS_NOTIFY, PathId);
            SetWindowSubclass(list, ListProc, 1, 0);
            terminalView = Control(TerminalClass, L"", 0, 0);
            Home::mono = CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
            Home::big = CreateFontW(-34, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
            Home::caption = CreateFontW(-12, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, VARIABLE_PITCH, L"Segoe UI");
            homeView = Control(HomeClass, L"", 0, 0);
            DragAcceptFiles(handle, TRUE);
            DragAcceptFiles(terminalView, TRUE);
            MeasureCells();
            trayAdded = AddTrayIcon();
            tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                      CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, handle, nullptr,
                                      GetModuleHandleW(nullptr), nullptr);
            if (tooltip) {
                TOOLINFOW tool{sizeof(tool)};
                tool.uFlags = TTF_SUBCLASS;
                tool.hwnd = handle;
                tool.uId = 1;
                tool.lpszText = LPSTR_TEXTCALLBACKW;
                SendMessageW(tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
                SendMessageW(tooltip, TTM_SETMAXTIPWIDTH, 0, 460);
                SendMessageW(tooltip, TTM_SETDELAYTIME, TTDT_INITIAL, 250);
                const auto tip = [&](HWND control, const wchar_t* text) {
                    TOOLINFOW extra{sizeof(extra)};
                    extra.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
                    extra.hwnd = handle;
                    extra.uId = reinterpret_cast<UINT_PTR>(control);
                    extra.lpszText = const_cast<wchar_t*>(text);
                    SendMessageW(tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&extra));
                };
                tip(homeButton, L"Home: painel com todas as sessões");
                tip(end, L"Encerrar esta sessão");
                tip(openInbox, L"Fila de Msg/Int");
                tip(settingsButton, L"Configurações");
                tip(path, L"Clique para abrir a pasta no Explorer");
            }
            Refresh();
            ApplyLayout();
            SetTimer(handle, 1, 25, nullptr);
            SetTimer(handle, 2, 450, nullptr);
            SetTimer(handle, 3, 33, nullptr);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto info = reinterpret_cast<MINMAXINFO*>(lParam);
            info->ptMinTrackSize = {660, 360};
            return 0;
        }
        case WM_SIZE: {
            if (wParam == SIZE_MINIMIZED) return 0;
            LayoutAll(true);
            ApplyPartVisibility();
            InvalidateRect(handle, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (!editingLayout) break;
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            editItem = EditorHit(point);
            if (editItem >= 0) {
                dragItem = editItem;
                dragBounds = EditorRect(dragItem);
                dragOrigin = point;
                dragResize = ResizeGrip(dragBounds, point);
                SetCapture(handle);
            }
            InvalidateRect(handle, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEMOVE:
            if (dragItem >= 0) {
                DragLayout({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
                return 0;
            }
            break;
        case WM_LBUTTONUP:
            if (dragItem >= 0) {
                ReleaseCapture();
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            dragItem = -1;
            break;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORLISTBOX: {
            const auto dc = reinterpret_cast<HDC>(wParam);
            const auto control = reinterpret_cast<HWND>(lParam);
            const bool inList = message == WM_CTLCOLORLISTBOX || control == queuePanel || control == activityPanel;
            const bool inHeader = control == title || control == path;
            SetTextColor(dc, control == path ? TerminalCursor : TerminalForeground);
            SetBkColor(dc, inList ? SidebarBackground : inHeader ? HeaderBackground : WindowBackground);
            return reinterpret_cast<LRESULT>(inList ? sidebar : inHeader ? headerBrush : background);
        }
        case WM_NOTIFY: {
            const auto header = reinterpret_cast<NMHDR*>(lParam);
            if (header->hwndFrom == tooltip && header->code == TTN_GETDISPINFOW) {
                static std::wstring tip;
                tip = MeterTip();
                reinterpret_cast<NMTTDISPINFOW*>(lParam)->lpszText = tip.data();
                return 0;
            }
            break;
        }
        case WM_DRAWITEM:
            if (wParam == ListId) PaintSession(*reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
            else PaintButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
            return TRUE;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(handle, &paint);
            RECT area{};
            GetClientRect(handle, &area);
            FillRect(dc, &area, background);
            if (editingLayout) {
                PaintLayoutEditor(dc, area);
                EndPaint(handle, &paint);
                return 0;
            }
            area.left = SidebarLeft(ClientWidth());
            area.right = area.left + sidebarWidth;
            FillRect(dc, &area, sidebar);
            PaintHeader(dc, ClientWidth());
            EndPaint(handle, &paint);
            return 0;
        }
        case WM_COMMAND:
            if (LOWORD(wParam) >= ShortcutId && LOWORD(wParam) < ShortcutId + ShortcutLimit) {
                switch (customLayout.shortcuts[LOWORD(wParam) - ShortcutId].action) {
                    case 1: ShowHome(); break;
                    case 2: AddMenu(); break;
                    case 3: StartSession(true); break;
                    case 4: StartSession(false); break;
                    case 5: ShowQueue(); break;
                    case 6: OpenCurrentFolder(); break;
                    case 7: ShowSettings(); break;
                }
                return 0;
            }
            switch (LOWORD(wParam)) {
                case HomeId: ShowHome(); break;
                case AddId: AddMenu(); break;
                case EndId: EndSession(); break;
                case InboxId: ShowQueue(); break;
                case SettingsId: ShowSettings(); break;
                case LayoutId: EditLayout(); break;
                case EditDoneId: EditLayout(); break;
                case EditAddId:
                    if (editingHomeCards) AddHomeCard();
                    else AddLayoutShortcut();
                    break;
                case EditHomeId:
                    editingHomeCards = !editingHomeCards;
                    editItem = -1;
                    SetWindowTextW(editHome, editingHomeCards ? L"Tela inteira" : L"Cards da Home");
                    SetWindowTextW(editAdd, editingHomeCards ? L"Novo card" : L"Adicionar atalho");
                    ApplyLayout();
                    break;
                case EditResetId:
                    if (editingHomeCards) {
                        if (StyledBox(L"Restaurar cards", L"Restaurar os seis cards originais e excluir os cards personalizados?",
                                      {L"Restaurar", L"Cancelar"}) == 0) {
                            homeCardLayout = {};
                            customCards = {};
                            editItem = -1;
                            InvalidateRect(handle, nullptr, FALSE);
                        }
                        break;
                    }
                    if (StyledBox(L"Restaurar layout", L"Voltar às posições originais e remover os atalhos personalizados?",
                                   {L"Restaurar", L"Cancelar"}) == 0) {
                        customLayout = {};
                        sidebarRight = false;
                        preferredSidebarWidth = DefaultSidebarWidth;
                        editItem = -1;
                        ApplyLayout();
                    }
                    break;
                case PathId:
                    if (HIWORD(wParam) == STN_CLICKED) OpenCurrentFolder();
                    break;
                case ListId:
                    if (HIWORD(wParam) == LBN_SELCHANGE) {
                        active = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
                        homeMode = false;
                        ResizeCurrent();
                        Refresh();
                        SetFocus(terminalView);
                        ClearSeen();
                    }
                    break;
            }
            return 0;
        case WM_TIMER: {
            if (wParam == 3) {
                if (!IsWindowVisible(handle) || IsIconic(handle) || editingLayout) return 0;
                const bool neon = Pets::GetTheme() == Pets::Theme::Neon;
                const auto now = GetTickCount64();
                bool advanceDance = true;
                if (neon) {
                    static ULONGLONG lastFrame = 0;
                    const auto frame = now / Pets::DanceFrameMs();
                    advanceDance = frame != lastFrame;
                    lastFrame = frame;
                }
                const auto needsFrame = [&](size_t index) {
                    if (index >= sessions.size()) return false;
                    const auto& session = sessions[index];
                    if (session.activity == TerminalActivity::Running || session.activity == TerminalActivity::Starting)
                        return advanceDance;
                    return neon && Pets::IdleExpressionActive(now - session.activitySince, 100);
                };
                if (homeMode) {
                    for (const auto& [rect, index] : Home::pets)
                        if (needsFrame(index)) InvalidateRect(homeView, &rect, FALSE);
                    if (!neon) return 0;
                }
                if (!IsWindowVisible(list)) return 0;
                for (size_t index = 0; index < sessions.size(); ++index) {
                    if (!needsFrame(index)) continue;
                    RECT row{};
                    if (SendMessageW(list, LB_GETITEMRECT, index, reinterpret_cast<LPARAM>(&row)) == LB_ERR) continue;
                    row.left = row.right - PetSlot - 12;
                    InvalidateRect(list, &row, FALSE);
                }
                return 0;
            }
            if (wParam == 2) ClearSeen();
            if (wParam == 2) RefreshLayoutPanels();
            for (auto& session : sessions) {
                if (wParam == 1) {
                    if (session.terminal->Update() && &session == Current() && IsWindowVisible(handle))
                        InvalidateRect(terminalView, nullptr, FALSE);
                } else if (wParam == 2) {
                    const auto activity = session.terminal->Activity();
                    WatchForNews(session, activity);
                    const auto subprocesses = session.terminal->Subprocesses();
                    const auto pending = mailbox->Pending(session.mailboxToken);
                    Usage usage = session.agent == L"Codex" ? session.usage : mailbox->GetUsage(session.mailboxToken);
                    if (session.agent == L"Codex" && activity != TerminalActivity::Ended) {
                        Usage footer;
                        session.terminal->ScrapeUsage(footer);
                        if (footer.contextLeft >= 0) usage.contextLeft = footer.contextLeft;
                        if (footer.fiveLeft >= 0) usage.fiveLeft = footer.fiveLeft;
                        if (footer.weekLeft >= 0) usage.weekLeft = footer.weekLeft;
                        if (!footer.fiveReset.empty()) usage.fiveReset = footer.fiveReset;
                        if (session.codexLog) {
                            // The log has what the footer lacks: reset times and the context size.
                            const auto& log = session.codexLog->Poll();
                            const auto now = static_cast<long long>(time(nullptr));
                            if (log.valid) {
                                // A window whose reset time has passed is already renewed.
                                if (log.fiveResetAt > now) {
                                    if (usage.fiveLeft < 0 || footer.fiveLeft < 0) usage.fiveLeft = log.fiveLeft;
                                    usage.fiveReset = FormatReset(log.fiveResetAt, L"%H:%M");
                                } else if (log.fiveResetAt > 0) {
                                    if (footer.fiveLeft < 0) usage.fiveLeft = 100;
                                    usage.fiveReset = L"renovado";
                                }
                                if (log.weekResetAt > now) {
                                    if (usage.weekLeft < 0 || footer.weekLeft < 0) usage.weekLeft = log.weekLeft;
                                    usage.weekReset = FormatReset(log.weekResetAt, L"%d/%m %H:%M");
                                } else if (log.weekResetAt > 0) {
                                    if (footer.weekLeft < 0) usage.weekLeft = 100;
                                    usage.weekReset = L"renovado";
                                }
                                if (log.contextSize > 0) {
                                    usage.contextTokens = log.contextTokens;
                                    usage.contextSize = log.contextSize;
                                    if (usage.contextLeft < 0)
                                        usage.contextLeft = std::clamp(100.0 - 100.0 * log.contextTokens / log.contextSize, 0.0, 100.0);
                                }
                            }
                        }
                    }
                    if (usage != session.usage) {
                        session.usage = usage;
                        if (&session == Current()) LayoutAll(false);
                    }
                    if (activity != session.activity || subprocesses != session.subprocesses || pending != session.pending) {
                        if (activity != session.activity) {
                            mailbox->SetOnline(session.mailboxToken, activity != TerminalActivity::Ended);
                            session.activitySince = GetTickCount64();
                            if (activity == TerminalActivity::Ended) LogEvent(session.name + L" encerrou", RGB(159, 173, 164));
                        }
                        session.activity = activity;
                        session.subprocesses = subprocesses;
                        session.pending = pending;
                        session.running = activity != TerminalActivity::Ended || subprocesses != 0;
                        if (&session == Current()) Refresh();
                        else InvalidateRect(list, nullptr, FALSE);
                    }
                    DebugLog(session, activity);
                    if ((pending || session.staged) && !DeliveryDisabled() && session.activity != TerminalActivity::Ended) Deliver(session);
                    // Delivered text was already processed once the CLI is idle at its prompt again.
                    if (mailbox->Awaiting(session.mailboxToken) && session.terminal->ReadyForDelivery())
                        mailbox->CloseDelivered(session.mailboxToken, 8000);
                }
                if (wParam == 2 && homeMode && IsWindowVisible(handle) && !IsIconic(handle)) InvalidateRect(homeView, nullptr, FALSE);
            }
            return 0;
        }
        case WM_DROPFILES:
            DropFiles(reinterpret_cast<HDROP>(wParam));
            return 0;
        case ShowPanel:
            if (wParam == 1) ShowSettings();
            if (wParam == 2) ShowQueue();
            if (wParam == 3) AskToClose();
            return 0;
        case MM_MCINOTIFY:
            Pets::CryDone(wParam == MCI_NOTIFY_SUCCESSFUL);
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wParam) != WA_INACTIVE) ClearSeen();
            break;
        case WM_CONTEXTMENU:
            if (editingLayout) {
                POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                if (lParam == -1) GetCursorPos(&point);
                EditorMenu(point);
                return 0;
            }
            if (reinterpret_cast<HWND>(wParam) == list) {
                POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                if (lParam == -1) {
                    RECT rect{};
                    GetWindowRect(list, &rect);
                    point = {rect.left + 40, rect.top + 30};
                }
                SessionMenu(point);
                return 0;
            }
            break;
        case WM_SETCURSOR:
            if (editingLayout && LOWORD(lParam) == HTCLIENT && reinterpret_cast<HWND>(wParam) == handle) {
                POINT point{};
                GetCursorPos(&point);
                ScreenToClient(handle, &point);
                const int item = dragItem >= 0 ? dragItem : EditorHit(point);
                if (item >= 0) {
                    const bool resize = dragItem >= 0 ? dragResize : ResizeGrip(EditorRect(item), point);
                    SetCursor(LoadCursorW(nullptr, resize ? IDC_SIZENWSE : IDC_SIZEALL));
                    return TRUE;
                }
            }
            if (reinterpret_cast<HWND>(wParam) == path && Current()) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;
        case ShowMessage:
            ShowWindowAgain();
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xfff0) == SystemQuitId) {
                Quit();
                return 0;
            }
            break;
        case TrayMessage:
            if (lParam == WM_LBUTTONUP) ShowWindowAgain();
            if (lParam == NIN_BALLOONUSERCLICK) {
                for (size_t index = 0; index < sessions.size(); ++index)
                    if (sessions[index].mailboxToken == toastToken) {
                        active = static_cast<int>(index);
                        homeMode = false;
                        ResizeCurrent();
                        Refresh();
                    }
                ShowWindowAgain();
                ClearSeen();
            }
            if (lParam == WM_RBUTTONUP) {
                POINT point{};
                GetCursorPos(&point);
                const auto menu = CreatePopupMenu();
                AppendMenuW(menu, MF_STRING, ShowId, L"Abrir Paralax");
                AppendMenuW(menu, MF_STRING, QuitId, L"Sair e encerrar sessões");
                SetForegroundWindow(handle);
                const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD, point.x, point.y, 0, handle, nullptr);
                DestroyMenu(menu);
                PostMessageW(handle, WM_NULL, 0, 0);
                if (choice == ShowId) ShowWindowAgain();
                if (choice == QuitId) Quit();
            }
            return 0;
        case WM_CLOSE:
            AskToClose();
            return 0;
        case WM_DESTROY: {
            KillTimer(handle, 1);
            KillTimer(handle, 2);
            KillTimer(handle, 3);
            if (badgeIcon) DestroyIcon(badgeIcon);
            Pets::StopCry();
            auto data = TrayData();
            Shell_NotifyIconW(NIM_DELETE, &data);
            sessions.clear();
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(handle, message, wParam, lParam);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    const auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc == 5 && std::wstring_view(argv[1]) == L"--mcp") {
        const auto result = Mailbox::ServeMcp(argv[2], argv[3], argv[4]);
        LocalFree(argv);
        return result;
    }
    if (argv && argc == 4 && std::wstring_view(argv[1]) == L"--status") {
        const auto result = Mailbox::ServeStatus(argv[2], argv[3]);
        LocalFree(argv);
        return result;
    }
    std::vector<std::wstring> startupArgs;
    if (argv) {
        for (int index = 1; index < argc; ++index) startupArgs.emplace_back(argv[index]);
        LocalFree(argv);
    }
    // MITERMINAL_INSTANCE lets a test copy run next to the real app.
    wchar_t instanceName[64]{};
    std::wstring mutexName = L"Local\\MiTerminal.Application";
    if (GetEnvironmentVariableW(L"MITERMINAL_INSTANCE", instanceName, ARRAYSIZE(instanceName))) mutexName += L"." + std::wstring(instanceName);
    const auto lock = CreateMutexW(nullptr, FALSE, mutexName.c_str());
    if (!lock) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (const auto openWindow = FindWindowW(MainClass, nullptr)) {
            DWORD owner = 0;
            GetWindowThreadProcessId(openWindow, &owner);
            AllowSetForegroundWindow(owner);
            PostMessageW(openWindow, ShowMessage, 0, 0);
        }
        CloseHandle(lock);
        return 0;
    }
    try { mailbox = std::make_unique<Mailbox>(); }
    catch (const std::exception& error) {
        MessageBoxA(nullptr, error.what(), "Paralax", MB_OK | MB_ICONERROR);
        CloseHandle(lock);
        return 1;
    }
    // Dark popup menus (uxtheme ordinals 135 = SetPreferredAppMode, 136 = FlushMenuThemes).
    if (const auto uxtheme = LoadLibraryW(L"uxtheme.dll")) {
        using ModeFunction = int(WINAPI*)(int);
        using FlushFunction = void(WINAPI*)();
        if (const auto mode = reinterpret_cast<ModeFunction>(reinterpret_cast<void*>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(135)))))
            mode(2);
        if (const auto flush = reinterpret_cast<FlushFunction>(reinterpret_cast<void*>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(136)))))
            flush();
    }
    const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    uiFont = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                         0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
    titleFont = CreateFontW(-19, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                            0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
    {
        DWORD saved = 0, size = sizeof(saved);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\MiTerminal", L"TerminalFontSize", RRF_RT_REG_DWORD,
                         nullptr, &saved, &size) == ERROR_SUCCESS)
            terminalFontSize = std::clamp<int>(static_cast<int>(saved), 10, 40);
    }
    for (const auto& [name, target] : {std::pair{L"Sound", &soundOn}, std::pair{L"Toast", &toastOn}, std::pair{L"SoundCry", &cryOn}}) {
        DWORD value = 1, size = sizeof(value);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\MiTerminal", name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS)
            *target = value != 0;
    }
    {
        DWORD value = 45, size = sizeof(value);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\MiTerminal", L"Volume", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS)
            soundVolume = std::clamp<int>(static_cast<int>(value), 0, 100);
    }
    LoadAppearance();
    LoadLayout();
    BuildTerminalFonts();
    glyphFont = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                            0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe MDL2 Assets");
    Pets::Start();
    Pets::Install();
    smallFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                            0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
    headerBrush = CreateSolidBrush(HeaderBackground);
    {
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
        InitCommonControlsEx(&controls);
        appIcon = MakeIcon(GetSystemMetrics(SM_CXICON));
        appIconSmall = MakeIcon(GetSystemMetrics(SM_CXSMICON));
    }
    background = CreateSolidBrush(WindowBackground);
    sidebar = CreateSolidBrush(SidebarBackground);
    canvas = CreateSolidBrush(TerminalBackground);
    WNDCLASSW mainClass{};
    mainClass.hInstance = instance;
    mainClass.lpfnWndProc = WindowProc;
    mainClass.lpszClassName = MainClass;
    mainClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    mainClass.hIcon = appIcon ? appIcon : LoadIconW(nullptr, IDI_APPLICATION);
    mainClass.hbrBackground = background;
    WNDCLASSW terminalClass = mainClass;
    terminalClass.lpfnWndProc = TerminalProc;
    terminalClass.lpszClassName = TerminalClass;
    terminalClass.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
    terminalClass.hbrBackground = nullptr;
    WNDCLASSW homeClass = mainClass;
    homeClass.lpfnWndProc = HomeProc;
    homeClass.lpszClassName = HomeClass;
    homeClass.hbrBackground = nullptr;
    RegisterClassW(&mainClass);
    RegisterClassW(&terminalClass);
    RegisterClassW(&homeClass);
    const auto mainWindow = CreateWindowExW(0, MainClass, L"Paralax", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                            CW_USEDEFAULT, CW_USEDEFAULT, 1180, 760, nullptr, nullptr, instance, nullptr);
    if (mainWindow) {
        // Dark caption: the system title bar was the only white part of the window.
        if (appIcon) SendMessageW(mainWindow, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(appIcon));
        if (appIconSmall) SendMessageW(mainWindow, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(appIconSmall));
        DarkTitleBar(mainWindow);
        ShowWindow(mainWindow, show);
        RestoreSessions();
        // Test hooks: --abrir|--retomar claude|codex <pasta>, --mostrar ajustes|fila|encerrar.
        for (size_t index = 0; index < startupArgs.size(); ++index) {
            const auto& option = startupArgs[index];
            if ((option == L"--abrir" || option == L"--retomar") && index + 2 < startupArgs.size()) {
                StartSession(startupArgs[index + 1] == L"codex", option == L"--retomar", startupArgs[index + 2]);
                index += 2;
            } else if (option == L"--mostrar" && index + 1 < startupArgs.size()) {
                const auto& panel = startupArgs[++index];
                PostMessageW(mainWindow, ShowPanel, panel == L"ajustes" ? 1 : panel == L"fila" ? 2 : 3, 0);
            }
        }
    }
    MSG message{};
    while (mainWindow && GetMessageW(&message, nullptr, 0, 0) > 0) {
        const bool terminalKey = message.hwnd == terminalView &&
            (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN);
        const auto session = Current();
        const bool clipboardKey = terminalKey && session &&
            ClipboardShortcut(*session->terminal, message.wParam) != ClipboardAction::None;
        const bool zoomKey = terminalKey && ZoomForKey(message.wParam) != 0;
        if (!zoomKey && (!terminalKey || (!clipboardKey && MapKey(message.wParam) == VTERM_KEY_NONE)))
            TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    DeleteObject(uiFont);
    DeleteObject(titleFont);
    DeleteObject(glyphFont);
    Pets::Stop();
    if (appIcon) DestroyIcon(appIcon);
    if (appIconSmall) DestroyIcon(appIconSmall);
    DeleteObject(smallFont);
    DeleteObject(headerBrush);
    for (const auto font : terminalFonts) DeleteObject(font);
    for (const auto font : terminalFallbackFonts) DeleteObject(font);
    DeleteObject(background);
    DeleteObject(sidebar);
    DeleteObject(canvas);
    if (SUCCEEDED(com)) CoUninitialize();
    mailbox.reset();
    CloseHandle(lock);
    return mainWindow ? static_cast<int>(message.wParam) : 1;
}
