#pragma once

#include <windows.h>

#include "usage.h"

#include <atomic>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

class Mailbox {
public:
    Mailbox();
    ~Mailbox();
    std::wstring Register(std::wstring name, std::wstring agent);
    void Remove(const std::wstring& token);
    void SetOnline(const std::wstring& token, bool online);
    struct Batch { std::wstring text; std::vector<unsigned> ids; };
    size_t Pending(const std::wstring& token) const;
    Usage GetUsage(const std::wstring& token) const;
    // Conversation id reported by the AI itself (Claude Code status line); empty until known.
    std::wstring Conversation(const std::wstring& token) const;
    std::optional<Batch> NextDelivery(const std::wstring& token) const;
    void MarkDelivered(const std::wstring& token, const std::vector<unsigned>& ids);
    size_t Awaiting(const std::wstring& token) const;
    std::vector<unsigned> StagedIds(const std::wstring& token) const;
    void Unstage(const std::wstring& token, const std::vector<unsigned>& ids);
    void CloseDelivered(const std::wstring& token, ULONGLONG minimumAge);
    void MarkStaged(const std::wstring& token, const std::vector<unsigned>& ids);
    std::wstring Preview(const std::wstring& token) const;
    std::wstring LaunchArguments(bool codex, const std::wstring& executable,
                                 const std::wstring& token, const std::wstring& name,
                                 bool resume = false, const std::wstring& resumeId = {}) const;
    static int ServeStatus(const std::wstring& pipeSuffix, const std::wstring& token);
    static int ServeMcp(const std::wstring& pipe, const std::wstring& token, const std::wstring& name);

private:
    enum class State { Pending, Delivered, Read };
    struct Message {
        unsigned id; std::wstring sender; std::wstring text;
        State state = State::Pending;
        ULONGLONG deliveredAt = 0;
        bool staged = false;  // text already typed into the field; never typed twice
    };
    struct Address {
        std::wstring token, name, agent;
        std::deque<Message> messages;
        bool online = true;
        Usage usage;
        std::wstring conversation;
    };
    void Listen();
    std::string Dispatch(const std::string& request);

    std::wstring pipeName_;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    std::thread worker_;
    std::atomic<bool> stopping_ = false;
    mutable std::mutex mutex_;
    std::vector<Address> addresses_;
    unsigned nextId_ = 1;
};
