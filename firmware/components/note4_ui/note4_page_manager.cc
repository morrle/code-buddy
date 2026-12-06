#include "note4_page_manager.h"

#include <vector>

#include "esp_log.h"
#include "esp_timer.h"

Note4PageManager::Note4PageManager(zectrix_epd_handle_t epd) : epd_(epd) {}

bool Note4PageManager::ShowMinusOne() {
    if (minus_one_page_ == nullptr ||
        showing_minus_one_.load(std::memory_order_acquire)) {
        return false;
    }
    showing_minus_one_.store(true, std::memory_order_release);
    return true;
}

bool Note4PageManager::ExitMinusOne() {
    if (!showing_minus_one_.load(std::memory_order_acquire)) {
        return false;
    }
    showing_minus_one_.store(false, std::memory_order_release);
    return true;
}

void Note4PageManager::ClearPages() {
    pages_.clear();
    active_index_.store(0, std::memory_order_release);
}

void Note4PageManager::RegisterPage(Note4Page* page) {
    if (page != nullptr) {
        pages_.push_back(page);
    }
}

Note4Page* Note4PageManager::PageAt(size_t index) const {
    if (index >= pages_.size()) {
        return nullptr;
    }
    return pages_[index];
}

Note4Page* Note4PageManager::ActivePage() const {
    if (IsShowingMinusOne()) {
        return minus_one_page_;
    }
    const size_t idx = active_index_.load(std::memory_order_acquire);
    if (pages_.empty() || idx >= pages_.size()) {
        return nullptr;
    }
    return pages_[idx];
}

bool Note4PageManager::SetActiveIndex(size_t index) {
    if (index >= pages_.size()) {
        return false;
    }
    showing_minus_one_.store(false, std::memory_order_release);
    active_index_.store(index, std::memory_order_release);
    return true;
}

void Note4PageManager::PrepareStatusBarMetadata(StatusBarState* status) const {
    if (IsShowingMinusOne()) {
        status->current_page = 0;
        status->page_count = 0;  // Hide desktop dots on system Minus-One Screen
    } else {
        status->current_page =
            static_cast<uint8_t>(active_index_.load(std::memory_order_acquire));
        status->page_count = static_cast<uint8_t>(pages_.size());
    }
    if (status->left_label == nullptr && ActivePage() != nullptr) {
        status->left_label = ActivePage()->status_label();
    }
}

esp_err_t Note4PageManager::RenderFull(StatusBarState status) {
    return RenderPage(status, true);
}

esp_err_t Note4PageManager::RenderPartial(StatusBarState status) {
    return RenderPage(status, false);
}

esp_err_t Note4PageManager::RenderPage(StatusBarState status, bool full_refresh) {
    canvas_.Clear(true);
    PrepareStatusBarMetadata(&status);

    Note4StatusBar::Render(canvas_, status);
    if (auto* page = ActivePage()) {
        page->Render(canvas_, Note4StatusBar::kContentRect);
    }
    return PresentCanvas(full_refresh);
}

esp_err_t Note4PageManager::RefreshStatusBarPartial(StatusBarState status) {
    if (!has_base_frame_) {
        return RenderFull(status);
    }

    PrepareStatusBarMetadata(&status);
    Note4StatusBar::Render(canvas_, status);
    return PresentCanvas(false, &Note4StatusBar::kRect);
}

esp_err_t Note4PageManager::PresentCanvas(bool full_refresh, const Note4Rect* region) {
    if (epd_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    bool full = full_refresh || !has_base_frame_;
    zectrix_epd_rect_t rect = {};
    std::vector<uint8_t> patch;
    if (!full && region == nullptr) {
        // The physical frame may contain Settings or a different desktop.
        const esp_err_t diff = zectrix_epd_diff_rect_1bpp(
            epd_, canvas_.data(), canvas_.size(), &rect);
        if (diff == ESP_OK && rect.width == 0) {
            return ESP_OK;
        }
        full = diff != ESP_OK;
    } else if (!full) {
        rect = {region->x, region->y, region->width, region->height};
        canvas_.ExtractSubRect(*region, &patch);
        if (zectrix_epd_matches_shadow_rect_1bpp(epd_, &rect, patch.data(),
                                                 patch.size())) {
            return ESP_OK;
        }
    }

    full = full || partial_count_ >= kMaxPartialBeforeFull;
    if (!full && patch.empty()) {
        canvas_.ExtractSubRect({rect.x, rect.y, rect.width, rect.height}, &patch);
    }

    const int64_t start_us = esp_timer_get_time();
    esp_err_t err = zectrix_epd_power_on(epd_);
    if (err == ESP_OK) {
        err = full ? zectrix_epd_refresh_full_1bpp(epd_, canvas_.data(), canvas_.size())
                   : zectrix_epd_refresh_partial_1bpp(epd_, &rect, patch.data(),
                                                      patch.size());
    }
    const esp_err_t off_err = zectrix_epd_power_off(epd_);
    if (err == ESP_OK) {
        err = off_err;
    }
    has_base_frame_ = err == ESP_OK;
    partial_count_ = has_base_frame_ && !full ? partial_count_ + 1 : 0;

    const int64_t duration_ms = (esp_timer_get_time() - start_us) / 1000;
    if (duration_ms >= 1000) {
        ESP_LOGI("note4_display", "%s refresh took %lld ms (%s)",
                 full ? "full" : "partial", static_cast<long long>(duration_ms),
                 esp_err_to_name(err));
    }
    return err;
}

esp_err_t Note4PageManager::ClearDisplay() {
    canvas_.Clear(true);
    return PresentCanvas(true);
}
