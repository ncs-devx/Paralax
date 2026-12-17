#pragma once

#include <windows.h>

#include <filesystem>
#include <string>

// Codex keeps one rollout file per conversation under ~/.codex/sessions. Its token_count events carry
// the account limits (with the reset time, which the footer does not show) and the context size.
struct CodexSnapshot {
    bool valid = false;
    double fiveLeft = -1, weekLeft = -1;
    long long fiveResetAt = 0, weekResetAt = 0;
    long long contextTokens = -1, contextSize = -1;
};

class CodexLog {
public:
    explicit CodexLog(std::wstring folder);
    ~CodexLog();
    CodexLog(const CodexLog&) = delete;
    CodexLog& operator=(const CodexLog&) = delete;
    // Cheap to call often: it only touches the disk every couple of seconds.
    const CodexSnapshot& Poll();
    // Conversation id (the uuid at the end of the rollout file name); empty until the file is found.
    std::wstring ConversationId() const;
    // A resumed conversation already knows its id (the one passed to "codex resume"); it wins over the file found by folder and time.
    void Pin(std::wstring id) { pinnedId_ = std::move(id); }

private:
    void Locate();
    void Read();
    void ReadFile(const std::filesystem::path& file, bool context);
    void ReadAnyLimits();

    std::wstring folder_;
    std::filesystem::path path_;
    std::filesystem::file_time_type since_;
    ULONGLONG lastPoll_ = 0, lastLocate_ = 0, lastAny_ = 0;
    std::wstring pinnedId_;
    std::uintmax_t lastSize_ = 0;
    std::filesystem::file_time_type lastWrite_{};
    CodexSnapshot snapshot_;
};

std::wstring FormatReset(long long epoch, const wchar_t* format);
