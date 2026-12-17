#include "codexlog.h"
#include <picojson.h>

#include <algorithm>
#include <cwctype>
#include <ctime>
#include <fstream>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {
std::mutex claimMutex;
std::set<fs::path> claimed;

std::wstring Normal(std::wstring value) {
    for (auto& c : value) c = c == L'/' ? L'\\' : static_cast<wchar_t>(std::towlower(c));
    while (value.size() > 3 && value.back() == L'\\') value.pop_back();
    return value;
}

std::wstring Wide(const std::string& value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size);
    return result;
}

fs::path SessionsRoot() {
    wchar_t home[MAX_PATH]{};
    const auto length = GetEnvironmentVariableW(L"USERPROFILE", home, ARRAYSIZE(home));
    if (!length || length >= ARRAYSIZE(home)) return {};
    return fs::path(home) / L".codex" / L"sessions";
}

std::string ReadHead(const fs::path& file, size_t bytes) {
    std::ifstream stream(file, std::ios::binary);
    std::string data(bytes, '\0');
    stream.read(data.data(), static_cast<std::streamsize>(bytes));
    data.resize(static_cast<size_t>(stream.gcount()));
    return data;
}

std::string ReadTail(const fs::path& file, size_t bytes) {
    std::ifstream stream(file, std::ios::binary | std::ios::ate);
    if (!stream) return {};
    const auto size = static_cast<size_t>(stream.tellg());
    const auto start = size > bytes ? size - bytes : 0;
    stream.seekg(static_cast<std::streamoff>(start));
    std::string data(size - start, '\0');
    stream.read(data.data(), static_cast<std::streamsize>(data.size()));
    data.resize(static_cast<size_t>(stream.gcount()));
    return data;
}

// The first line is the session_meta; its cwd tells which folder the conversation belongs to.
std::wstring RolloutFolder(const fs::path& file) {
    const auto head = ReadHead(file, 64 * 1024);
    const auto key = head.find("\"cwd\":\"");
    if (key == std::string::npos) return {};
    std::string raw;
    for (size_t i = key + 7; i < head.size() && head[i] != '"'; ++i) {
        if (head[i] == '\\' && i + 1 < head.size()) ++i;
        raw += head[i];
    }
    return Normal(Wide(raw));
}

double Number(const picojson::value& value, const char* key) {
    if (!value.is<picojson::object>() || !value.contains(key) || !value.get(key).is<double>()) return -1;
    return value.get(key).get<double>();
}

const picojson::value& Child(const picojson::value& value, const char* key) {
    static const picojson::value none;
    return value.is<picojson::object>() && value.contains(key) ? value.get(key) : none;
}
}

std::wstring FormatReset(long long epoch, const wchar_t* format) {
    if (epoch <= 0) return {};
    const auto when = static_cast<time_t>(epoch);
    tm local{};
    wchar_t text[32]{};
    if (localtime_s(&local, &when) != 0 || !wcsftime(text, ARRAYSIZE(text), format, &local)) return {};
    return text;
}

CodexLog::CodexLog(std::wstring folder)
    : folder_(Normal(std::move(folder))), since_(fs::file_time_type::clock::now() - std::chrono::seconds(20)) {}

CodexLog::~CodexLog() {
    if (path_.empty()) return;
    const std::scoped_lock lock(claimMutex);
    claimed.erase(path_);
}

std::wstring CodexLog::ConversationId() const {
    if (!pinnedId_.empty()) return pinnedId_;
    const auto stem = path_.stem().wstring();
    return stem.size() >= 36 ? stem.substr(stem.size() - 36) : std::wstring{};
}

void CodexLog::Locate() {
    const auto root = SessionsRoot();
    std::error_code error;
    if (root.empty() || !fs::exists(root, error)) return;
    fs::path best;
    fs::file_time_type bestTime{};
    const auto consider = [&](const fs::directory_entry& entry) {
        const auto& file = entry.path();
        if (file.extension() != L".jsonl" || file.filename().wstring().rfind(L"rollout-", 0) != 0) return;
        std::error_code stamp;
        const auto written = fs::last_write_time(file, stamp);
        if (stamp || written < since_ || (!best.empty() && written <= bestTime)) return;
        {
            const std::scoped_lock lock(claimMutex);
            if (claimed.contains(file)) return;
        }
        if (RolloutFolder(file) != folder_) return;
        best = file;
        bestTime = written;
    };
    // A new conversation lives under today's folder; a resumed one is an older file that was touched again.
    const auto now = std::time(nullptr);
    for (int back = 0; back < 2; ++back) {
        const auto day = now - back * 86400;
        tm local{};
        if (localtime_s(&local, &day) != 0) continue;
        wchar_t year[8], month[4], date[4];
        wcsftime(year, 8, L"%Y", &local);
        wcsftime(month, 4, L"%m", &local);
        wcsftime(date, 4, L"%d", &local);
        const auto directory = root / year / month / date;
        for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) consider(*it);
        error.clear();
    }
    if (best.empty() && GetTickCount64() - lastLocate_ > 15000) {
        for (fs::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error)) consider(*it);
    }
    lastLocate_ = GetTickCount64();
    if (best.empty()) return;
    const std::scoped_lock lock(claimMutex);
    if (claimed.insert(best).second) path_ = best;
}

void CodexLog::ReadFile(const fs::path& file, bool wantContext) {
    const auto tail = ReadTail(file, 512 * 1024);
    // Walk the tail backwards for the last token_count event that carries each piece of data.
    size_t end = tail.size();
    bool gotLimits = false, gotContext = !wantContext;
    while (end > 0 && !(gotLimits && gotContext)) {
        const auto start = tail.rfind('\n', end - 1);
        const auto from = start == std::string::npos ? 0 : start + 1;
        const auto line = tail.substr(from, end - from);
        end = start == std::string::npos ? 0 : start;
        if (line.find("\"token_count\"") == std::string::npos) continue;
        picojson::value event;
        if (!picojson::parse(event, line).empty()) continue;
        const auto& payload = Child(event, "payload");
        const auto& info = Child(payload, "info");
        if (!gotContext && info.is<picojson::object>()) {
            const auto window = Number(info, "model_context_window");
            const auto used = Number(Child(info, "last_token_usage"), "total_tokens");
            if (window > 0 && used >= 0) {
                snapshot_.contextSize = static_cast<long long>(window);
                snapshot_.contextTokens = static_cast<long long>(used);
                gotContext = true;
            }
        }
        const auto& limits = Child(payload, "rate_limits");
        if (!gotLimits && limits.is<picojson::object>()) {
            const auto& primary = Child(limits, "primary");
            const auto& secondary = Child(limits, "secondary");
            const auto five = Number(primary, "used_percent");
            if (five >= 0) {
                snapshot_.fiveLeft = std::clamp(100 - five, 0.0, 100.0);
                snapshot_.fiveResetAt = static_cast<long long>(std::max(0.0, Number(primary, "resets_at")));
                const auto week = Number(secondary, "used_percent");
                if (week >= 0) {
                    snapshot_.weekLeft = std::clamp(100 - week, 0.0, 100.0);
                    snapshot_.weekResetAt = static_cast<long long>(std::max(0.0, Number(secondary, "resets_at")));
                }
                gotLimits = true;
            }
        }
    }
    snapshot_.valid = snapshot_.valid || gotLimits || (wantContext && gotContext);
}

void CodexLog::Read() {
    ReadFile(path_, true);
}

// The limits belong to the account, not to one conversation, so any recent rollout has them.
void CodexLog::ReadAnyLimits() {
    const auto root = SessionsRoot();
    std::error_code error;
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    const auto now = std::time(nullptr);
    for (int back = 0; back < 3; ++back) {
        const auto day = now - back * 86400;
        tm local{};
        if (localtime_s(&local, &day) != 0) continue;
        wchar_t year[8], month[4], date[4];
        wcsftime(year, 8, L"%Y", &local);
        wcsftime(month, 4, L"%m", &local);
        wcsftime(date, 4, L"%d", &local);
        for (fs::directory_iterator it(root / year / month / date, error), end; !error && it != end; it.increment(error)) {
            std::error_code stamp;
            if (it->path().extension() == L".jsonl") files.emplace_back(fs::last_write_time(it->path(), stamp), it->path());
        }
        error.clear();
    }
    std::ranges::sort(files, [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = 0; i < files.size() && i < 6 && snapshot_.fiveLeft < 0; ++i) ReadFile(files[i].second, false);
}

const CodexSnapshot& CodexLog::Poll() {
    const auto now = GetTickCount64();
    if (now - lastPoll_ < 2500) return snapshot_;
    lastPoll_ = now;
    if (path_.empty()) Locate();
    if (!path_.empty()) {
        // Read the 512 KB tail only when the file actually changed.
        std::error_code error;
        const auto size = fs::file_size(path_, error);
        const auto written = fs::last_write_time(path_, error);
        if (!error && (size != lastSize_ || written != lastWrite_)) {
            lastSize_ = size;
            lastWrite_ = written;
            Read();
        }
    }
    if (snapshot_.fiveLeft < 0 && now - lastAny_ >= 30000) {
        lastAny_ = now;
        ReadAnyLimits();
    }
    return snapshot_;
}
