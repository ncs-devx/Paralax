#pragma once

#include <windows.h>
#include <vterm.h>

#include "usage.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

inline COLORREF TerminalBackground = RGB(12, 14, 15);
inline COLORREF TerminalForeground = RGB(222, 230, 224);
inline COLORREF TerminalCursor = RGB(143, 236, 183);

enum class TerminalActivity { Starting, Running, Waiting, Quiet, Ended };

class Terminal {
public:
    Terminal(const std::wstring& application, std::wstring command,
             const std::wstring& directory, int rows, int columns);
    ~Terminal();
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;

    bool Update();
    bool Running() const;
    // Work started by the CLI. Helper services (MCP servers, console hosts) are not counted.
    DWORD Subprocesses() const;
    // Reads the Codex footer ("Context 94% left · 5h 80% left · weekly 83% left").
    void ScrapeUsage(Usage& usage) const;
    TerminalActivity Activity() const;
    // The CLI is showing a permission question (Claude Code or Codex) and waits for a choice.
    bool NeedsApproval() const;
    void Resize(int rows, int columns);
    void Key(VTermKey key, VTermModifier modifiers);
    void Character(wchar_t value, VTermModifier modifiers);
    void Paste(const wchar_t* text);
    // Delivery by the application itself: never counts as user activity.
    bool ReadyForDelivery();
    bool SafeToSubmit(ULONGLONG since) const;
    bool ScreenContains(const wchar_t* text) const;
    void Inject(const wchar_t* text);
    void InjectEnter();
    ULONGLONG LastUserInput() const { return lastUserInput_; }
    void Scroll(int lines);
    bool ReportsMouse() const;
    void MouseMove(int row, int column, VTermModifier modifiers);
    void MouseButton(int button, bool down, VTermModifier modifiers);
    void BeginSelection(int row, int column);
    void ExtendSelection(int row, int column);
    void ClearSelection();
    bool HasSelection() const;
    std::wstring SelectedText() const;
    void Draw(HDC dc, int cellWidth, int cellHeight, bool focused,
              const std::array<HFONT, 4>& fonts = {},
              const std::array<HFONT, 2>& fallbackFonts = {}) const;
    std::wstring VisibleText() const;

private:
    void Start(const std::wstring& application, std::wstring& command, const std::wstring& directory);
    void Stop();
    void Read();
    void Write();
    void Send(const char* bytes, size_t count);
    static void OnOutput(const char* bytes, size_t count, void* data);
    static int OnProperty(VTermProp property, VTermValue* value, void* data);
    static int OnScroll(int columns, const VTermScreenCell* cells, bool continuation, void* data);
    VTermPos SelectionPoint(int row, int column) const;
    std::wstring ReadText(VTermPos first, VTermPos last, bool joinWrapped) const;
    bool IsContinuation(int row) const;
    void ReflowHistory(int columns);
    VTermScreenCell Cell(int row, int column) const;
    struct PromptLine { bool found = false; bool menu = false; bool hasText = false; };
    PromptLine FindPrompt() const;
    bool ScreenBlocksDelivery() const;
    // Last 1200 characters of the visible screen, lowercase, NUL/NBSP as spaces; re-read only when new output came.
    const std::wstring& ScreenTail() const;
    DWORD ComputeSubprocesses() const;
public:
    // Last text lines of the conversation (above the input prompt), for the Home dashboard; cached per output.
    const std::vector<std::wstring>& PreviewLines(int count) const;
private:
    void SendPaste(const wchar_t* text);
    void NoteUserInput(bool draft);

    struct TextAccent {
        int first = 0;
        int last = 0;
        COLORREF color = TerminalForeground;
    };
    TextAccent AccentForLine(int row) const;

    struct HistoryLine {
        std::vector<VTermScreenCell> cells;
        bool continuation;
    };
    struct Selection {
        VTermPos anchor;
        VTermPos end;
    };
    HPCON console_ = nullptr;
    HANDLE process_ = nullptr;
    HANDLE job_ = nullptr;
    HANDLE input_ = nullptr;
    HANDLE output_ = nullptr;
    std::thread reader_;
    std::thread writer_;
    std::mutex outputMutex_;
    std::mutex inputMutex_;
    std::condition_variable outputReady_;
    std::condition_variable inputReady_;
    std::string pendingOutput_;
    std::string pendingInput_;
    std::atomic<bool> stopping_ = false;
    VTerm* term_ = nullptr;
    VTermScreen* screen_ = nullptr;
    std::deque<HistoryLine> history_;
    std::optional<Selection> selection_;
    int rows_;
    int columns_;
    int scroll_ = 0;
    bool cursorVisible_ = true;
    ULONGLONG lastOutput_ = 0;
    ULONGLONG outputVersion_ = 1;                  // bumped by every output chunk and resize
    mutable ULONGLONG tailVersion_ = 0, usageVersion_ = 0;
    mutable std::wstring tailCache_;
    mutable std::vector<std::wstring> previewCache_;
    mutable ULONGLONG previewVersion_ = 0;
    mutable int previewCount_ = 0;
    mutable Usage usageCache_;
    mutable ULONGLONG subprocessAt_ = 0;
    mutable DWORD subprocessValue_ = 0;
    ULONGLONG lastUserInput_ = 0;
    bool draftTouched_ = false;
    int cursorShape_ = VTERM_PROP_CURSORSHAPE_BLOCK;
    int mouseMode_ = VTERM_PROP_MOUSE_NONE;
    wchar_t highSurrogate_ = 0;
};
