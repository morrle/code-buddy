#include "note4_plugin_manager.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

#include "default_desktop1_n4p.h"
#include "note4_page_manager.h"
#include "note4_sync_manager.h"

#ifndef NOTE4_PLUGIN_HOST_BUILD
#include "esp_log.h"
#include "esp_spiffs.h"
#endif

namespace {

#ifndef NOTE4_PLUGIN_HOST_BUILD
constexpr char kTag[] = "note4_plugmgr";
#endif

bool FileExists(const std::string& path) {
    struct stat st = {};
    return stat(path.c_str(), &st) == 0;
}

void SetErr(std::string* out, const char* msg) {
    if (out != nullptr && msg != nullptr) {
        *out = msg;
    }
}

}  // namespace

Note4PluginManager::Note4PluginManager(const char* storage_dir)
    : storage_dir_(storage_dir != nullptr ? storage_dir : "/storage") {}

Note4PluginManager::~Note4PluginManager() {
#ifndef NOTE4_PLUGIN_HOST_BUILD
    if (mounted_) {
        esp_vfs_spiffs_unregister("assets");
        mounted_ = false;
    }
#endif
}

std::string Note4PluginManager::SlotPath(size_t slot_index,
                                         const char* ext) const {
    return storage_dir_ + "/slot_" + std::to_string(slot_index) + "." + ext;
}

esp_err_t Note4PluginManager::ReadFile(const std::string& path,
                                       std::vector<uint8_t>* out) const {
    if (out == nullptr) return ESP_ERR_INVALID_ARG;
    out->clear();

    FILE* fp = std::fopen(path.c_str(), "rb");
    if (fp == nullptr) {
        return ESP_ERR_NOT_FOUND;
    }
    if (std::fseek(fp, 0, SEEK_END) != 0) {
        std::fclose(fp);
        return ESP_FAIL;
    }
    const long sz = std::ftell(fp);
    if (sz <= 0 || static_cast<size_t>(sz) > note4_plugin::kMaxPackageBytes) {
        std::fclose(fp);
        return ESP_ERR_INVALID_SIZE;
    }
    std::rewind(fp);
    out->resize(static_cast<size_t>(sz));
    const size_t nread = std::fread(out->data(), 1, out->size(), fp);
    std::fclose(fp);
    return (nread == out->size()) ? ESP_OK : ESP_FAIL;
}

esp_err_t Note4PluginManager::WriteAndVerifyFile(const std::string& path,
                                                 const uint8_t* data,
                                                 size_t len) const {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (fp == nullptr) {
        return ESP_FAIL;
    }
    const size_t written = std::fwrite(data, 1, len, fp);
    std::fflush(fp);
    fsync(fileno(fp));
    std::fclose(fp);
    if (written != len) {
        std::remove(path.c_str());
        return ESP_FAIL;
    }

    // Readback verification to guarantee flash integrity before committing!
    std::vector<uint8_t> verify;
    if (ReadFile(path, &verify) != ESP_OK || verify.size() != len ||
        std::memcmp(verify.data(), data, len) != 0) {
        std::remove(path.c_str());
        return ESP_ERR_INVALID_CRC;
    }
    return ESP_OK;
}

void Note4PluginManager::RecoverInterruptedBackups() {
    for (size_t i = 0; i < note4_plugin::kMaxDesktopSlots; ++i) {
        const std::string tmp = SlotPath(i, "tmp");
        const std::string bak = SlotPath(i, "bak");
        const std::string live = SlotPath(i, "n4p");
        if (FileExists(tmp)) {
            std::remove(tmp.c_str());
        }
        if (FileExists(bak)) {
            if (!FileExists(live)) {
                // Power loss happened between moving live->bak and tmp->live: rollback!
                std::rename(bak.c_str(), live.c_str());
            } else {
                // Verify live; if corrupt, rollback to bak!
                std::vector<uint8_t> raw;
                auto probe = std::make_unique<Note4DesktopPlugin>();
                if (ReadFile(live, &raw) != ESP_OK ||
                    probe->LoadFromPackage(raw.data(), raw.size()) != ESP_OK) {
                    std::remove(live.c_str());
                    std::rename(bak.c_str(), live.c_str());
                } else {
                    std::remove(bak.c_str());
                }
            }
        }
    }
}

void Note4PluginManager::RefreshSlotIndices() {
    for (size_t i = 0; i < slots_.size(); ++i) {
        slots_[i]->SetSlotIndex(i);
    }
}

esp_err_t Note4PluginManager::Init() {
#ifndef NOTE4_PLUGIN_HOST_BUILD
    if (!mounted_) {
        esp_vfs_spiffs_conf_t conf = {};
        conf.base_path = storage_dir_.c_str();
        conf.partition_label = "assets";
        conf.max_files = 8;
        conf.format_if_mount_failed = true;
        esp_err_t err = esp_vfs_spiffs_register(&conf);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "SPIFFS mount failed: %s", esp_err_to_name(err));
            return err;
        }
        mounted_ = true;
    }
#endif

    RecoverInterruptedBackups();
    slots_.clear();

    for (size_t i = 0; i < note4_plugin::kMaxDesktopSlots; ++i) {
        const std::string path = SlotPath(i, "n4p");
        std::vector<uint8_t> raw;
        if (ReadFile(path, &raw) != ESP_OK) {
            continue;
        }
        auto plugin = std::make_unique<Note4DesktopPlugin>();
        plugin->SetHostContext(last_ctx_);
        std::string err_msg;
        if (plugin->LoadFromPackage(raw.data(), raw.size(), &err_msg) == ESP_OK) {
            plugin->RestoreCachedData();
            slots_.push_back(std::move(plugin));
        } else {
#ifndef NOTE4_PLUGIN_HOST_BUILD
            ESP_LOGW(kTag, "ignoring invalid plugin %s: %s",
                     path.c_str(), err_msg.c_str());
#endif
        }
    }

    // First boot or corrupt slot 0: automatically install factory Desktop 1 (.n4p).
    if (slots_.empty()) {
        std::string err_msg;
        esp_err_t err = AddPlugin(
            note4_default_plugins::kDesktop1WeatherN4p,
            sizeof(note4_default_plugins::kDesktop1WeatherN4p), nullptr,
            &err_msg);
        if (err != ESP_OK) {
#ifndef NOTE4_PLUGIN_HOST_BUILD
            ESP_LOGE(kTag, "factory Desktop 1 install failed: %s",
                     err_msg.c_str());
#endif
            return err;
        }
    }

    RefreshSlotIndices();
    return ESP_OK;
}

esp_err_t Note4PluginManager::AddPlugin(const uint8_t* pkg_data, size_t pkg_len,
                                        size_t* out_slot_index,
                                        std::string* out_error) {
    if (slots_.size() >= note4_plugin::kMaxDesktopSlots) {
        SetErr(out_error, "maximum desktop plugin slots reached");
        return ESP_ERR_NO_MEM;
    }

    // Stage 1: Validate & sandbox dry-run render BEFORE touching storage.
    auto candidate = std::make_unique<Note4DesktopPlugin>();
    candidate->SetHostContext(last_ctx_);
    esp_err_t err = candidate->LoadFromPackage(pkg_data, pkg_len, out_error);
    if (err != ESP_OK) {
        return err;
    }

    // Stage 2: Atomic write + readback verify to .tmp, then commit to .n4p.
    const size_t new_slot = slots_.size();
    const std::string tmp_path = SlotPath(new_slot, "tmp");
    const std::string live_path = SlotPath(new_slot, "n4p");

    err = WriteAndVerifyFile(tmp_path, pkg_data, pkg_len);
    if (err != ESP_OK) {
        SetErr(out_error, "flash write/verify failed; add rolled back");
        return err;
    }

    if (FileExists(live_path)) {
        std::remove(live_path.c_str());
    }
    if (std::rename(tmp_path.c_str(), live_path.c_str()) != 0) {
        std::remove(tmp_path.c_str());
        SetErr(out_error, "atomic commit rename failed; add rolled back");
        return ESP_FAIL;
    }

    candidate->RestoreCachedData();
    candidate->SetSlotIndex(new_slot);
    slots_.push_back(std::move(candidate));
    if (out_slot_index != nullptr) {
        *out_slot_index = new_slot;
    }
    if (on_changed_) {
        on_changed_();
    }
    return ESP_OK;
}

esp_err_t Note4PluginManager::ReplacePlugin(size_t slot_index,
                                            const uint8_t* pkg_data,
                                            size_t pkg_len,
                                            std::string* out_error) {
    if (slot_index >= slots_.size()) {
        SetErr(out_error, "desktop slot index out of range");
        return ESP_ERR_INVALID_ARG;
    }

    // Stage 1: Validate candidate & dry-run render in memory FIRST.
    auto candidate = std::make_unique<Note4DesktopPlugin>();
    candidate->SetHostContext(last_ctx_);
    esp_err_t err = candidate->LoadFromPackage(pkg_data, pkg_len, out_error);
    if (err != ESP_OK) {
        return err;  // Previous plugin remains 100% untouched.
    }

    const std::string live_path = SlotPath(slot_index, "n4p");
    const std::string tmp_path = SlotPath(slot_index, "tmp");
    const std::string bak_path = SlotPath(slot_index, "bak");

    // Stage 2: Write & verify candidate to .tmp.
    err = WriteAndVerifyFile(tmp_path, pkg_data, pkg_len);
    if (err != ESP_OK) {
        SetErr(out_error, "staged write failed; previous desktop preserved");
        return err;
    }

    // Stage 3: Backup existing .n4p -> .bak, then swap .tmp -> .n4p.
    if (FileExists(bak_path)) {
        std::remove(bak_path.c_str());
    }
    const bool had_backup =
        FileExists(live_path) && (std::rename(live_path.c_str(), bak_path.c_str()) == 0);

    if (std::rename(tmp_path.c_str(), live_path.c_str()) != 0) {
        std::remove(tmp_path.c_str());
        if (had_backup) {
            std::rename(bak_path.c_str(), live_path.c_str());
        }
        SetErr(out_error, "commit swap failed; rolled back to previous desktop");
        return ESP_FAIL;
    }

    // Stage 4: Reload from committed file to prove persisted image is healthy!
    std::vector<uint8_t> committed_bytes;
    auto verified = std::make_unique<Note4DesktopPlugin>();
    verified->SetHostContext(last_ctx_);
    if (ReadFile(live_path, &committed_bytes) != ESP_OK ||
        verified->LoadFromPackage(committed_bytes.data(),
                                  committed_bytes.size(), out_error) != ESP_OK) {
        // Automatic rollback to .bak!
        std::remove(live_path.c_str());
        if (had_backup) {
            std::rename(bak_path.c_str(), live_path.c_str());
        }
        SetErr(out_error, "post-commit verification failed; rolled back");
        return ESP_FAIL;
    }

    // Stage 5: Commit succeeded — remove backup and swap live slot!
    if (had_backup) {
        std::remove(bak_path.c_str());
    }
    verified->RestoreCachedData();
    verified->SetSlotIndex(slot_index);
    slots_[slot_index] = std::move(verified);
    if (on_changed_) {
        on_changed_();
    }
    return ESP_OK;
}

esp_err_t Note4PluginManager::RemovePlugin(size_t slot_index,
                                           std::string* out_error) {
    if (slots_.size() <= 1) {
        SetErr(out_error, "cannot remove the last active desktop");
        return ESP_ERR_INVALID_STATE;
    }
    if (slot_index >= slots_.size()) {
        SetErr(out_error, "desktop slot index out of range");
        return ESP_ERR_INVALID_ARG;
    }

    std::remove(SlotPath(slot_index, "n4p").c_str());
    for (size_t i = slot_index + 1; i < slots_.size(); ++i) {
        std::rename(SlotPath(i, "n4p").c_str(),
                    SlotPath(i - 1, "n4p").c_str());
    }
    slots_.erase(slots_.begin() + static_cast<std::ptrdiff_t>(slot_index));
    RefreshSlotIndices();
    if (on_changed_) {
        on_changed_();
    }
    return ESP_OK;
}

esp_err_t Note4PluginManager::RestoreFactoryDesktop1(std::string* out_error) {
    if (slots_.empty()) {
        return AddPlugin(note4_default_plugins::kDesktop1WeatherN4p,
                         sizeof(note4_default_plugins::kDesktop1WeatherN4p),
                         nullptr, out_error);
    }
    return ReplacePlugin(0, note4_default_plugins::kDesktop1WeatherN4p,
                         sizeof(note4_default_plugins::kDesktop1WeatherN4p),
                         out_error);
}

void Note4PluginManager::UpdateHostContext(const Note4PluginHostContext& ctx) {
    last_ctx_ = ctx;
    for (auto& p : slots_) {
        p->SetHostContext(ctx);
    }
}

void Note4PluginManager::BindToManagers(
    Note4PageManager& page_mgr, Note4SyncManager& sync_mgr,
    const std::vector<Note4SyncProvider*>& system_providers) {
    const size_t prev_active = page_mgr.ActiveIndex();
    const bool was_minus_one = page_mgr.IsShowingMinusOne();

    page_mgr.ClearPages();
    for (auto& p : slots_) {
        page_mgr.RegisterPage(p.get());
    }
    if (!slots_.empty()) {
        page_mgr.SetActiveIndex(std::min(prev_active, slots_.size() - 1));
    }
    if (was_minus_one) {
        page_mgr.ShowMinusOne();
    }

    sync_mgr.ClearProviders();
    for (Note4SyncProvider* sys : system_providers) {
        sync_mgr.RegisterProvider(sys);
    }
    for (auto& p : slots_) {
        sync_mgr.RegisterProvider(p.get());
    }
}

Note4DesktopPlugin* Note4PluginManager::At(size_t index) const {
    return (index < slots_.size()) ? slots_[index].get() : nullptr;
}

std::vector<Note4PluginSlotInfo> Note4PluginManager::ListSlots() const {
    std::vector<Note4PluginSlotInfo> list;
    list.reserve(slots_.size());
    for (size_t i = 0; i < slots_.size(); ++i) {
        Note4PluginSlotInfo info;
        info.slot_index = i;
        info.id = slots_[i]->id();
        info.name = slots_[i]->status_label();
        info.version = slots_[i]->version();
        info.crc32 = slots_[i]->crc32();
        info.package_size = slots_[i]->package_size();
        list.push_back(std::move(info));
    }
    return list;
}
