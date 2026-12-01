#include "note4_page_manager.h"

#include <vector>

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
    if (epd_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    canvas_.Clear(true);
    PrepareStatusBarMetadata(&status);

    Note4StatusBar::Render(canvas_, status);
    if (ActivePage() != nullptr) {
        ActivePage()->Render(canvas_, Note4StatusBar::kContentRect);
    }

    esp_err_t err = zectrix_epd_power_on(epd_);
    if (err == ESP_OK) {
        err = zectrix_epd_refresh_full_1bpp(epd_, canvas_.data(), canvas_.size());
    }
    zectrix_epd_power_off(epd_);

    if (err == ESP_OK) {
        has_base_frame_ = true;
        partial_count_ = 0;
    }
    return err;
}

esp_err_t Note4PageManager::RenderPartial(StatusBarState status) {
    if (epd_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!has_base_frame_) {
        return RenderFull(status);
    }

    canvas_.Clear(true);
    PrepareStatusBarMetadata(&status);

    Note4StatusBar::Render(canvas_, status);
    if (ActivePage() != nullptr) {
        ActivePage()->Render(canvas_, Note4StatusBar::kContentRect);
    }

    // Skip hardware EPD refresh completely when the rendered frame is identical
    // to what is already on screen (eliminates idle heartbeat flashes & wear).
    if (zectrix_epd_matches_shadow_1bpp(epd_, canvas_.data(), canvas_.size())) {
        return ESP_OK;
    }

    if (partial_count_ >= kMaxPartialBeforeFull) {
        esp_err_t err = zectrix_epd_power_on(epd_);
        if (err == ESP_OK) {
            err = zectrix_epd_refresh_full_1bpp(epd_, canvas_.data(), canvas_.size());
        }
        zectrix_epd_power_off(epd_);
        if (err == ESP_OK) {
            has_base_frame_ = true;
            partial_count_ = 0;
        }
        return err;
    }

    const zectrix_epd_rect_t full_rect = {0, 0, Note4Canvas::kWidth,
                                          Note4Canvas::kHeight};
    esp_err_t err = zectrix_epd_power_on(epd_);
    if (err == ESP_OK) {
        err = zectrix_epd_refresh_partial_1bpp(epd_, &full_rect, canvas_.data(),
                                               canvas_.size());
    }
    zectrix_epd_power_off(epd_);

    if (err == ESP_OK) {
        ++partial_count_;
    } else {
        // EPD invalidates its shadow baseline on partial error; force full refresh next time.
        has_base_frame_ = false;
        partial_count_ = 0;
    }
    return err;
}

esp_err_t Note4PageManager::RefreshStatusBarPartial(StatusBarState status) {
    if (epd_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!has_base_frame_) {
        return RenderFull(status);
    }

    PrepareStatusBarMetadata(&status);
    Note4StatusBar::Render(canvas_, status);

    std::vector<uint8_t> patch;
    canvas_.ExtractSubRect(Note4StatusBar::kRect, &patch);
    const zectrix_epd_rect_t epd_rect = {
        Note4StatusBar::kRect.x,
        Note4StatusBar::kRect.y,
        Note4StatusBar::kRect.width,
        Note4StatusBar::kRect.height,
    };

    if (zectrix_epd_matches_shadow_rect_1bpp(epd_, &epd_rect, patch.data(),
                                             patch.size())) {
        return ESP_OK;
    }

    esp_err_t err = zectrix_epd_power_on(epd_);
    if (err == ESP_OK) {
        err = zectrix_epd_refresh_partial_1bpp(epd_, &epd_rect, patch.data(),
                                               patch.size());
    }
    zectrix_epd_power_off(epd_);
    if (err != ESP_OK) {
        has_base_frame_ = false;
        partial_count_ = 0;
    }
    return err;
}

esp_err_t Note4PageManager::ClearDisplay() {
    if (epd_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    canvas_.Clear(true);
    esp_err_t err = zectrix_epd_power_on(epd_);
    if (err == ESP_OK) {
        err = zectrix_epd_refresh_full_1bpp(epd_, canvas_.data(), canvas_.size());
    }
    zectrix_epd_power_off(epd_);
    if (err == ESP_OK) {
        has_base_frame_ = true;
        partial_count_ = 0;
    }
    return err;
}
