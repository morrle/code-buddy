#include "note4_settings_ui.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "note4_font.h"

namespace {

constexpr char kTag[] = "note4_settings";
constexpr int kMaxPartialBeforeFull = 8;
constexpr int kMaxVisibleRows = 6;
constexpr int kRowHeight = 34;
constexpr int kRowGap = 5;
constexpr int kListTop = 36;
constexpr int kFooterTop = 274;

const char* BoolText(bool v) { return v ? "开启" : "关闭"; }

const char* WifiModeText(Note4WifiMode mode) {
    switch (mode) {
        case Note4WifiMode::kOnDemand:
            return "按需省电";
        case Note4WifiMode::kAlwaysOn:
            return "常连模式";
        case Note4WifiMode::kOffline:
            return "离线模式";
    }
    return "按需省电";
}

std::string FormatIntervalMin(uint16_t minutes, bool allow_off) {
    if (allow_off && minutes == 0) {
        return "关闭";
    }
    char buf[24] = {};
    std::snprintf(buf, sizeof(buf), "%u 分钟", static_cast<unsigned>(minutes));
    return buf;
}

uint16_t NextValueInCycle(uint16_t current, const uint16_t* table, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (table[i] == current) {
            return table[(i + 1) % n];
        }
    }
    return table[0];
}

}  // namespace

Note4SettingsUi::Note4SettingsUi(ZectrixBoard* board, zectrix_epd_handle_t epd,
                                 Note4Canvas* shared_canvas)
    : board_(board), epd_(epd), canvas_(shared_canvas) {}

esp_err_t Note4SettingsUi::PushFull() {
    if (epd_ == nullptr || canvas_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = zectrix_epd_power_on(epd_);
    if (err == ESP_OK) {
        err = zectrix_epd_refresh_full_1bpp(epd_, canvas_->data(), canvas_->size());
    }
    zectrix_epd_power_off(epd_);
    if (err == ESP_OK) {
        has_base_frame_ = true;
        partial_count_ = 0;
    }
    return err;
}

esp_err_t Note4SettingsUi::PushPartial(const Note4Rect& rect) {
    if (epd_ == nullptr || canvas_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!has_base_frame_ || partial_count_ >= kMaxPartialBeforeFull) {
        return PushFull();
    }
    std::vector<uint8_t> patch;
    canvas_->ExtractSubRect(rect, &patch);
    const zectrix_epd_rect_t epd_rect = {rect.x, rect.y, rect.width, rect.height};
    esp_err_t err = zectrix_epd_power_on(epd_);
    if (err == ESP_OK) {
        err = zectrix_epd_refresh_partial_1bpp(epd_, &epd_rect, patch.data(),
                                               patch.size());
    }
    zectrix_epd_power_off(epd_);
    if (err == ESP_OK) {
        ++partial_count_;
    } else {
        has_base_frame_ = false;
        partial_count_ = 0;
    }
    return err;
}

void Note4SettingsUi::DrawMenuScreen(const char* breadcrumb,
                                     const std::vector<MenuRow>& rows,
                                     size_t selected,
                                     const char* footer,
                                     const StatusBarState& status,
                                     bool global_bold) {
    if (canvas_ == nullptr) {
        return;
    }
    canvas_->SetGlobalBold(global_bold);
    canvas_->Clear(true);

    StatusBarState sb = status;
    sb.page_count = 0;  // Hide page dots in settings for clean breadcrumb
    sb.left_label = breadcrumb;
    Note4StatusBar::Render(*canvas_, sb);

    // Scroll window for > 6 rows
    size_t start_idx = 0;
    if (rows.size() > static_cast<size_t>(kMaxVisibleRows) &&
        selected >= static_cast<size_t>(kMaxVisibleRows)) {
        start_idx = selected - static_cast<size_t>(kMaxVisibleRows) + 1;
    }
    const size_t visible =
        std::min(rows.size() - start_idx, static_cast<size_t>(kMaxVisibleRows));
    const bool has_scroll = rows.size() > static_cast<size_t>(kMaxVisibleRows);
    const int box_x = 14;
    const int box_w = has_scroll ? 364 : 372;

    for (size_t i = 0; i < visible; ++i) {
        const size_t idx = start_idx + i;
        const bool active = (idx == selected);
        const int y = kListTop + static_cast<int>(i) * (kRowHeight + kRowGap);

        if (active) {
            canvas_->FillRoundRect(box_x, y, box_w, kRowHeight, 4, true);
        } else {
            canvas_->RoundRect(box_x, y, box_w, kRowHeight, 4, true);
        }

        const bool ink_black = !active;
        canvas_->TextUtf8(box_x + 12, y + 9, rows[idx].label.c_str(),
                          Note4FontZh14(), ink_black);
        if (!rows[idx].value.empty()) {
            canvas_->TextUtf8Right(box_x + box_w - 12, y + 10,
                                   rows[idx].value.c_str(), Note4FontZh12(),
                                   ink_black);
        }
    }

    // Minimalist scrollbar when a submenu exceeds 6 visible rows
    if (has_scroll) {
        const int track_x = 384;
        const int track_y = kListTop;
        const int track_h =
            kMaxVisibleRows * kRowHeight + (kMaxVisibleRows - 1) * kRowGap;
        canvas_->VLine(track_x + 2, track_y, track_h, true);
        const int thumb_h =
            std::max(24, track_h * kMaxVisibleRows / static_cast<int>(rows.size()));
        const int max_start = static_cast<int>(rows.size()) - kMaxVisibleRows;
        const int thumb_y =
            track_y + (track_h - thumb_h) * static_cast<int>(start_idx) /
                          std::max(1, max_start);
        canvas_->FillRoundRect(track_x, thumb_y, 5, thumb_h, 2, true);
    }

    // Official-style footer bar
    canvas_->HLine(0, kFooterTop, Note4Canvas::kWidth, true);
    canvas_->TextUtf8Centered(Note4Canvas::kWidth / 2, kFooterTop + 6, footer,
                              Note4FontZh12(), true);
}

Note4SettingsUi::MenuResult Note4SettingsUi::RunMenuLoop(
    const char* breadcrumb,
    std::function<std::vector<MenuRow>()> build_rows,
    size_t* selected,
    const char* footer,
    const Note4SettingsCallbacks& cb,
    bool global_bold,
    bool initial_full) {
    auto rows = build_rows();
    if (rows.empty()) {
        return MenuResult::kBack;
    }
    if (*selected >= rows.size()) {
        *selected = 0;
    }

    const StatusBarState sb =
        cb.get_status_bar ? cb.get_status_bar() : StatusBarState{};
    DrawMenuScreen(breadcrumb, rows, *selected, footer, sb, global_bold);
    if (initial_full) {
        PushFull();
    } else {
        PushPartial({0, 28, 400, 272});
    }

    while (true) {
        ZectrixButtonEvent evt;
        if (board_ == nullptr || !board_->WaitButton(&evt, portMAX_DELAY)) {
            continue;
        }
        if (evt.button == ZectrixButton::kUpDown &&
            evt.action == ZectrixButtonAction::kLongPress) {
            return MenuResult::kShutdown;
        }
        // Long-press UP returns to parent (or exits Settings at root).
        if ((evt.button == ZectrixButton::kUp ||
             evt.button == ZectrixButton::kOk) &&
            evt.action == ZectrixButtonAction::kLongPress) {
            return MenuResult::kBack;
        }
        if (evt.action != ZectrixButtonAction::kClick) {
            continue;
        }
        if (evt.button == ZectrixButton::kUp) {
            *selected = (*selected + rows.size() - 1) % rows.size();
            const StatusBarState cur_sb =
                cb.get_status_bar ? cb.get_status_bar() : StatusBarState{};
            DrawMenuScreen(breadcrumb, rows, *selected, footer, cur_sb,
                           global_bold);
            PushPartial({0, 28, 400, 246});
        } else if (evt.button == ZectrixButton::kDown) {
            *selected = (*selected + 1) % rows.size();
            const StatusBarState cur_sb =
                cb.get_status_bar ? cb.get_status_bar() : StatusBarState{};
            DrawMenuScreen(breadcrumb, rows, *selected, footer, cur_sb,
                           global_bold);
            PushPartial({0, 28, 400, 246});
        } else if (evt.button == ZectrixButton::kOk) {
            return MenuResult::kSelected;
        }
    }
}

Note4SettingsUi::ConfirmResult Note4SettingsUi::RunConfirmDialog(
    const char* title,
    const char* line1,
    const char* line2,
    const Note4SettingsCallbacks& cb,
    bool global_bold) {
    (void)cb;
    // Default focus on "确认" for quick OK confirmation, UP/DOWN switches to "取消"
    bool confirm_selected = true;
    constexpr Note4Rect kBox = {48, 76, 304, 144};

    auto draw_dialog = [&]() {
        if (canvas_ == nullptr) return;
        canvas_->SetGlobalBold(global_bold);
        // Subtle 2px drop shadow + crisp double border
        canvas_->FillRect(kBox.x + 3, kBox.y + 3, kBox.width, kBox.height, true);
        canvas_->FillRect(kBox.x, kBox.y, kBox.width, kBox.height, false);
        canvas_->Rect(kBox.x, kBox.y, kBox.width, kBox.height, true);
        canvas_->Rect(kBox.x + 1, kBox.y + 1, kBox.width - 2, kBox.height - 2,
                      true);

        // Inverted header
        canvas_->FillRect(kBox.x + 2, kBox.y + 2, kBox.width - 4, 28, true);
        canvas_->TextUtf8Centered(kBox.x + kBox.width / 2, kBox.y + 8, title,
                                  Note4FontZh14(), false);

        // Prompt text
        if (line2 != nullptr && line2[0] != '\0') {
            canvas_->TextUtf8Centered(kBox.x + kBox.width / 2, kBox.y + 44,
                                      line1, Note4FontZh12(), true);
            canvas_->TextUtf8Centered(kBox.x + kBox.width / 2, kBox.y + 64,
                                      line2, Note4FontZh12(), true);
        } else {
            canvas_->TextUtf8Centered(kBox.x + kBox.width / 2, kBox.y + 54,
                                      line1, Note4FontZh14(), true);
        }

        // Two buttons: [ 取消 ] [ 确认 ]
        const int btn_w = 104;
        const int btn_h = 30;
        const int btn_y = kBox.y + kBox.height - 42;
        const int cancel_x = kBox.x + 28;
        const int ok_x = kBox.x + kBox.width - 28 - btn_w;

        if (!confirm_selected) {
            canvas_->FillRoundRect(cancel_x, btn_y, btn_w, btn_h, 4, true);
            canvas_->TextUtf8Centered(cancel_x + btn_w / 2, btn_y + 7, "取消",
                                      Note4FontZh14(), false);
        } else {
            canvas_->RoundRect(cancel_x, btn_y, btn_w, btn_h, 4, true);
            canvas_->TextUtf8Centered(cancel_x + btn_w / 2, btn_y + 7, "取消",
                                      Note4FontZh14(), true);
        }

        if (confirm_selected) {
            canvas_->FillRoundRect(ok_x, btn_y, btn_w, btn_h, 4, true);
            canvas_->TextUtf8Centered(ok_x + btn_w / 2, btn_y + 7, "确认",
                                      Note4FontZh14(), false);
        } else {
            canvas_->RoundRect(ok_x, btn_y, btn_w, btn_h, 4, true);
            canvas_->TextUtf8Centered(ok_x + btn_w / 2, btn_y + 7, "确认",
                                      Note4FontZh14(), true);
        }
    };

    draw_dialog();
    PushPartial({kBox.x, kBox.y, kBox.width + 4, kBox.height + 4});

    while (true) {
        ZectrixButtonEvent evt;
        if (board_ == nullptr || !board_->WaitButton(&evt, portMAX_DELAY)) {
            continue;
        }
        if (evt.button == ZectrixButton::kUpDown &&
            evt.action == ZectrixButtonAction::kLongPress) {
            return ConfirmResult::kShutdown;
        }
        if ((evt.button == ZectrixButton::kUp ||
             evt.button == ZectrixButton::kOk) &&
            evt.action == ZectrixButtonAction::kLongPress) {
            return ConfirmResult::kCancelled;
        }
        if (evt.action != ZectrixButtonAction::kClick) {
            continue;
        }
        if (evt.button == ZectrixButton::kUp ||
            evt.button == ZectrixButton::kDown) {
            confirm_selected = !confirm_selected;
            draw_dialog();
            PushPartial({kBox.x, kBox.y, kBox.width + 4, kBox.height + 4});
        } else if (evt.button == ZectrixButton::kOk) {
            return confirm_selected ? ConfirmResult::kConfirmed
                                    : ConfirmResult::kCancelled;
        }
    }
}

void Note4SettingsUi::ShowToast(const char* title, const char* message,
                                const StatusBarState& status, bool global_bold,
                                bool full_refresh) {
    if (canvas_ == nullptr) {
        return;
    }
    canvas_->SetGlobalBold(global_bold);
    StatusBarState sb = status;
    sb.page_count = 0;
    sb.left_label = title;
    Note4StatusBar::Render(*canvas_, sb);

    constexpr Note4Rect kBox = {48, 96, 304, 108};
    canvas_->FillRect(kBox.x + 3, kBox.y + 3, kBox.width, kBox.height, true);
    canvas_->FillRect(kBox.x, kBox.y, kBox.width, kBox.height, false);
    canvas_->Rect(kBox.x, kBox.y, kBox.width, kBox.height, true);
    canvas_->Rect(kBox.x + 1, kBox.y + 1, kBox.width - 2, kBox.height - 2, true);

    canvas_->FillRect(kBox.x + 2, kBox.y + 2, kBox.width - 4, 28, true);
    canvas_->TextUtf8Centered(kBox.x + kBox.width / 2, kBox.y + 8, title,
                              Note4FontZh14(), false);
    canvas_->TextUtf8Centered(kBox.x + kBox.width / 2, kBox.y + 56, message,
                              Note4FontZh14(), true);

    if (full_refresh || !has_base_frame_) {
        PushFull();
    } else {
        PushPartial({0, 0, 400, 28});
        PushPartial({kBox.x, kBox.y, kBox.width + 4, kBox.height + 4});
    }
}

void Note4SettingsUi::Run(Note4Config* config, const Note4SettingsCallbacks& cb) {
    if (config == nullptr || canvas_ == nullptr) {
        return;
    }
    has_base_frame_ = false;
    partial_count_ = 0;
    size_t root_selected = 0;

    auto build_root = [&]() -> std::vector<MenuRow> {
        return {
            {"声音提醒", "音量 · 准时播报 ›"},
            {"页面显示", "粗体 · 主页 · 农历 ›"},
            {"时间天气", config->use_24h ? "24小时制 ›" : "12小时制 ›"},
            {"网络同步", "配网 · 同步周期 ›"},
            {"系统维护", "LED · 日志 · 重启 ›"},
            {"关于", "固件与硬件信息 ›"},
        };
    };

    constexpr char kRootFooter[] = "上/下: 选择   OK: 进入   长按上键: 退出设置";

    while (true) {
        const MenuResult res = RunMenuLoop("设置", build_root, &root_selected,
                                           kRootFooter, cb, config->global_bold,
                                           true);
        if (res == MenuResult::kBack) {
            return;
        }
        if (res == MenuResult::kShutdown) {
            if (cb.on_shutdown) cb.on_shutdown();
            return;
        }

        bool shutdown_req = false;
        switch (root_selected) {
            case 0:
                shutdown_req = RunSoundMenu(config, cb);
                break;
            case 1:
                shutdown_req = RunDisplayMenu(config, cb);
                break;
            case 2:
                shutdown_req = RunTimeWeatherMenu(config, cb);
                break;
            case 3:
                shutdown_req = RunNetworkMenu(config, cb);
                break;
            case 4:
                shutdown_req = RunMaintenanceMenu(config, cb);
                break;
            case 5:
                shutdown_req = RunAboutScreen(*config, cb);
                break;
            default:
                break;
        }
        if (shutdown_req) {
            if (cb.on_shutdown) cb.on_shutdown();
            return;
        }
    }
}

bool Note4SettingsUi::RunSoundMenu(Note4Config* config,
                                   const Note4SettingsCallbacks& cb) {
    size_t sel = 0;
    bool full = true;
    auto build = [&]() -> std::vector<MenuRow> {
        char vol_str[16] = {};
        if (config->volume == 0) {
            std::snprintf(vol_str, sizeof(vol_str), "静音 (0%%)");
        } else {
            std::snprintf(vol_str, sizeof(vol_str), "%u%%",
                          static_cast<unsigned>(config->volume));
        }
        return {
            {"音量", vol_str},
            {"准时播报", BoolText(config->hourly_chime)},
            {"整点播报试听", "播放测试 ›"},
        };
    };

    while (true) {
        const MenuResult res = RunMenuLoop(
            "设置 › 声音提醒", build, &sel,
            "上/下: 选择   OK: 调整/试听   长按上键: 返回", cb,
            config->global_bold, full);
        full = false;
        if (res == MenuResult::kBack) return false;
        if (res == MenuResult::kShutdown) return true;

        if (sel == 0) {
            if (RunVolumeOverlay(config, cb)) {
                return true;
            }
        } else if (sel == 1) {
            config->hourly_chime = !config->hourly_chime;
            if (cb.on_config_changed) cb.on_config_changed(*config);
        } else if (sel == 2) {
            if (cb.on_chime_test) {
                cb.on_chime_test(config->volume, config->use_24h);
            }
        }
    }
}

bool Note4SettingsUi::RunVolumeOverlay(Note4Config* config,
                                       const Note4SettingsCallbacks& cb) {
    if (config == nullptr || canvas_ == nullptr) {
        return false;
    }

    constexpr Note4Rect kBox = {48, 72, 304, 152};
    constexpr Note4Rect kRefreshRect = {48, 72, 312, 160};
    constexpr int64_t kIdleTimeoutUs = 1800000LL;  // 1.8s idle auto-hide

    const uint8_t initial_volume = config->volume;

    auto draw_overlay = [&](uint8_t volume) {
        canvas_->SetGlobalBold(config->global_bold);

        // 3px drop shadow + crisp double border matching official modal style
        canvas_->FillRect(kBox.x + 3, kBox.y + 3, kBox.width, kBox.height, true);
        canvas_->FillRect(kBox.x, kBox.y, kBox.width, kBox.height, false);
        canvas_->Rect(kBox.x, kBox.y, kBox.width, kBox.height, true);
        canvas_->Rect(kBox.x + 1, kBox.y + 1, kBox.width - 2, kBox.height - 2,
                      true);

        // Inverted header strip
        canvas_->FillRect(kBox.x + 2, kBox.y + 2, kBox.width - 4, 26, true);
        canvas_->TextUtf8Centered(kBox.x + kBox.width / 2, kBox.y + 7,
                                  "音量调节", Note4FontZh14(), false);

        // Large centered percentage readout: Temp42 digits + baseline-aligned '%'
        char num_buf[8] = {};
        std::snprintf(num_buf, sizeof(num_buf), "%u",
                      static_cast<unsigned>(volume));
        const int num_w = canvas_->MeasureUtf8(num_buf, Note4FontTemp42());
        const int pct_w = canvas_->MeasureUtf8("%", Note4FontNum15());
        const int total_w = num_w + 3 + pct_w;
        const int num_x = kBox.x + (kBox.width - total_w) / 2;
        const int num_y = kBox.y + 38;
        canvas_->TextUtf8(num_x, num_y, num_buf, Note4FontTemp42(), true);
        canvas_->TextUtf8(num_x + num_w + 3, num_y + 22, "%", Note4FontNum15(),
                          true);

        // 10-segment visual bar (each block = 10%, total width 10*22 + 9*4 = 256)
        constexpr int kSegments = 10;
        constexpr int kSegW = 22;
        constexpr int kSegH = 14;
        constexpr int kSegGap = 4;
        const int bar_x = kBox.x + 24;
        const int bar_y = kBox.y + 92;
        for (int i = 0; i < kSegments; ++i) {
            const int sx = bar_x + i * (kSegW + kSegGap);
            const bool filled = (i * 10) < static_cast<int>(volume);
            if (filled) {
                canvas_->FillRoundRect(sx, bar_y, kSegW, kSegH, 2, true);
            } else {
                canvas_->RoundRect(sx, bar_y, kSegW, kSegH, 2, true);
            }
        }

        // Key-operation hint footer inside the floating layer: 按 [↑] / [↓] 键调整音量
        canvas_->HLine(kBox.x + 14, kBox.y + 118, kBox.width - 28, true);
        constexpr int kArrowW = 7;
        constexpr int kArrowH = 9;
        constexpr uint32_t kArrowUp[kArrowH] = {
            0x08, 0x1C, 0x3E, 0x7F, 0x08, 0x08, 0x08, 0x08, 0x08,
        };
        constexpr uint32_t kArrowDown[kArrowH] = {
            0x08, 0x08, 0x08, 0x08, 0x08, 0x7F, 0x3E, 0x1C, 0x08,
        };
        const int w_prefix = canvas_->MeasureUtf8("按 ", Note4FontZh12());
        const int w_sep = canvas_->MeasureUtf8(" / ", Note4FontZh12());
        const int w_suffix =
            canvas_->MeasureUtf8(" 键调整音量", Note4FontZh12());
        const int total_hint_w =
            w_prefix + kArrowW + w_sep + kArrowW + w_suffix;
        int cur_x = kBox.x + (kBox.width - total_hint_w) / 2;
        const int hint_y = kBox.y + 127;

        canvas_->TextUtf8(cur_x, hint_y, "按 ", Note4FontZh12(), true);
        cur_x += w_prefix;
        canvas_->DrawMask32(cur_x, hint_y + 3, kArrowW, kArrowH, kArrowUp,
                            true);
        cur_x += kArrowW;
        canvas_->TextUtf8(cur_x, hint_y, " / ", Note4FontZh12(), true);
        cur_x += w_sep;
        canvas_->DrawMask32(cur_x, hint_y + 3, kArrowW, kArrowH, kArrowDown,
                            true);
        cur_x += kArrowW;
        canvas_->TextUtf8(cur_x, hint_y, " 键调整音量", Note4FontZh12(), true);
    };

    draw_overlay(config->volume);
    PushPartial(kRefreshRect);

    bool shutdown_req = false;
    int64_t deadline_us = esp_timer_get_time() + kIdleTimeoutUs;

    while (true) {
        const int64_t now_us = esp_timer_get_time();
        if (now_us >= deadline_us) {
            break;
        }
        const int64_t rem_ms =
            std::max<int64_t>(1, (deadline_us - now_us + 999LL) / 1000LL);
        const TickType_t wait_ticks = std::max<TickType_t>(
            1, pdMS_TO_TICKS(static_cast<uint32_t>(rem_ms)));
        ZectrixButtonEvent evt;
        if (board_ == nullptr || !board_->WaitButton(&evt, wait_ticks)) {
            // Either idle timeout expired or an unrelated WakeWait() fired;
            // re-check wall clock at top of loop.
            continue;
        }

        if (evt.button == ZectrixButton::kUpDown &&
            evt.action == ZectrixButtonAction::kLongPress) {
            shutdown_req = true;
            break;
        }
        if ((evt.button == ZectrixButton::kUp ||
             evt.button == ZectrixButton::kOk) &&
            evt.action == ZectrixButtonAction::kLongPress) {
            break;
        }
        if (evt.action != ZectrixButtonAction::kClick) {
            continue;
        }
        if (evt.button == ZectrixButton::kOk) {
            break;
        }

        if (evt.button == ZectrixButton::kUp ||
            evt.button == ZectrixButton::kDown) {
            const int cur = static_cast<int>(config->volume);
            int next = cur;
            if (evt.button == ZectrixButton::kUp) {
                next = std::min(100, (cur / 10) * 10 + 10);
            } else {
                next = (cur % 10 != 0) ? (cur / 10) * 10 : std::max(0, cur - 10);
            }

            if (next != cur) {
                config->volume = static_cast<uint8_t>(next);
                draw_overlay(config->volume);
                PushPartial(kRefreshRect);
                if (cb.on_volume_preview && config->volume > 0) {
                    cb.on_volume_preview(config->volume);
                }
            }
            // Reset idle countdown after refresh & preview finish so user
            // always gets a full 1.8s window after the last button press.
            deadline_us = esp_timer_get_time() + kIdleTimeoutUs;
        }
    }

    if (config->volume != initial_volume && cb.on_config_changed) {
        cb.on_config_changed(*config);
    }
    return shutdown_req;
}

bool Note4SettingsUi::RunDisplayMenu(Note4Config* config,
                                     const Note4SettingsCallbacks& cb) {
    size_t sel = 0;
    bool full = true;
    constexpr uint16_t kSwitchIntervals[] = {0, 5, 15, 30, 60};

    auto page_name = [&](uint8_t idx) -> std::string {
        const size_t count = cb.get_page_count ? cb.get_page_count() : 1;
        if (cb.get_page_label && idx < count) {
            return cb.get_page_label(idx);
        }
        char buf[24] = {};
        std::snprintf(buf, sizeof(buf), "桌面 %u", static_cast<unsigned>(idx + 1));
        return buf;
    };

    auto build = [&]() -> std::vector<MenuRow> {
        const size_t count = std::max<size_t>(1, cb.get_page_count ? cb.get_page_count() : 1);
        size_t vis_cnt = 0;
        for (size_t i = 0; i < count; ++i) {
            if ((config->visible_pages_mask & (1U << i)) != 0) ++vis_cnt;
        }
        char vis_buf[24] = {};
        std::snprintf(vis_buf, sizeof(vis_buf), "已选 %u/%u ›",
                      static_cast<unsigned>(vis_cnt),
                      static_cast<unsigned>(count));

        return {
            {"全局粗体", BoolText(config->global_bold)},
            {"默认主页", page_name(config->default_page)},
            {"显示农历", BoolText(config->show_lunar)},
            {"可见页面", vis_buf},
            {"切换间隔", FormatIntervalMin(config->switch_interval_min, true)},
        };
    };

    while (true) {
        const MenuResult res = RunMenuLoop(
            "设置 › 页面显示", build, &sel,
            "上/下: 选择   OK: 切换   长按上键: 返回", cb,
            config->global_bold, full);
        full = false;
        if (res == MenuResult::kBack) return false;
        if (res == MenuResult::kShutdown) return true;

        const size_t page_count =
            std::max<size_t>(1, cb.get_page_count ? cb.get_page_count() : 1);

        if (sel == 0) {
            config->global_bold = !config->global_bold;
            if (cb.on_config_changed) cb.on_config_changed(*config);
            full = true;  // Full refresh so global bold updates cleanly
        } else if (sel == 1) {
            config->default_page =
                static_cast<uint8_t>((config->default_page + 1) % page_count);
            if (cb.on_config_changed) cb.on_config_changed(*config);
        } else if (sel == 2) {
            config->show_lunar = !config->show_lunar;
            if (cb.on_config_changed) cb.on_config_changed(*config);
        } else if (sel == 3) {
            if (RunVisiblePagesMenu(config, cb)) {
                return true;
            }
            full = true;
        } else if (sel == 4) {
            config->switch_interval_min = NextValueInCycle(
                config->switch_interval_min, kSwitchIntervals,
                sizeof(kSwitchIntervals) / sizeof(kSwitchIntervals[0]));
            if (cb.on_config_changed) cb.on_config_changed(*config);
        }
    }
}

bool Note4SettingsUi::RunVisiblePagesMenu(Note4Config* config,
                                          const Note4SettingsCallbacks& cb) {
    size_t sel = 0;
    bool full = true;
    const size_t page_count =
        std::max<size_t>(1, cb.get_page_count ? cb.get_page_count() : 1);
    const uint32_t valid_mask =
        (page_count >= 32) ? 0xFFFFFFFFU : ((1U << page_count) - 1U);

    auto build = [&]() -> std::vector<MenuRow> {
        std::vector<MenuRow> rows;
        for (size_t i = 0; i < page_count; ++i) {
            const char* name =
                (cb.get_page_label && cb.get_page_label(i) != nullptr)
                    ? cb.get_page_label(i)
                    : "桌面";
            const bool vis = (config->visible_pages_mask & (1U << i)) != 0;
            rows.push_back({name, vis ? "✓ 显示" : "隐藏"});
        }
        return rows;
    };

    while (true) {
        const MenuResult res = RunMenuLoop(
            "设置 › 可见页面", build, &sel,
            "上/下: 选择   OK: 切换显示   长按上键: 返回", cb,
            config->global_bold, full);
        full = false;
        if (res == MenuResult::kBack) return false;
        if (res == MenuResult::kShutdown) return true;

        if (sel >= 32) continue;
        const uint32_t bit = 1U << sel;
        const uint32_t candidate = config->visible_pages_mask ^ bit;
        // Keep at least one currently-existing page visible at all times.
        if ((candidate & valid_mask) != 0) {
            config->visible_pages_mask = candidate;
            if (cb.on_config_changed) cb.on_config_changed(*config);
        }
    }
}

bool Note4SettingsUi::RunTimeWeatherMenu(Note4Config* config,
                                         const Note4SettingsCallbacks& cb) {
    size_t sel = 0;
    bool full = true;
    auto build = [&]() -> std::vector<MenuRow> {
        return {
            {"时间格式", config->use_24h ? "24 小时制" : "12 小时制"},
            {"当前城市", config->location_name[0] != '\0' ? config->location_name : "广州越秀"},
        };
    };

    while (true) {
        const MenuResult res = RunMenuLoop(
            "设置 › 时间天气", build, &sel,
            "上/下: 选择   OK: 切换   长按上键: 返回", cb,
            config->global_bold, full);
        full = false;
        if (res == MenuResult::kBack) return false;
        if (res == MenuResult::kShutdown) return true;

        if (sel == 0) {
            config->use_24h = !config->use_24h;
            if (cb.on_config_changed) cb.on_config_changed(*config);
        }
    }
}

bool Note4SettingsUi::RunNetworkMenu(Note4Config* config,
                                     const Note4SettingsCallbacks& cb) {
    size_t sel = 0;
    bool full = true;
    constexpr uint16_t kSyncIntervals[] = {15, 30, 60, 120};

    auto build = [&]() -> std::vector<MenuRow> {
        return {
            {"重新配网", config->wifi_ssid[0] != '\0' ? config->wifi_ssid : "未配网 ›"},
            {"待机联网", BoolText(config->standby_network)},
            {"Wi-Fi 模式", WifiModeText(config->wifi_mode)},
            {"同步周期", FormatIntervalMin(config->refresh_interval_min, false)},
            {"立即同步", "联网更新全部数据 ›"},
        };
    };

    while (true) {
        const MenuResult res = RunMenuLoop(
            "设置 › 网络同步", build, &sel,
            "上/下: 选择   OK: 确认/修改   长按上键: 返回", cb,
            config->global_bold, full);
        full = false;
        if (res == MenuResult::kBack) return false;
        if (res == MenuResult::kShutdown) return true;

        if (sel == 0) {
            const ConfirmResult c = RunConfirmDialog(
                "重新配网", "将清除当前 Wi-Fi 配置并等待 CLI 配网，",
                "确认继续吗？", cb, config->global_bold);
            if (c == ConfirmResult::kShutdown) return true;
            if (c == ConfirmResult::kConfirmed) {
                std::memset(config->wifi_ssid, 0, sizeof(config->wifi_ssid));
                std::memset(config->wifi_password, 0,
                            sizeof(config->wifi_password));
                if (cb.on_config_changed) cb.on_config_changed(*config);
                if (cb.on_reprovision_wifi) cb.on_reprovision_wifi();
                const StatusBarState sb =
                    cb.get_status_bar ? cb.get_status_bar() : StatusBarState{};
                ShowToast("重新配网", "已清除配置，请使用 CLI 配网", sb,
                          config->global_bold, false);
                vTaskDelay(pdMS_TO_TICKS(1600));
            }
            full = true;
        } else if (sel == 1) {
            config->standby_network = !config->standby_network;
            if (cb.on_config_changed) cb.on_config_changed(*config);
        } else if (sel == 2) {
            const uint8_t next =
                (static_cast<uint8_t>(config->wifi_mode) + 1) % 3;
            config->wifi_mode = static_cast<Note4WifiMode>(next);
            if (cb.on_config_changed) cb.on_config_changed(*config);
        } else if (sel == 3) {
            config->refresh_interval_min = NextValueInCycle(
                config->refresh_interval_min, kSyncIntervals,
                sizeof(kSyncIntervals) / sizeof(kSyncIntervals[0]));
            if (cb.on_config_changed) cb.on_config_changed(*config);
        } else if (sel == 4) {
            if (config->wifi_ssid[0] == '\0') {
                const StatusBarState sb =
                    cb.get_status_bar ? cb.get_status_bar() : StatusBarState{};
                ShowToast("无法同步", "未配置 Wi-Fi，请先配网", sb,
                          config->global_bold, false);
                vTaskDelay(pdMS_TO_TICKS(1800));
                full = true;
                continue;
            }
            if (config->wifi_mode == Note4WifiMode::kOffline) {
                const StatusBarState sb =
                    cb.get_status_bar ? cb.get_status_bar() : StatusBarState{};
                ShowToast("无法同步", "当前为离线模式，请先切换", sb,
                          config->global_bold, false);
                vTaskDelay(pdMS_TO_TICKS(1800));
                full = true;
                continue;
            }
            const ConfirmResult c = RunConfirmDialog(
                "立即同步", "将联网同步时间、天气、今日谨言",
                "及已启用桌面数据，确认开始？", cb, config->global_bold);
            if (c == ConfirmResult::kShutdown) return true;
            if (c == ConfirmResult::kConfirmed && cb.on_sync_now) {
                cb.on_sync_now([&](const char* msg) {
                    const StatusBarState sb =
                        cb.get_status_bar ? cb.get_status_bar()
                                          : StatusBarState{};
                    ShowToast("立即同步", msg, sb, config->global_bold, false);
                });
                vTaskDelay(pdMS_TO_TICKS(2000));
            }
            full = true;
        }
    }
}

bool Note4SettingsUi::RunMaintenanceMenu(Note4Config* config,
                                         const Note4SettingsCallbacks& cb) {
    size_t sel = 0;
    bool full = true;

    auto build = [&]() -> std::vector<MenuRow> {
        return {
            {"LED 指示灯", BoolText(config->led_enabled)},
            {"日志采集", BoolText(config->log_enabled)},
            {"重启设备", "立即重启 ›"},
            {"关机", "清屏并断电 ›"},
            {"恢复出厂设置", "清空配置并重启 ›"},
        };
    };

    while (true) {
        const MenuResult res = RunMenuLoop(
            "设置 › 系统维护", build, &sel,
            "上/下: 选择   OK: 确认/切换   长按上键: 返回", cb,
            config->global_bold, full);
        full = false;
        if (res == MenuResult::kBack) return false;
        if (res == MenuResult::kShutdown) return true;

        if (sel == 0) {
            config->led_enabled = !config->led_enabled;
            if (cb.on_config_changed) cb.on_config_changed(*config);
        } else if (sel == 1) {
            config->log_enabled = !config->log_enabled;
            if (cb.on_config_changed) cb.on_config_changed(*config);
        } else if (sel == 2) {
            const ConfirmResult c = RunConfirmDialog(
                "重启设备", "确认立即重启 Zectrix NOTE4？", nullptr, cb,
                config->global_bold);
            if (c == ConfirmResult::kShutdown) return true;
            if (c == ConfirmResult::kConfirmed && cb.on_reboot) {
                cb.on_reboot();
            }
            full = true;
        } else if (sel == 3) {
            const ConfirmResult c = RunConfirmDialog(
                "关机", "将清空墨水屏并切断电池供电，", "确认立即关机？", cb,
                config->global_bold);
            if (c == ConfirmResult::kShutdown) return true;
            if (c == ConfirmResult::kConfirmed) {
                return true;
            }
            full = true;
        } else if (sel == 4) {
            const ConfirmResult c = RunConfirmDialog(
                "恢复出厂设置", "将清除全部 Wi-Fi、城市与偏好设置",
                "并自动重启，确认继续？", cb, config->global_bold);
            if (c == ConfirmResult::kShutdown) return true;
            if (c == ConfirmResult::kConfirmed && cb.on_factory_reset) {
                cb.on_factory_reset();
            }
            full = true;
        }
    }
}

bool Note4SettingsUi::RunAboutScreen(const Note4Config& config,
                                     const Note4SettingsCallbacks& cb) {
    const Note4DeviceAboutInfo info =
        cb.get_about_info ? cb.get_about_info() : Note4DeviceAboutInfo{};
    const ZectrixPowerSnapshot power =
        cb.get_power_snapshot ? cb.get_power_snapshot() : ZectrixPowerSnapshot{};
    const StatusBarState sb_base =
        cb.get_status_bar ? cb.get_status_bar() : StatusBarState{};

    if (canvas_ == nullptr) {
        return false;
    }
    canvas_->SetGlobalBold(config.global_bold);
    canvas_->Clear(true);

    StatusBarState sb = sb_base;
    sb.page_count = 0;
    sb.left_label = "设置 › 关于";
    Note4StatusBar::Render(*canvas_, sb);

    // Header title (use Zh14 for firmware_version so 'v' glyph renders cleanly)
    canvas_->TextUtf8(16, 38, info.app_name, Note4FontZh14(), true);
    canvas_->TextUtf8Right(384, 38, info.firmware_version, Note4FontZh14(),
                           true);
    canvas_->HLine(16, 58, 368, true);

    char hw_buf[48] = {};
    std::snprintf(hw_buf, sizeof(hw_buf), "ESP32-S3  (%uMB Flash / %uMB PSRAM)",
                  static_cast<unsigned>(info.flash_mb),
                  static_cast<unsigned>(info.psram_mb));

    char bat_buf[64] = {};
    const char* rtc_str = info.rtc_ok ? "RTC 正常" : "RTC 异常";
    if (power.battery_valid) {
        const unsigned bat_pct =
            power.charge.full ? 100U : static_cast<unsigned>(power.battery_percent);
        std::snprintf(bat_buf, sizeof(bat_buf), "%u%% (%umV) · %s",
                      bat_pct, static_cast<unsigned>(power.battery_mv), rtc_str);
    } else {
        std::snprintf(bat_buf, sizeof(bat_buf), "无电池 · %s", rtc_str);
    }

    struct InfoRow {
        const char* k;
        const char* v;
    };
    const InfoRow rows[] = {
        {"固件版本", info.firmware_version},
        {"编译时间", info.build_time},
        {"ESP-IDF", info.idf_version[0] != '\0' ? info.idf_version : "v5.5"},
        {"硬件平台", hw_buf},
        {"Wi-Fi MAC", info.wifi_mac[0] != '\0' ? info.wifi_mac : "--"},
        {"电池 / RTC", bat_buf},
        {"当前城市", config.location_name[0] != '\0' ? config.location_name : "广州越秀"},
    };

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
        const int y = 68 + static_cast<int>(i) * 28;
        canvas_->TextUtf8(18, y, rows[i].k, Note4FontZh12(), true);
        canvas_->TextUtf8Right(382, y, rows[i].v, Note4FontZh12(), true);
        if (i + 1 < sizeof(rows) / sizeof(rows[0])) {
            canvas_->DashedHLine(18, y + 20, 364, 2, 3, true);
        }
    }

    canvas_->HLine(0, kFooterTop, Note4Canvas::kWidth, true);
    canvas_->TextUtf8Centered(Note4Canvas::kWidth / 2, kFooterTop + 6,
                              "长按上键: 返回设置", Note4FontZh12(), true);

    PushFull();

    while (true) {
        ZectrixButtonEvent evt;
        if (board_ == nullptr || !board_->WaitButton(&evt, portMAX_DELAY)) {
            continue;
        }
        if (evt.button == ZectrixButton::kUpDown &&
            evt.action == ZectrixButtonAction::kLongPress) {
            return true;
        }
        if ((evt.button == ZectrixButton::kUp ||
             evt.button == ZectrixButton::kOk) &&
            evt.action == ZectrixButtonAction::kLongPress) {
            return false;
        }
    }
}
