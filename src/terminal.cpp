#include "terminal.h"
#include <tlhelp32.h>
#include <usp10.h>

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <memory>
#include <regex>
#include <unordered_map>
#include <stdexcept>
#include <string_view>

namespace {
struct Handle {
    HANDLE value = nullptr;
    ~Handle() { Close(); }
    void Close() { if (value) CloseHandle(Release()); }
    HANDLE Release() { const auto result = value; value = nullptr; return result; }
};

[[noreturn]] void WinError(const char* operation) {
    throw std::runtime_error(std::string(operation) + " (" + std::to_string(GetLastError()) + ")");
}

void AppendCharacter(std::wstring& text, uint32_t codepoint) {
    if (codepoint > 0x10ffff) return;
    if (codepoint > 0xffff) {
        codepoint -= 0x10000;
        text += static_cast<wchar_t>(0xd800 + (codepoint >> 10));
        text += static_cast<wchar_t>(0xdc00 + (codepoint & 0x3ff));
    } else {
        text += static_cast<wchar_t>(codepoint);
    }
}

bool DrawBlock(HDC dc, const RECT& cell, wchar_t glyph, COLORREF foreground, COLORREF background) {
    if (glyph < 0x2580 || glyph > 0x259f || (glyph >= 0x2591 && glyph <= 0x2593)) return false;
    const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, background);
    FillRect(dc, &cell, brush);
    SetDCBrushColor(dc, foreground);
    const LONG width = cell.right - cell.left;
    const LONG height = cell.bottom - cell.top;
    const LONG middleX = cell.left + width / 2;
    const LONG middleY = cell.top + height / 2;
    RECT ink = cell;
    if (glyph == 0x2580) ink.bottom = middleY;
    else if (glyph < 0x2588) ink.top = cell.top + height * (0x2588 - glyph) / 8;
    else if (glyph > 0x2588 && glyph < 0x2590) ink.right = cell.left + width * (0x2590 - glyph) / 8;
    else if (glyph == 0x2590) ink.left = middleX;
    else if (glyph == 0x2594) ink.bottom = cell.top + std::max(1L, height / 8);
    else if (glyph == 0x2595) ink.left = cell.right - std::max(1L, width / 8);
    else if (glyph >= 0x2596) {
        constexpr unsigned quadrants[] = {4, 8, 1, 13, 9, 7, 11, 2, 6, 14};
        const RECT parts[] = {
            {cell.left, cell.top, middleX, middleY}, {middleX, cell.top, cell.right, middleY},
            {cell.left, middleY, middleX, cell.bottom}, {middleX, middleY, cell.right, cell.bottom}
        };
        for (unsigned i = 0; i < ARRAYSIZE(parts); ++i)
            if (quadrants[glyph - 0x2596] & (1u << i)) FillRect(dc, &parts[i], brush);
        return true;
    }
    FillRect(dc, &ink, brush);
    return true;
}

bool HasGlyph(HDC dc, wchar_t character) {
    WORD glyph = 0xffff;
    return GetGlyphIndicesW(dc, &character, 1, &glyph, GGI_MARK_NONEXISTING_GLYPHS) != GDI_ERROR &&
           glyph != 0xffff;
}

void DrawFallbackGlyph(HDC dc, const RECT& cell, wchar_t glyph, int baseline) {
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    const int y = baseline - metrics.tmAscent;
    const LONG width = cell.right - cell.left;
    ABC bearings{};
    if (GetCharABCWidthsW(dc, glyph, glyph, &bearings) && bearings.abcB) {
        const auto inkWidth = static_cast<LONG>(bearings.abcB);
        if (inkWidth > width) {
            const int saved = SaveDC(dc);
            if (saved) {
                ExtTextOutW(dc, cell.left, cell.top, ETO_OPAQUE, &cell, nullptr, 0, nullptr);
                IntersectClipRect(dc, cell.left, cell.top, cell.right, cell.bottom);
                SetBkMode(dc, TRANSPARENT);
                const auto scale = static_cast<FLOAT>(width) / static_cast<FLOAT>(inkWidth);
                const XFORM transform{scale, 0, 0, 1, cell.left * (1 - scale), 0};
                const bool drawn = SetGraphicsMode(dc, GM_ADVANCED) && SetWorldTransform(dc, &transform) &&
                    ExtTextOutW(dc, cell.left - bearings.abcA, y, 0, nullptr, &glyph, 1, nullptr);
                RestoreDC(dc, saved);
                if (drawn) return;
            }
        }
        const LONG x = cell.left + std::max(0L, (width - inkWidth) / 2) - bearings.abcA;
        ExtTextOutW(dc, x, y, ETO_OPAQUE | ETO_CLIPPED, &cell, &glyph, 1, nullptr);
        return;
    }
    ExtTextOutW(dc, cell.left, y, ETO_OPAQUE | ETO_CLIPPED, &cell, &glyph, 1, nullptr);
}

void DrawCellText(HDC dc, const RECT& cell, const std::wstring& text,
                  const std::array<HFONT, 2>& fallbackFonts, COLORREF foreground, COLORREF background) {
    constexpr UINT flags = ETO_OPAQUE | ETO_CLIPPED;
    const auto length = static_cast<int>(text.size());
    if (length == 1 && DrawBlock(dc, cell, text.front(), foreground, background)) return;
    if (length > 1 || (length == 1 && text.front() > 0x7f && !HasGlyph(dc, text.front()))) {
        if (length == 1) {
            TEXTMETRICW originalMetrics{};
            GetTextMetricsW(dc, &originalMetrics);
            for (const auto candidate : fallbackFonts) {
                if (!candidate) continue;
                const auto original = SelectObject(dc, candidate);
                if (!original || original == HGDI_ERROR) continue;
                const bool supported = HasGlyph(dc, text.front());
                if (supported) DrawFallbackGlyph(dc, cell, text.front(), cell.top + originalMetrics.tmAscent);
                SelectObject(dc, original);
                if (supported) return;
            }
        }
        SCRIPT_STRING_ANALYSIS analysis = nullptr;
        if (ScriptStringAnalyse(dc, text.data(), length, 0, -1, SSA_GLYPHS | SSA_FALLBACK | SSA_LINK,
                                0, nullptr, nullptr, nullptr, nullptr, nullptr, &analysis) == S_OK) {
            const auto result = ScriptStringOut(analysis, cell.left, cell.top, flags, &cell, 0, 0, FALSE);
            ScriptStringFree(&analysis);
            if (result == S_OK) return;
        }
    }
    ExtTextOutW(dc, cell.left, cell.top, flags, &cell, text.data(), static_cast<UINT>(length), nullptr);
}

constexpr COLORREF ErrorAccent = RGB(245, 134, 144);
constexpr COLORREF WarningAccent = RGB(243, 201, 124);
constexpr COLORREF SuccessAccent = RGB(139, 216, 169);
constexpr COLORREF InfoAccent = RGB(143, 191, 245);
constexpr COLORREF PromptAccent = RGB(121, 211, 216);

VTermColor TerminalColor(COLORREF color) {
    VTermColor result{};
    vterm_color_rgb(&result, GetRValue(color), GetGValue(color), GetBValue(color));
    return result;
}

void SetTerminalTheme(VTerm* term, VTermScreen* screen) {
    constexpr std::array palette{
        RGB(24, 29, 27), RGB(226, 111, 123), RGB(115, 196, 148), RGB(222, 175, 100),
        RGB(119, 165, 226), RGB(196, 145, 224), RGB(103, 192, 199), RGB(203, 216, 208),
        RGB(116, 132, 123), ErrorAccent, SuccessAccent, WarningAccent,
        InfoAccent, RGB(223, 178, 249), PromptAccent, RGB(244, 249, 245)
    };
    auto state = vterm_obtain_state(term);
    for (int index = 0; index < static_cast<int>(palette.size()); ++index) {
        const auto color = TerminalColor(palette[index]);
        vterm_state_set_palette_color(state, index, &color);
    }
    const auto foreground = TerminalColor(TerminalForeground);
    const auto background = TerminalColor(TerminalBackground);
    vterm_screen_set_default_colors(screen, &foreground, &background);
}

COLORREF Blend(COLORREF from, COLORREF to, double amount) {
    const auto mix = [&](int a, int b) { return static_cast<int>(a + (b - a) * amount + 0.5); };
    return RGB(mix(GetRValue(from), GetRValue(to)), mix(GetGValue(from), GetGValue(to)), mix(GetBValue(from), GetBValue(to)));
}

COLORREF Color(VTermScreen* screen, VTermColor color) {
    vterm_screen_convert_color_to_rgb(screen, &color);
    return RGB(color.rgb.red, color.rgb.green, color.rgb.blue);
}

bool Before(VTermPos first, VTermPos second) {
    return first.row < second.row || (first.row == second.row && first.col < second.col);
}

std::wstring_view VariableName(std::wstring_view entry) {
    // Windows also stores drive working directories as entries such as =C:=C:\\path.
    return entry.substr(0, entry.find(L'=', 1));
}

int CompareInsensitive(std::wstring_view first, std::wstring_view second) {
    return CompareStringOrdinal(first.data(), static_cast<int>(first.size()),
                                second.data(), static_cast<int>(second.size()), TRUE);
}

std::wstring TerminalEnvironment() {
    std::unique_ptr<wchar_t, decltype(&FreeEnvironmentStringsW)> inherited(
        GetEnvironmentStringsW(), FreeEnvironmentStringsW);
    if (!inherited) WinError("GetEnvironmentStrings");

    std::vector<std::wstring_view> entries{L"TERM=xterm-256color"};
    for (const wchar_t* current = inherited.get(); *current;) {
        const std::wstring_view entry(current);
        if (CompareInsensitive(VariableName(entry), L"TERM") != CSTR_EQUAL) entries.push_back(entry);
        current += entry.size() + 1;
    }
    std::ranges::sort(entries, [](const auto first, const auto second) {
        return CompareInsensitive(VariableName(first), VariableName(second)) == CSTR_LESS_THAN;
    });
    std::wstring block;
    for (const auto entry : entries) {
        block.append(entry);
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}
}

Terminal::Terminal(const std::wstring& application, std::wstring command,
                   const std::wstring& directory, int rows, int columns)
    : rows_(rows), columns_(columns) {
    term_ = vterm_new(rows_, columns_);
    if (!term_) throw std::runtime_error("vterm_new");
    try {
        vterm_set_utf8(term_, 1);
        screen_ = vterm_obtain_screen(term_);
        if (!screen_) throw std::runtime_error("vterm_obtain_screen");
        static const VTermScreenCallbacks callbacks = {
            .settermprop = OnProperty,
            .sb_pushline4 = OnScroll
        };
        vterm_screen_set_callbacks(screen_, &callbacks, this);
        vterm_screen_callbacks_has_pushline4(screen_);
        vterm_screen_enable_altscreen(screen_, 1);
        vterm_screen_enable_reflow(screen_, true);
        SetTerminalTheme(term_, screen_);
        vterm_screen_reset(screen_, 1);
        vterm_output_set_callback(term_, OnOutput, this);
        Start(application, command, directory);
    } catch (...) {
        Stop();
        vterm_free(term_);
        throw;
    }
}

void Terminal::Start(const std::wstring& application, std::wstring& command,
                     const std::wstring& directory) {
    Handle consoleInput, consoleOutput, appInput, appOutput;
    if (!CreatePipe(&consoleInput.value, &appInput.value, nullptr, 0) ||
        !CreatePipe(&appOutput.value, &consoleOutput.value, nullptr, 0)) WinError("CreatePipe");
    const COORD size{static_cast<SHORT>(columns_), static_cast<SHORT>(rows_)};
    const HRESULT result = CreatePseudoConsole(size, consoleInput.value, consoleOutput.value, 0, &console_);
    if (FAILED(result)) throw std::runtime_error("CreatePseudoConsole (" + std::to_string(result) + ")");
    consoleInput.Close();
    consoleOutput.Close();
    input_ = appInput.Release();
    output_ = appOutput.Release();
    reader_ = std::thread(&Terminal::Read, this);
    writer_ = std::thread(&Terminal::Write, this);

    job_ = CreateJobObjectW(nullptr, nullptr);
    if (!job_) WinError("CreateJobObject");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        WinError("SetInformationJobObject");

    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<BYTE> storage(bytes);
    const auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &bytes))
        WinError("InitializeProcThreadAttributeList");
    struct AttributeList {
        LPPROC_THREAD_ATTRIBUTE_LIST value;
        ~AttributeList() { DeleteProcThreadAttributeList(value); }
    } cleanup{attributes};
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                   console_, sizeof(console_), nullptr, nullptr))
        WinError("UpdateProcThreadAttribute");
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    // Force the child to use the pseudoconsole even when this host was launched with redirected I/O.
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = INVALID_HANDLE_VALUE;
    startup.StartupInfo.hStdOutput = INVALID_HANDLE_VALUE;
    startup.StartupInfo.hStdError = INVALID_HANDLE_VALUE;
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION process{};
    auto environment = TerminalEnvironment();
    if (!CreateProcessW(application.empty() ? nullptr : application.c_str(), command.data(),
                        nullptr, nullptr, FALSE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
                        environment.data(), directory.c_str(), &startup.StartupInfo, &process))
        WinError("CreateProcess");
    process_ = process.hProcess;
    Handle thread{process.hThread};
    if (!AssignProcessToJobObject(job_, process_)) WinError("AssignProcessToJobObject");
    if (ResumeThread(thread.value) == static_cast<DWORD>(-1)) WinError("ResumeThread");
}

Terminal::~Terminal() {
    Stop();
    vterm_free(term_);
}

void Terminal::Stop() {
    {
        const std::scoped_lock lock(inputMutex_, outputMutex_);
        stopping_ = true;
    }
    inputReady_.notify_one();
    outputReady_.notify_one();
    if (job_) CloseHandle(job_);
    if (process_ && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT) TerminateProcess(process_, 1);
    if (console_) ClosePseudoConsole(console_);
    if (writer_.joinable()) writer_.join();
    if (input_) CloseHandle(input_);
    if (reader_.joinable()) reader_.join();
    if (output_) CloseHandle(output_);
    if (process_) CloseHandle(process_);
}

void Terminal::Read() {
    char buffer[8192];
    DWORD count = 0;
    while (ReadFile(output_, buffer, sizeof(buffer), &count, nullptr) && count) {
        std::unique_lock lock(outputMutex_);
        outputReady_.wait(lock, [&] { return stopping_ || pendingOutput_.size() < 1024 * 1024; });
        if (!stopping_) pendingOutput_.append(buffer, count);
    }
}

void Terminal::Write() {
    for (;;) {
        std::string bytes;
        {
            std::unique_lock lock(inputMutex_);
            inputReady_.wait(lock, [&] { return stopping_ || !pendingInput_.empty(); });
            if (stopping_) return;
            bytes.swap(pendingInput_);
        }
        size_t offset = 0;
        while (offset < bytes.size()) {
            DWORD count = 0;
            const auto length = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 8192));
            if (!WriteFile(input_, bytes.data() + offset, length, &count, nullptr) || !count) return;
            offset += count;
        }
    }
}

bool Terminal::Update() {
    std::string bytes;
    {
        const std::scoped_lock lock(outputMutex_);
        bytes.swap(pendingOutput_);
    }
    outputReady_.notify_one();
    if (bytes.empty()) return false;
    lastOutput_ = GetTickCount64();
    ++outputVersion_;
    vterm_input_write(term_, bytes.data(), bytes.size());
    vterm_screen_flush_damage(screen_);
    return true;
}

bool Terminal::Running() const {
    return process_ && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT;
}

// The process snapshot is the costliest thing the 450 ms tick did, and the answer changes slowly.
DWORD Terminal::Subprocesses() const {
    const auto now = GetTickCount64();
    if (subprocessAt_ && now - subprocessAt_ < 2000) return subprocessValue_;
    subprocessValue_ = ComputeSubprocesses();
    subprocessAt_ = now;
    return subprocessValue_;
}

DWORD Terminal::ComputeSubprocesses() const {
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
    if (!QueryInformationJobObject(job_, JobObjectBasicAccountingInformation,
                                   &accounting, sizeof(accounting), nullptr)) return 0;
    const DWORD root = Running() ? 1 : 0;
    if (accounting.ActiveProcesses <= root) return 0;

    std::vector<BYTE> storage(sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 256 * sizeof(ULONG_PTR));
    auto list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(storage.data());
    if (!QueryInformationJobObject(job_, JobObjectBasicProcessIdList, list,
                                   static_cast<DWORD>(storage.size()), nullptr)) return 0;
    struct Entry { std::wstring name; DWORD parent; };
    std::unordered_map<DWORD, Entry> all;
    Handle snapshot{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)};
    if (snapshot.value == INVALID_HANDLE_VALUE) { snapshot.value = nullptr; return 0; }
    PROCESSENTRY32W entry{sizeof(entry)};
    for (bool more = Process32FirstW(snapshot.value, &entry); more; more = Process32NextW(snapshot.value, &entry))
        all[entry.th32ProcessID] = {entry.szExeFile, entry.th32ParentProcessID};
    const auto lower = [](std::wstring value) {
        for (auto& c : value) c = static_cast<wchar_t>(std::towlower(c));
        return value;
    };
    // Services every session keeps open: console hosts, our own MCP/status helper, headroom, Codex helpers.
    constexpr std::wstring_view helpers[] = {L"conhost.exe", L"openconsole.exe", L"miterminal.exe", L"headroom.exe",
                                             L"node_repl.exe", L"codex-code-mode-host.exe", L"codex-exec-server.exe"};
    wchar_t module[MAX_PATH]{};
    GetModuleFileNameW(nullptr, module, ARRAYSIZE(module));
    const auto ownName = lower(std::wstring(wcsrchr(module, L'\\') ? wcsrchr(module, L'\\') + 1 : module));
    DWORD tasks = 0;
    for (DWORD index = 0; index < list->NumberOfProcessIdsInList; ++index) {
        const auto pid = static_cast<DWORD>(list->ProcessIdList[index]);
        if (process_ && pid == GetProcessId(process_)) continue;
        const auto found = all.find(pid);
        if (found == all.end()) continue;
        const auto name = lower(found->second.name);
        bool helper = name == ownName || std::ranges::find(helpers, name) != std::end(helpers);
        if (!helper && name == L"python.exe") {
            const auto parent = all.find(found->second.parent);
            helper = parent != all.end() && lower(parent->second.name) == L"headroom.exe";
        }
        if (!helper) ++tasks;
    }
    return tasks;
}

void Terminal::ScrapeUsage(Usage& usage) const {
    // Same screen as last time: same footer, nothing to parse.
    if (usageVersion_ != outputVersion_) {
        usageVersion_ = outputVersion_;
        static const std::wregex context(LR"(context\s+(\d+)%\s+left)", std::regex::icase);
        static const std::wregex five(LR"(\b5h(?:\s+limit)?:?\s+(\d+)%\s+left)", std::regex::icase);
        static const std::wregex week(LR"(\bweekly(?:\s+limit)?:?\s+(\d+)%\s+left)", std::regex::icase);
        static const std::wregex resets(LR"(resets\s+at\s+(\d{1,2}:\d{2}))", std::regex::icase);
        const auto text = ReadText({std::max(0, rows_ - 6), 0}, {rows_ - 1, columns_}, false);
        usageCache_ = Usage{};
        const auto find = [&](const std::wregex& pattern, double& target) {
            std::wsmatch match;
            if (std::regex_search(text, match, pattern)) target = std::stod(match[1].str());
        };
        find(context, usageCache_.contextLeft);
        find(five, usageCache_.fiveLeft);
        find(week, usageCache_.weekLeft);
        std::wsmatch reset;
        if (std::regex_search(text, reset, resets)) usageCache_.fiveReset = reset[1].str();
    }
    if (usageCache_.contextLeft >= 0) usage.contextLeft = usageCache_.contextLeft;
    if (usageCache_.fiveLeft >= 0) usage.fiveLeft = usageCache_.fiveLeft;
    if (usageCache_.weekLeft >= 0) usage.weekLeft = usageCache_.weekLeft;
    if (!usageCache_.fiveReset.empty()) usage.fiveReset = usageCache_.fiveReset;
}

const std::vector<std::wstring>& Terminal::PreviewLines(int count) const {
    if (previewVersion_ == outputVersion_ && previewCount_ == count) return previewCache_;
    previewVersion_ = outputVersion_;
    previewCount_ = count;
    previewCache_.clear();
    const auto rowText = [&](int row) { return ReadText({row, 0}, {row, columns_}, false); };
    // Stop above the input prompt of the CLI (its lowest "›"/"❯" line) so the footer never shows up.
    int last = rows_ - 1;
    for (int row = rows_ - 1; row >= 0; --row) {
        const auto text = rowText(row);
        const auto first = text.find_first_not_of(L" \t\u00a0");
        if (first != std::wstring::npos && (text[first] == L'\u203a' || text[first] == L'\u276f')) { last = row - 1; break; }
    }
    for (int row = last; row >= 0 && static_cast<int>(previewCache_.size()) < count; --row) {
        auto text = rowText(row);
        // Box drawing, block elements and braille (the CLIs' logos and frames) are noise in a preview.
        for (auto& value : text)
            if (value == 0 || value == 0xa0 || (value >= 0x2500 && value <= 0x259f) || (value >= 0x2800 && value <= 0x28ff)) value = L' ';
        const auto first = text.find_first_not_of(L' ');
        if (first == std::wstring::npos) continue;
        text.erase(0, first);
        if (std::ranges::none_of(text, [](wchar_t value) { return std::iswalnum(value) != 0; })) continue;
        previewCache_.push_back(std::move(text));
    }
    std::ranges::reverse(previewCache_);
    return previewCache_;
}

const std::wstring& Terminal::ScreenTail() const {
    if (tailVersion_ == outputVersion_) return tailCache_;
    tailVersion_ = outputVersion_;
    auto screen = ReadText({0, 0}, {rows_ - 1, columns_}, false);
    const auto last = screen.find_last_not_of(L" \r\n\t");
    tailCache_.clear();
    if (last == std::wstring::npos) return tailCache_;
    screen.resize(last + 1);
    const auto start = screen.size() > 1200 ? screen.size() - 1200 : 0;
    tailCache_.assign(screen, start, std::wstring::npos);
    // Claude Code places the cursor instead of writing spaces (NUL) and uses U+00A0 after its prompt mark.
    for (auto& value : tailCache_)
        value = value == 0 || value == 0xa0 ? L' ' : static_cast<wchar_t>(std::towlower(value));
    return tailCache_;
}

TerminalActivity Terminal::Activity() const {
    if (!Running()) return TerminalActivity::Ended;
    if (!lastOutput_) return TerminalActivity::Starting;
    const std::wstring_view tail(ScreenTail());
    if (!tail.empty()) {
        const auto has = [&](std::wstring_view value) { return tail.find(value) != std::wstring_view::npos; };
        if (has(L"continue anyway? [y/n]") || has(L"do you want to run this command?") ||
            has(L"allow this action?") || has(L"press enter to continue"))
            return TerminalActivity::Waiting;
        if (has(L"esc to interrupt") || has(L"esc to cancel") || has(L"esc to stop"))
            return TerminalActivity::Running;
        if (GetTickCount64() - lastOutput_ >= 900) {
            for (const auto marker : {L"›", L"❯"}) {
                const auto position = tail.rfind(marker);
                if (position == std::wstring_view::npos) continue;
                const auto previous = tail.find_last_not_of(L" \t", position == 0 ? 0 : position - 1);
                if (position == 0 || previous == std::wstring_view::npos || tail[previous] == L'\n')
                    return TerminalActivity::Waiting;
            }
        }
    }
    if (GetTickCount64() - lastOutput_ < 2200) return TerminalActivity::Running;
    return TerminalActivity::Quiet;
}

// A permission question (Claude Code or Codex) is on screen. Plain wording such as "Do you want to ...?" also
// appears in ordinary conversation, so it only counts next to an option marker of the same screen.
bool Terminal::NeedsApproval() const {
    if (!Running()) return false;
    const std::wstring_view tail(ScreenTail());
    if (tail.empty()) return false;
    const auto has = [&](std::wstring_view value) { return tail.find(value) != std::wstring_view::npos; };
    if (has(L"[y/n]") || has(L"(y/n)") || has(L"allow this action") || has(L"yes, proceed") ||
        has(L"continue anyway") || has(L"yes, i trust this folder"))
        return true;
    if (has(L"do you want to") || has(L"would you like to"))
        return has(L"1. yes") || has(L"esc to cancel") || has(L"enter to confirm") || has(L"enter to select");
    return false;
}

bool Terminal::ScreenBlocksDelivery() const {
    const std::wstring_view tail(ScreenTail());
    if (tail.empty()) return true;
    const auto has = [&](std::wstring_view value) { return tail.find(value) != std::wstring_view::npos; };
    for (const auto marker : {L"esc to interrupt", L"esc to cancel", L"esc to stop", L"[y/n]", L"(y/n)",
                              L"allow this", L"press enter", L"enter to select", L"enter to confirm",
                              L"to navigate", L"yes, proceed", L"1. yes", L"yes, i trust this folder"})
        if (has(marker)) return true;
    // "Do you want to ...?" alone is just conversation; with an option marker it is a question waiting for you.
    return (has(L"do you want") || has(L"would you like to")) &&
           (has(L"1. yes") || has(L"esc to cancel") || has(L"enter to confirm") || has(L"enter to select"));
}

Terminal::PromptLine Terminal::FindPrompt() const {
    VTermPos cursor{};
    vterm_state_get_cursorpos(vterm_obtain_state(term_), &cursor);
    if (cursor.row < 0 || cursor.row >= rows_) return {};
    std::wstring line;
    for (int column = 0; column < columns_; ++column) {
        const auto character = Cell(cursor.row, column).chars[0];
        line += (!character || character == UINT32_MAX || character == 0xa0 || character > 0xffff)
            ? L' ' : static_cast<wchar_t>(character);
    }
    const auto isBorder = [](wchar_t value) { return value == L'│' || value == L'┃' || value == L'║'; };
    size_t marker = 0;
    while (marker < line.size() && (line[marker] == L' ' || isBorder(line[marker]))) ++marker;
    if (marker >= line.size() || (line[marker] != L'›' && line[marker] != L'❯' && line[marker] != L'>')) return {};
    if (marker + 1 < line.size() && line[marker + 1] != L' ') return {};
    // An empty field has the cursor right after the marker; a draft pushes it further right.
    const auto column = static_cast<size_t>(cursor.col);
    if (column != marker + 1 && column != marker + 2) return {};
    auto rest = marker + 2 <= line.size() ? line.substr(marker + 2) : std::wstring{};
    while (!rest.empty() && (rest.back() == L' ' || isBorder(rest.back()))) rest.pop_back();
    const auto first = rest.find_first_not_of(L' ');
    PromptLine result{true, false, first != std::wstring::npos};
    result.menu = result.hasText && iswdigit(rest[first]) && rest.find(L'.', first) == first + 1;
    return result;
}

bool Terminal::ReadyForDelivery() {
    constexpr ULONGLONG QuietOutput = 1500, UserIdle = 4000;
    if (!Running() || !lastOutput_) return false;
    const auto now = GetTickCount64();
    if (now - lastOutput_ < QuietOutput) return false;
    if (lastUserInput_ && now - lastUserInput_ < UserIdle) return false;
    if (ScreenBlocksDelivery()) return false;
    const auto prompt = FindPrompt();
    if (!prompt.found || prompt.menu) return false;
    if (!prompt.hasText) {
        draftTouched_ = false;
        return true;
    }
    // Text after the marker with the cursor at its start is the CLI placeholder, unless the user typed.
    return !draftTouched_;
}

bool Terminal::ScreenContains(const wchar_t* text) const {
    return ReadText({0, 0}, {rows_ - 1, columns_}, true).find(text) != std::wstring::npos;
}

bool Terminal::SafeToSubmit(ULONGLONG since) const {
    return Running() && lastUserInput_ <= since && !ScreenBlocksDelivery();
}

void Terminal::Inject(const wchar_t* text) {
    SendPaste(text);
}

void Terminal::InjectEnter() {
    vterm_keyboard_key(term_, VTERM_KEY_ENTER, VTERM_MOD_NONE);
}

void Terminal::Resize(int rows, int columns) {
    if (rows == rows_ && columns == columns_) return;
    Update();
    if (FAILED(ResizePseudoConsole(console_, {static_cast<SHORT>(columns), static_cast<SHORT>(rows)}))) return;
    const bool widthChanged = columns != columns_;
    ClearSelection();
    vterm_set_size(term_, rows, columns);
    if (widthChanged) ReflowHistory(columns);
    rows_ = rows;
    columns_ = columns;
    ++outputVersion_;
}

void Terminal::ReflowHistory(int columns) {
    std::deque<HistoryLine> reflowed;
    std::vector<VTermScreenCell> line;
    bool continuation = false;
    const auto push = [&] {
        reflowed.push_back({std::move(line), continuation});
        line.clear();
    };
    for (size_t row = 0; row < history_.size(); ++row) {
        const auto& saved = history_[row];
        const bool continues = row + 1 < history_.size() && history_[row + 1].continuation;
        if (row == 0) continuation = saved.continuation;
        // Padding at the end of a stored row is not part of the text.
        size_t end = saved.cells.size();
        while (end && !saved.cells[end - 1].chars[0] &&
               VTERM_COLOR_IS_DEFAULT_BG(&saved.cells[end - 1].bg)) --end;
        for (size_t column = 0; column < end;) {
            const auto& cell = saved.cells[column];
            const auto width = cell.width == 2 && column + 1 < end ? 2u : 1u;
            if (line.size() + width > static_cast<size_t>(columns)) {
                push();
                continuation = true;
            }
            line.insert(line.end(), saved.cells.begin() + column, saved.cells.begin() + column + width);
            column += width;
        }
        if (!continues) {
            push();
            continuation = false;
        }
    }
    if (reflowed.size() > 3000) reflowed.erase(reflowed.begin(), reflowed.end() - 3000);
    history_.swap(reflowed);
    scroll_ = std::min(scroll_, static_cast<int>(history_.size()));
}

void Terminal::Send(const char* bytes, size_t count) {
    {
        const std::scoped_lock lock(inputMutex_);
        pendingInput_.append(bytes, count);
    }
    inputReady_.notify_one();
}

void Terminal::OnOutput(const char* bytes, size_t count, void* data) {
    static_cast<Terminal*>(data)->Send(bytes, count);
}

int Terminal::OnProperty(VTermProp property, VTermValue* value, void* data) {
    auto& terminal = *static_cast<Terminal*>(data);
    if (property == VTERM_PROP_CURSORVISIBLE) terminal.cursorVisible_ = value->boolean;
    if (property == VTERM_PROP_CURSORSHAPE) terminal.cursorShape_ = value->number;
    if (property == VTERM_PROP_MOUSE) terminal.mouseMode_ = value->number;
    if (property == VTERM_PROP_ALTSCREEN) {
        terminal.scroll_ = 0;
        terminal.ClearSelection();
    }
    return 1;
}

int Terminal::OnScroll(int columns, const VTermScreenCell* cells, bool continuation, void* data) {
    auto& terminal = *static_cast<Terminal*>(data);
    auto& history = terminal.history_;
    history.push_back({{cells, cells + columns}, continuation});
    if (history.size() > 3000) history.pop_front();
    if (terminal.scroll_ > 0) terminal.Scroll(1);
    if (terminal.selection_) {
        const int oldest = -static_cast<int>(history.size());
        auto& [anchor, end] = *terminal.selection_;
        if (--anchor.row < oldest) anchor = {oldest, 0};
        if (--end.row < oldest) end = {oldest, 0};
    }
    return 1;
}

void Terminal::NoteUserInput(bool draft) {
    lastUserInput_ = GetTickCount64();
    if (draft) draftTouched_ = true;
}

void Terminal::Key(VTermKey key, VTermModifier modifiers) {
    NoteUserInput(false);
    if (key == VTERM_KEY_ENTER) draftTouched_ = false;
    scroll_ = 0;
    ClearSelection();
    vterm_keyboard_key(term_, key, modifiers);
}

void Terminal::Character(wchar_t value, VTermModifier modifiers) {
    if (value >= 0xd800 && value <= 0xdbff) {
        highSurrogate_ = value;
        return;
    }
    uint32_t codepoint = value;
    if (value >= 0xdc00 && value <= 0xdfff && highSurrogate_)
        codepoint = 0x10000 + ((highSurrogate_ - 0xd800) << 10) + (value - 0xdc00);
    highSurrogate_ = 0;
    // Ctrl+C and Ctrl+U clear the field in both CLIs; other control characters leave it alone.
    NoteUserInput(codepoint >= 0x20);
    if (codepoint == 0x03 || codepoint == 0x15) draftTouched_ = false;
    scroll_ = 0;
    ClearSelection();
    vterm_keyboard_unichar(term_, codepoint, modifiers);
}

void Terminal::Paste(const wchar_t* text) {
    NoteUserInput(true);
    SendPaste(text);
}

void Terminal::SendPaste(const wchar_t* text) {
    const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return;
    std::string bytes(length, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, bytes.data(), length, nullptr, nullptr);
    scroll_ = 0;
    ClearSelection();
    vterm_keyboard_start_paste(term_);
    Send(bytes.data(), bytes.size() - 1);
    vterm_keyboard_end_paste(term_);
}

void Terminal::Scroll(int lines) {
    scroll_ = std::clamp(scroll_ + lines, 0, static_cast<int>(history_.size()));
}

bool Terminal::ReportsMouse() const {
    return scroll_ == 0 && mouseMode_ != VTERM_PROP_MOUSE_NONE;
}

void Terminal::MouseMove(int row, int column, VTermModifier modifiers) {
    vterm_mouse_move(term_, std::clamp(row, 0, rows_ - 1), std::clamp(column, 0, columns_ - 1), modifiers);
}

void Terminal::MouseButton(int button, bool down, VTermModifier modifiers) {
    NoteUserInput(false);
    vterm_mouse_button(term_, button, down, modifiers);
}

VTermPos Terminal::SelectionPoint(int row, int column) const {
    row = std::clamp(row, 0, rows_ - 1) - scroll_;
    column = std::clamp(column, 0, columns_);
    if (column > 0 && column < columns_ && Cell(row, column).chars[0] == UINT32_MAX) --column;
    return {row, column};
}

void Terminal::BeginSelection(int row, int column) {
    const auto point = SelectionPoint(row, column);
    selection_ = Selection{point, point};
}

void Terminal::ExtendSelection(int row, int column) {
    if (selection_) selection_->end = SelectionPoint(row, column);
}

void Terminal::ClearSelection() {
    selection_.reset();
}

bool Terminal::HasSelection() const {
    return selection_ && vterm_pos_cmp(selection_->anchor, selection_->end) != 0;
}

std::wstring Terminal::SelectedText() const {
    if (!HasSelection()) return {};
    const auto [anchor, end] = *selection_;
    if (Before(end, anchor)) return ReadText(end, anchor, true);
    return ReadText(anchor, end, true);
}

VTermScreenCell Terminal::Cell(int row, int column) const {
    VTermScreenCell cell{};
    cell.fg = TerminalColor(TerminalForeground);
    cell.bg = TerminalColor(TerminalBackground);
    if (row >= 0) {
        vterm_screen_get_cell(screen_, {row, column}, &cell);
    } else {
        const auto& line = history_[static_cast<int>(history_.size()) + row].cells;
        if (column < static_cast<int>(line.size())) cell = line[column];
    }
    return cell;
}

Terminal::TextAccent Terminal::AccentForLine(int row) const {
    if (IsContinuation(row)) return {};
    int first = 0;
    while (first < std::min(columns_, 8) && Cell(row, first).chars[0] == L' ') ++first;
    if (first >= columns_) return {};

    const auto marker = Cell(row, first).chars[0];
    if (marker == L'›' || marker == L'❯') {
        const auto next = first + 1 < columns_ ? Cell(row, first + 1).chars[0] : 0;
        if (!next || next == L' ') return {first, first + 1, PromptAccent};
    }

    struct Label { std::wstring_view text; COLORREF color; };
    constexpr Label labels[] = {
        {L"error:", ErrorAccent}, {L"[error]", ErrorAccent}, {L"erro:", ErrorAccent},
        {L"warning:", WarningAccent}, {L"[warn]", WarningAccent}, {L"[warning]", WarningAccent},
        {L"aviso:", WarningAccent},
        {L"success:", SuccessAccent}, {L"[success]", SuccessAccent}, {L"sucesso:", SuccessAccent},
        {L"info:", InfoAccent}, {L"[info]", InfoAccent}
    };
    wchar_t prefix[9]{};
    int length = 0;
    for (; length < std::min<int>(columns_ - first, ARRAYSIZE(prefix)); ++length) {
        const auto character = Cell(row, first + length).chars[0];
        if (!character || character > 0xffff) break;
        prefix[length] = static_cast<wchar_t>(character);
    }
    for (const auto& label : labels) {
        const auto size = static_cast<int>(label.text.size());
        if (size <= length && CompareInsensitive({prefix, label.text.size()}, label.text) == CSTR_EQUAL)
            return {first, first + size, label.color};
    }
    return {};
}

void Terminal::Draw(HDC dc, int cellWidth, int cellHeight, bool focused,
                    const std::array<HFONT, 4>& fonts, const std::array<HFONT, 2>& fallbackFonts) const {
    SetBkMode(dc, OPAQUE);
    VTermPos cursor{};
    vterm_state_get_cursorpos(vterm_obtain_state(term_), &cursor);
    const bool showCursor = !scroll_ && cursorVisible_ && Running();
    const bool selected = HasSelection();
    auto selection = selection_.value_or(Selection{});
    if (Before(selection.end, selection.anchor)) std::swap(selection.anchor, selection.end);
    HFONT activeFont = fonts.front();
    for (int row = 0; row < rows_; ++row) {
        const auto accent = AccentForLine(row - scroll_);
        for (int column = 0; column < columns_; ++column) {
            const auto cell = Cell(row - scroll_, column);
            if (cell.chars[0] == UINT32_MAX) continue;
            const int width = std::max<int>(1, cell.width);
            auto foreground = VTERM_COLOR_IS_DEFAULT_FG(&cell.fg) ? TerminalForeground : Color(screen_, cell.fg);
            auto background = VTERM_COLOR_IS_DEFAULT_BG(&cell.bg) ? TerminalBackground : Color(screen_, cell.bg);
            if (column >= accent.first && column < accent.last && !cell.attrs.reverse &&
                VTERM_COLOR_IS_DEFAULT_FG(&cell.fg) && VTERM_COLOR_IS_DEFAULT_BG(&cell.bg))
                foreground = accent.color;
            if (cell.attrs.reverse) std::swap(foreground, background);
            // Faint text (SGR 2) is how both CLIs draw placeholders and suggestions.
            if (cell.attrs.small) foreground = Blend(foreground, background, 0.55);
            if (selected && Before({row - scroll_, column}, selection.end) &&
                Before(selection.anchor, {row - scroll_, column + width})) {
                foreground = RGB(239, 249, 243);
                background = RGB(36, 85, 65);
            }
            const bool blockCursor = showCursor && focused && cursorShape_ == VTERM_PROP_CURSORSHAPE_BLOCK;
            if (blockCursor && row == cursor.row && cursor.col >= column && cursor.col < column + width) {
                foreground = TerminalBackground;
                background = TerminalCursor;
            }
            SetTextColor(dc, foreground);
            SetBkColor(dc, background);
            const auto variant = static_cast<unsigned>(cell.attrs.bold) + 2u * cell.attrs.italic;
            const auto font = fonts[variant] ? fonts[variant] : fonts.front();
            if (font && font != activeFont) {
                SelectObject(dc, font);
                activeFont = font;
            }
            std::wstring text;
            if (!cell.attrs.conceal) {
                for (const auto character : cell.chars) {
                    if (!character) break;
                    AppendCharacter(text, character);
                }
            }
            const int x = column * cellWidth;
            const int y = row * cellHeight;
            const RECT area{x, y, x + width * cellWidth, y + cellHeight};
            DrawCellText(dc, area, text, fallbackFonts, foreground, background);
            if (!cell.attrs.conceal && (cell.attrs.underline || cell.attrs.strike)) {
                const int line = cell.attrs.underline ? area.bottom - 2 : y + cellHeight / 2;
                const RECT underline{x, line, area.right, line + 1};
                SetBkColor(dc, foreground);
                ExtTextOutW(dc, x, line, ETO_OPAQUE, &underline, nullptr, 0, nullptr);
            }
        }
    }
    if (activeFont != fonts.front() && fonts.front()) SelectObject(dc, fonts.front());
    if (showCursor && (!focused || cursorShape_ != VTERM_PROP_CURSORSHAPE_BLOCK)) {
        const int x = cursor.col * cellWidth;
        const int y = cursor.row * cellHeight;
        RECT caret{x, y, x + cellWidth, y + cellHeight};
        const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, focused ? TerminalCursor : RGB(89, 137, 109));
        if (!focused) {
            FrameRect(dc, &caret, brush);
        } else {
            if (cursorShape_ == VTERM_PROP_CURSORSHAPE_UNDERLINE) caret.top = caret.bottom - 2;
            else caret.right = caret.left + 2;
            FillRect(dc, &caret, brush);
        }
    }
}

bool Terminal::IsContinuation(int row) const {
    if (row < 0) return history_[static_cast<int>(history_.size()) + row].continuation;
    return vterm_state_get_lineinfo(vterm_obtain_state(term_), row)->continuation;
}

std::wstring Terminal::ReadText(VTermPos first, VTermPos last, bool joinWrapped) const {
    std::wstring text;
    for (int row = first.row; row <= last.row; ++row) {
        const int begin = row == first.row ? first.col : 0;
        const int end = row == last.row ? last.col : columns_;
        const auto lineStart = text.size();
        for (int column = begin; column < end; ++column) {
            const auto cell = Cell(row, column);
            if (!cell.chars[0]) text += L' ';
            else for (const auto character : cell.chars) {
                if (!character) break;
                AppendCharacter(text, character);
            }
        }
        const bool nextIsWrapped = row < last.row && joinWrapped && IsContinuation(row + 1);
        if (!nextIsWrapped && (row < last.row || !joinWrapped))
            while (text.size() > lineStart && text.back() == L' ') text.pop_back();
        if (row < last.row && !nextIsWrapped) text += L"\r\n";
    }
    return text;
}

std::wstring Terminal::VisibleText() const {
    return ReadText({-scroll_, 0}, {rows_ - 1 - scroll_, columns_}, false) + L"\r\n";
}
