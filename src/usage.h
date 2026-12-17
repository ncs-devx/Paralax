#pragma once

#include <string>

// What a session reports about its context window and the account limits. -1 means "unknown".
struct Usage {
    double contextLeft = -1;
    long long contextTokens = -1;
    long long contextSize = -1;
    double fiveLeft = -1;
    double weekLeft = -1;
    std::wstring fiveReset;
    std::wstring weekReset;
    bool operator==(const Usage&) const = default;
};
