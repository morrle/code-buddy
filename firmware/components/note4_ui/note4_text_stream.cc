#include "note4_text_stream.h"

#include <algorithm>
#include <cstring>

bool Note4TextStream::IsValidUtf8Text(const uint8_t* data, size_t len) {
    if (data == nullptr || len == 0) {
        return false;
    }

    size_t i = 0;
    while (i < len) {
        const uint8_t c = data[i];
        if (c < 0x80U) {
            // Allow standard text whitespace (\t, \n, \r) and printable ASCII.
            if (c == '\t' || c == '\n' || c == '\r' ||
                (c >= 0x20U && c <= 0x7EU)) {
                ++i;
                continue;
            }
            // Reject NUL (0x00), DEL (0x7F), and binary control bytes.
            return false;
        }

        // Validate multi-byte UTF-8 sequences strictly (RFC 3629).
        if (c >= 0xC2U && c <= 0xDFU) {
            if (i + 1 >= len || (data[i + 1] & 0xC0U) != 0x80U) {
                return false;
            }
            i += 2;
        } else if (c >= 0xE0U && c <= 0xEFU) {
            if (i + 2 >= len) return false;
            const uint8_t c1 = data[i + 1];
            const uint8_t c2 = data[i + 2];
            if ((c1 & 0xC0U) != 0x80U || (c2 & 0xC0U) != 0x80U) return false;
            if (c == 0xE0U && c1 < 0xA0U) return false;   // Overlong
            if (c == 0xEDU && c1 >= 0xA0U) return false;  // UTF-16 surrogates
            i += 3;
        } else if (c >= 0xF0U && c <= 0xF4U) {
            if (i + 3 >= len) return false;
            const uint8_t c1 = data[i + 1];
            const uint8_t c2 = data[i + 2];
            const uint8_t c3 = data[i + 3];
            if ((c1 & 0xC0U) != 0x80U || (c2 & 0xC0U) != 0x80U ||
                (c3 & 0xC0U) != 0x80U) {
                return false;
            }
            if (c == 0xF0U && c1 < 0x90U) return false;   // Overlong
            if (c == 0xF4U && c1 > 0x8FU) return false;   // > U+10FFFF
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

void Note4TextStream::SetCliConnected(bool connected) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (cli_connected_ != connected) {
        cli_connected_ = connected;
        ++revision_;
    }
}

bool Note4TextStream::IsCliConnected() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cli_connected_;
}

void Note4TextStream::AppendLineLocked(const std::string& line) {
    lines_.push_back(line);
    ++total_lines_received_;
    while (lines_.size() > kMaxStoredLines) {
        lines_.pop_front();
    }
}

esp_err_t Note4TextStream::PushChunk(const uint8_t* data, size_t len,
                                     const char* source_label) {
    if (!IsValidUtf8Text(data, len)) {
        return ESP_ERR_INVALID_ARG;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (source_label != nullptr && source_label[0] != '\0') {
        source_label_ = source_label;
    }
    active_stream_ = true;

    size_t i = 0;
    while (i < len) {
        const uint8_t b = data[i];
        if (b == '\r') {
            ++i;
            continue;
        }
        if (b == '\n') {
            AppendLineLocked(partial_line_);
            partial_line_.clear();
            ++i;
            continue;
        }
        if (b == '\t') {
            if (partial_line_.size() + 2 > kMaxLineBytes) {
                AppendLineLocked(partial_line_);
                partial_line_.clear();
            }
            partial_line_.append("  ");
            ++i;
            continue;
        }

        // Advance by complete UTF-8 codepoint so kMaxLineBytes never splits
        // a multi-byte character across two lines.
        size_t char_len = 1;
        if ((b & 0xE0U) == 0xC0U) {
            char_len = 2;
        } else if ((b & 0xF0U) == 0xE0U) {
            char_len = 3;
        } else if ((b & 0xF8U) == 0xF0U) {
            char_len = 4;
        }
        if (i + char_len > len) {
            char_len = len - i;
        }

        if (!partial_line_.empty() &&
            partial_line_.size() + char_len > kMaxLineBytes) {
            AppendLineLocked(partial_line_);
            partial_line_.clear();
        }
        partial_line_.append(reinterpret_cast<const char*>(data + i), char_len);
        i += char_len;
        if (partial_line_.size() >= kMaxLineBytes) {
            AppendLineLocked(partial_line_);
            partial_line_.clear();
        }
    }

    ++revision_;
    return ESP_OK;
}

esp_err_t Note4TextStream::PushText(const char* text,
                                    const char* source_label) {
    if (text == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    return PushChunk(reinterpret_cast<const uint8_t*>(text),
                     std::strlen(text), source_label);
}

void Note4TextStream::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    lines_.clear();
    partial_line_.clear();
    active_stream_ = false;
    total_lines_received_ = 0;
    ++revision_;
}

bool Note4TextStream::HasActiveStream() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return active_stream_;
}

uint32_t Note4TextStream::Revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

void Note4TextStream::GetTailLines(size_t max_lines,
                                   std::vector<std::string>* out_lines,
                                   std::string* out_source,
                                   size_t* out_total_lines) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (out_source != nullptr) {
        *out_source = source_label_;
    }
    if (out_total_lines != nullptr) {
        *out_total_lines = total_lines_received_ + (partial_line_.empty() ? 0 : 1);
    }
    if (out_lines == nullptr) {
        return;
    }
    out_lines->clear();

    const bool has_partial = !partial_line_.empty();
    const size_t total = lines_.size() + (has_partial ? 1 : 0);
    const size_t take = std::min(max_lines, total);
    const size_t start = total - take;

    for (size_t idx = start; idx < total; ++idx) {
        if (idx < lines_.size()) {
            out_lines->push_back(lines_[idx]);
        } else {
            out_lines->push_back(partial_line_);
        }
    }
}
