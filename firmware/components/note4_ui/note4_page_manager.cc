#include "note4_page_manager.h"

#include <vector>

Note4PageManager::Note4PageManager(zectrix_epd_handle_t epd) : epd_(epd) {}

bool Note4PageManager::ShowMinusOne() {
    if (minus_one_page_ == nullptr || showing_minus_one_) {
        return false;
    }
    showing_minus_one_ = true;
    return true;
}

bool Note4PageManager::ExitMinusOne() {
    if (!showing_minus_one_) {
        return false;
    }
    showing_minus_one_ = false;
    return true;
}

void Note4PageManager::ClearPages() {
    pages_.clear();
    active_index_ = 0;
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
    if (pages_.empty() || active_index_ >= pages_.size()) {
        return nullptr;
    }
    return pages_[active_index_];
}

bool Note4PageManager::SetActiveIndex(size_t index) {
    if (index >= pages_.size()) {
        return false;
    }
    showing_minus_one_ = false;
    active_index_ = index;
    return true;
}

bool Note4PageManager::NextPage() {
    if (showing_minus_one_) {
        showing_minus_one_ = false;
        return !pages_.empty();
    }
    if (pages_.size() <= 1) {
        return false;
    }
    active_index_ = (active_index_ + 1) % pages_.size();
    return true;
}

bool Note4PageManager::PrevPage() {
    if (showing_minus_one_) {
        return false;
    }
    if (active_index_ == 0 && minus_one_page_ != nullptr) {
        showing_minus_one_ = true;
        return true;
    }
    if (pages_.size() <= 1) {
        return false;
    }
    active_index_ = (active_index_ + pages_.size() - 1) % pages_.size();
    return true;
}

void Note4PageManager::PrepareStatusBarMetadata(StatusBarState* status) const {
    if (IsShowingMinusOne()) {
        status->current_page = 0;
        status->page_count = 0;  // Hide desktop dots on system Minus-One Screen
    } else {
        status->current_page = static_cast<uint8_t>(active_index_);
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
    if (!has_base_frame_ || partial_count_ >= kMaxPartialBeforeFull) {
        return RenderFull(status);
    }

    canvas_.Clear(true);
    PrepareStatusBarMetadata(&status);

    Note4StatusBar::Render(canvas_, status);
    if (ActivePage() != nullptr) {
        ActivePage()->Render(canvas_, Note4StatusBar::kContentRect);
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

    esp_err_t err = zectrix_epd_power_on(epd_);
    if (err == ESP_OK) {
        err = zectrix_epd_refresh_partial_1bpp(epd_, &epd_rect, patch.data(),
                                               patch.size());
    }
    zectrix_epd_power_off(epd_);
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
