#ifndef NOTE4_TEXT_STREAM_H_
#define NOTE4_TEXT_STREAM_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "esp_err.h"

class Note4TextStream {
public:
    static constexpr size_t kMaxStoredLines = 200;
    static constexpr size_t kMaxLineBytes = 160;

    // Strictly validate that payload is printable UTF-8 text (ASCII printable,
    // \t, \r, \n, or valid multi-byte UTF-8). Rejects NUL, binary control bytes,
    // and invalid UTF-8 sequences.
    static bool IsValidUtf8Text(const uint8_t* data, size_t len);

    // Update CLI connection state (drives top bar ">_" terminal icon).
    void SetCliConnected(bool connected);
    bool IsCliConnected() const;

    // Ingest a chunk of data pushed by CLI / HTTP / WebSocket stream.
    // Returns ESP_ERR_INVALID_ARG if data is not valid text (rejects CLI input).
    esp_err_t PushChunk(const uint8_t* data, size_t len,
                        const char* source_label = nullptr);
    esp_err_t PushText(const char* text, const char* source_label = nullptr);

    // Clear stream content and return Minus-One Screen to hardware monitor mode.
    void Clear();

    // True when at least one valid text chunk has been received and not cleared.
    bool HasActiveStream() const;

    // Monotonic counter incremented whenever stream content changes.
    uint32_t Revision() const;

    // Thread-safe snapshot of the latest lines (and optional source label).
    void GetTailLines(size_t max_lines, std::vector<std::string>* out_lines,
                      std::string* out_source = nullptr,
                      size_t* out_total_lines = nullptr) const;

private:
    void AppendLineLocked(const std::string& line);

    mutable std::mutex mutex_;
    bool cli_connected_ = false;
    bool active_stream_ = false;
    uint32_t revision_ = 0;
    size_t total_lines_received_ = 0;
    std::string source_label_ = "CLI STREAM";
    std::string partial_line_;
    std::deque<std::string> lines_;
};

#endif  // NOTE4_TEXT_STREAM_H_
