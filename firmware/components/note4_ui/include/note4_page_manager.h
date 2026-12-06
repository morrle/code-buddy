#ifndef NOTE4_PAGE_MANAGER_H_
#define NOTE4_PAGE_MANAGER_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "esp_err.h"
#include "note4_canvas.h"
#include "note4_page.h"
#include "note4_status_bar.h"
#include "zectrix_epd.h"

class Note4PageManager {
public:
    explicit Note4PageManager(zectrix_epd_handle_t epd = nullptr);

    void SetEpd(zectrix_epd_handle_t epd) { epd_ = epd; }
    void SetGlobalBold(bool enabled) { canvas_.SetGlobalBold(enabled); }

    // Permanent Minus-One Screen (non-replaceable system slot).
    void SetMinusOnePage(Note4Page* page) { minus_one_page_ = page; }
    bool HasMinusOnePage() const { return minus_one_page_ != nullptr; }
    bool IsShowingMinusOne() const {
        return showing_minus_one_.load(std::memory_order_acquire) &&
               minus_one_page_ != nullptr;
    }
    bool ShowMinusOne();
    bool ExitMinusOne();

    // Replaceable Desktop slots (Desktop 1, Desktop 2, ...).
    void ClearPages();
    void RegisterPage(Note4Page* page);
    Note4Page* PageAt(size_t index) const;
    size_t PageCount() const { return pages_.size(); }
    size_t ActiveIndex() const {
        return active_index_.load(std::memory_order_acquire);
    }
    Note4Page* ActivePage() const;

    bool SetActiveIndex(size_t index);

    // Render full screen (top status bar + active page) and push full 1bpp refresh.
    esp_err_t RenderFull(StatusBarState status);

    // Fast partial refresh of status bar + content area (auto-promotes to full
    // refresh every kMaxPartialBeforeFull updates to control e-paper ghosting).
    esp_err_t RenderPartial(StatusBarState status);

    // Re-render and push ONLY the top status bar using fast partial refresh.
    esp_err_t RefreshStatusBarPartial(StatusBarState status);

    // Clear panel to pure white (e.g. before shutdown).
    esp_err_t ClearDisplay();

    // Shared 1bpp framebuffer (reused by Settings UI to avoid duplicating 15 KB DRAM).
    Note4Canvas* mutable_canvas() { return &canvas_; }
    const Note4Canvas& canvas() const { return canvas_; }
    esp_err_t PresentCanvas(bool full_refresh, const Note4Rect* region = nullptr);

private:
    static constexpr int kMaxPartialBeforeFull = 10;

    esp_err_t RenderPage(StatusBarState status, bool full_refresh);
    void PrepareStatusBarMetadata(StatusBarState* status) const;

    zectrix_epd_handle_t epd_ = nullptr;
    Note4Page* minus_one_page_ = nullptr;
    std::atomic<bool> showing_minus_one_{false};
    std::vector<Note4Page*> pages_;
    std::atomic<size_t> active_index_{0};
    bool has_base_frame_ = false;
    int partial_count_ = 0;
    Note4Canvas canvas_;
};

#endif  // NOTE4_PAGE_MANAGER_H_
