#pragma once

#include <cstddef>
#include <string>

namespace cairn {

// Phase-15 bounded session log buffer used by the Android JNI bridge.
//
// The JNI bridge accumulates every line drained from RuntimeSession into one
// std::string that nativeGetSessionLog() hands to Java. Before phase 15 that
// string only ever grew: with the phase-14 GPU IRQ/DPC log flood a single
// triangle.xbe run already produced 2,000+ lines (~80 KiB), and a long session
// would keep growing. SessionLogBuffer keeps only the NEWEST kMaxLines lines:
// when the cap is exceeded the oldest line is dropped and, once anything has
// been dropped, a single header line at the top says how many older lines were
// trimmed. The total number of lines never exceeds kMaxLines.
class SessionLogBuffer final {
public:
    static constexpr std::size_t kMaxLines = 400;
    static constexpr const char* kHeaderPrefix = "[SESSION] showing latest ";

    void clear() {
        text_.clear();
        lineCount_ = 0;
        trimmedLines_ = 0;
        headerPresent_ = false;
    }

    // Appends a chunk (typically one line including its trailing '\n').
    void append(const std::string& chunk) {
        if (chunk.empty()) {
            return;
        }
        text_ += chunk;
        for (const char c : chunk) {
            if (c == '\n') {
                ++lineCount_;
            }
        }
        trim();
    }

    SessionLogBuffer& operator+=(const std::string& chunk) {
        append(chunk);
        return *this;
    }
    SessionLogBuffer& operator+=(const char* chunk) {
        append(std::string(chunk));
        return *this;
    }
    SessionLogBuffer& operator+=(char c) {
        append(std::string(1, c));
        return *this;
    }
    SessionLogBuffer& operator=(const std::string& chunk) {
        clear();
        append(chunk);
        return *this;
    }

    [[nodiscard]] const std::string& text() const noexcept { return text_; }
    operator std::string() const { return text_; }

    [[nodiscard]] std::size_t lineCount() const noexcept { return lineCount_; }
    [[nodiscard]] std::size_t trimmedLines() const noexcept { return trimmedLines_; }
    [[nodiscard]] bool headerPresent() const noexcept { return headerPresent_; }
    [[nodiscard]] std::size_t size() const noexcept { return text_.size(); }
    [[nodiscard]] bool empty() const noexcept { return text_.empty(); }

private:
    void trim() {
        if (lineCount_ <= kMaxLines) {
            return;
        }
        // Drop the previous header first so body lines are counted correctly.
        if (headerPresent_) {
            dropFirstLine();
            headerPresent_ = false;
        }
        while (lineCount_ > kMaxLines - 1U) {
            if (!dropFirstLine()) {
                break;
            }
            ++trimmedLines_;
        }
        // Re-add the single explanatory header line (counts toward the cap).
        text_.insert(0, std::string(kHeaderPrefix) + "399 log lines (" + std::to_string(trimmedLines_) +
                            " older lines trimmed)\n");
        ++lineCount_;
        headerPresent_ = true;
    }

    bool dropFirstLine() {
        const std::size_t pos = text_.find('\n');
        if (pos == std::string::npos) {
            return false;
        }
        text_.erase(0, pos + 1U);
        --lineCount_;
        return true;
    }

    std::string text_;
    std::size_t lineCount_ = 0;
    std::size_t trimmedLines_ = 0;
    bool headerPresent_ = false;
};

}  // namespace cairn
