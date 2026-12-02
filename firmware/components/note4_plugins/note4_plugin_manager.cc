#include "note4_plugin_manager.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

#include "default_desktop1_n4p.h"
#include "default_desktop2_n4p.h"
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

void TouchMarkerFile(const std::string& path) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (fp != nullptr) {
        std::fputc('1', fp);
        std::fflush(fp);
        fsync(fileno(fp));
        std::fclose(fp);
    }
}

void SetErr(std::string* out, const char* msg) {
    if (out != nullptr && msg != nullptr) {
        *out = msg;
    }
}

int CompareSemver(const char* a, const char* b) {
    int a_maj = 0, a_min = 0, a_pat = 0;
    int b_maj = 0, b_min = 0, b_pat = 0;
    if (a != nullptr) {
        std::sscanf(a, "%d.%d.%d", &a_maj, &a_min, &a_pat);
    }
    if (b != nullptr) {
        std::sscanf(b, "%d.%d.%d", &b_maj, &b_min, &b_pat);
    }
    if (a_maj != b_maj) return (a_maj < b_maj) ? -1 : 1;
    if (a_min != b_min) return (a_min < b_min) ? -1 : 1;
    if (a_pat != b_pat) return (a_pat < b_pat) ? -1 : 1;
    return 0;
}

std::string PeekPackageVersion(const uint8_t* pkg_data, size_t pkg_len) {
    if (pkg_data == nullptr || pkg_len < sizeof(note4_plugin::Header)) {
        return {};
    }
    note4_plugin::Header hdr = {};
    std::memcpy(&hdr, pkg_data, sizeof(hdr));
    if (std::memcmp(hdr.magic, note4_plugin::kMagic, 4) != 0 ||
        hdr.manifest_json_size == 0 ||
        sizeof(hdr) + hdr.manifest_json_size > pkg_len) {
        return {};
    }
    std::string json_str(
        reinterpret_cast<const char*>(pkg_data + sizeof(hdr)),
        hdr.manifest_json_size);
    cJSON* root = cJSON_Parse(json_str.c_str());
    if (root == nullptr) {
        return {};
    }
    std::string ver;
    const cJSON* v = cJSON_GetObjectItem(root, "version");
    if (cJSON_IsString(v) && v->valuestring != nullptr) {
        ver = v->valuestring;
    }
    cJSON_Delete(root);
    return ver;
}

}  // namespace

Note4PluginManager::Note4PluginManager(const char* storage_dir)
    : storage_dir_(storage_dir != nullptr ? storage_dir : "/storage") {}

Note4PluginManager::~Note4PluginManager() {
#ifndef NOTE4_PLUGIN_HOST_BUILD
    std::lock_guard<std::mutex> lock(mutex_);
    bound_slots_.clear();
    slots_.clear();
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

void Note4PluginManager::RefreshSlotIndicesLocked() {
    for (size_t i = 0; i < slots_.size(); ++i) {
        slots_[i]->SetSlotIndex(i);
    }
}

void Note4PluginManager::NotifyChanged() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = on_changed_;
    }
    if (cb) {
        cb();
    }
}

esp_err_t Note4PluginManager::Init() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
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
            auto plugin = std::make_shared<Note4DesktopPlugin>();
            plugin->SetHostContext(last_ctx_);
            std::string err_msg;
            if (plugin->LoadFromPackage(raw.data(), raw.size(), &err_msg) == ESP_OK) {
                const size_t compacted_slot = slots_.size();
                if (compacted_slot != i) {
                    // Compact any gap left by a missing/corrupt lower slot so
                    // slot_k.n4p always matches slots_[k].
                    const std::string target = SlotPath(compacted_slot, "n4p");
                    if (FileExists(target)) {
                        std::remove(target.c_str());
                    }
                    std::rename(path.c_str(), target.c_str());
                }
                plugin->RestoreCachedData();
                slots_.push_back(std::move(plugin));
            } else {
#ifndef NOTE4_PLUGIN_HOST_BUILD
                ESP_LOGW(kTag, "removing invalid plugin %s: %s",
                         path.c_str(), err_msg.c_str());
#endif
                std::remove(path.c_str());
            }
        }

        RefreshSlotIndicesLocked();
    }

    // First boot or corrupt slot 0: automatically install built-in Desktop 1 (.n4p).
    if (Count() == 0) {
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

    // Seed built-in Desktop 2 (Multi-Agent Task Board) once on fresh flash or
    // when upgrading from older firmware that only shipped Desktop 1. A marker
    // file ensures it is not re-added if the user explicitly removes slot 2.
    const std::string d2_marker = storage_dir_ + "/.d2_seeded";
    if (!FileExists(d2_marker)) {
        if (FindById("desktop2_agent") == nullptr &&
            Count() < note4_plugin::kMaxDesktopSlots) {
            std::string err_msg;
            esp_err_t err = AddPlugin(
                note4_default_plugins::kDesktop2AgentN4p,
                sizeof(note4_default_plugins::kDesktop2AgentN4p), nullptr,
                &err_msg);
            if (err == ESP_OK) {
                TouchMarkerFile(d2_marker);
            } else {
#ifndef NOTE4_PLUGIN_HOST_BUILD
                ESP_LOGW(kTag, "factory Desktop 2 install failed: %s",
                         err_msg.c_str());
#endif
            }
        } else {
            TouchMarkerFile(d2_marker);
        }
    }

    // Auto-upgrade an older built-in Desktop 2 (e.g. 1.0.0 -> 1.1.0) when
    // flashing newer firmware onto a device that already has slot_*.n4p.
    if (auto existing_d2 = FindById("desktop2_agent"); existing_d2 != nullptr) {
        const std::string factory_ver = PeekPackageVersion(
            note4_default_plugins::kDesktop2AgentN4p,
            sizeof(note4_default_plugins::kDesktop2AgentN4p));
        if (!factory_ver.empty() &&
            CompareSemver(existing_d2->version(), factory_ver.c_str()) < 0) {
            std::string err_msg;
            esp_err_t err = ReplacePlugin(
                existing_d2->SlotIndex(),
                note4_default_plugins::kDesktop2AgentN4p,
                sizeof(note4_default_plugins::kDesktop2AgentN4p), &err_msg);
            if (err != ESP_OK) {
#ifndef NOTE4_PLUGIN_HOST_BUILD
                ESP_LOGW(kTag, "factory Desktop 2 auto-upgrade failed: %s",
                         err_msg.c_str());
#endif
            }
        }
    }

    return ESP_OK;
}

esp_err_t Note4PluginManager::AddPlugin(const uint8_t* pkg_data, size_t pkg_len,
                                        size_t* out_slot_index,
                                        std::string* out_error) {
    Note4PluginHostContext ctx_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (slots_.size() >= note4_plugin::kMaxDesktopSlots) {
            SetErr(out_error, "maximum desktop plugin slots reached");
            return ESP_ERR_NO_MEM;
        }
        ctx_copy = last_ctx_;
    }

    // Stage 1: Validate & sandbox dry-run render BEFORE touching storage or holding lock.
    auto candidate = std::make_shared<Note4DesktopPlugin>();
    candidate->SetHostContext(ctx_copy);
    esp_err_t err = candidate->LoadFromPackage(pkg_data, pkg_len, out_error);
    if (err != ESP_OK) {
        return err;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (slots_.size() >= note4_plugin::kMaxDesktopSlots) {
            SetErr(out_error, "maximum desktop plugin slots reached");
            return ESP_ERR_NO_MEM;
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

        candidate->SetHostContext(last_ctx_);
        candidate->RestoreCachedData();
        candidate->SetSlotIndex(new_slot);
        slots_.push_back(std::move(candidate));
        if (out_slot_index != nullptr) {
            *out_slot_index = new_slot;
        }
    }

    NotifyChanged();
    return ESP_OK;
}

esp_err_t Note4PluginManager::ReplacePlugin(size_t slot_index,
                                            const uint8_t* pkg_data,
                                            size_t pkg_len,
                                            std::string* out_error) {
    Note4PluginHostContext ctx_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (slot_index >= slots_.size()) {
            SetErr(out_error, "desktop slot index out of range");
            return ESP_ERR_INVALID_ARG;
        }
        ctx_copy = last_ctx_;
    }

    // Stage 1: Validate candidate & dry-run render in memory FIRST.
    auto candidate = std::make_shared<Note4DesktopPlugin>();
    candidate->SetHostContext(ctx_copy);
    esp_err_t err = candidate->LoadFromPackage(pkg_data, pkg_len, out_error);
    if (err != ESP_OK) {
        return err;  // Previous plugin remains 100% untouched.
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (slot_index >= slots_.size()) {
            SetErr(out_error, "desktop slot index out of range");
            return ESP_ERR_INVALID_ARG;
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
            FileExists(live_path) &&
            (std::rename(live_path.c_str(), bak_path.c_str()) == 0);

        if (std::rename(tmp_path.c_str(), live_path.c_str()) != 0) {
            std::remove(tmp_path.c_str());
            if (had_backup) {
                std::rename(bak_path.c_str(), live_path.c_str());
            }
            SetErr(out_error, "commit swap failed; rolled back to previous desktop");
            return ESP_FAIL;
        }

        // Stage 4: Fast byte-identity readback after rename (avoids redundant
        // second JSON parse + 15 KB dry-run render since Stage 1 already passed).
        std::vector<uint8_t> committed_bytes;
        if (ReadFile(live_path, &committed_bytes) != ESP_OK ||
            committed_bytes.size() != pkg_len ||
            std::memcmp(committed_bytes.data(), pkg_data, pkg_len) != 0) {
            std::remove(live_path.c_str());
            if (had_backup) {
                std::rename(bak_path.c_str(), live_path.c_str());
            }
            SetErr(out_error, "post-commit verification failed; rolled back");
            return ESP_FAIL;
        }

        // Stage 5: Commit succeeded — remove backup and swap live slot!
        // Note: any plugin currently referenced by PageManager/SyncManager stays
        // alive in bound_slots_ until the main loop executes BindToManagers().
        if (had_backup) {
            std::remove(bak_path.c_str());
        }
        candidate->SetHostContext(last_ctx_);
        candidate->RestoreCachedData();
        candidate->SetSlotIndex(slot_index);
        slots_[slot_index] = std::move(candidate);
    }

    NotifyChanged();
    return ESP_OK;
}

esp_err_t Note4PluginManager::RemovePlugin(size_t slot_index,
                                           std::string* out_error) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (slots_.size() <= 1) {
            SetErr(out_error, "cannot remove the last active desktop");
            return ESP_ERR_INVALID_STATE;
        }
        if (slot_index >= slots_.size()) {
            SetErr(out_error, "desktop slot index out of range");
            return ESP_ERR_INVALID_ARG;
        }

        const std::string target_path = SlotPath(slot_index, "n4p");
        if (FileExists(target_path) && std::remove(target_path.c_str()) != 0) {
            SetErr(out_error, "failed to remove plugin file from storage");
            return ESP_FAIL;
        }
        for (size_t i = slot_index + 1; i < slots_.size(); ++i) {
            const std::string src = SlotPath(i, "n4p");
            const std::string dst = SlotPath(i - 1, "n4p");
            if (FileExists(src) && std::rename(src.c_str(), dst.c_str()) != 0) {
#ifndef NOTE4_PLUGIN_HOST_BUILD
                ESP_LOGW(kTag, "failed to compact %s -> %s",
                         src.c_str(), dst.c_str());
#endif
            }
        }
        slots_.erase(slots_.begin() + static_cast<std::ptrdiff_t>(slot_index));
        RefreshSlotIndicesLocked();
    }

    NotifyChanged();
    return ESP_OK;
}

esp_err_t Note4PluginManager::RestoreFactoryDesktop1(std::string* out_error) {
    if (Count() == 0) {
        return AddPlugin(note4_default_plugins::kDesktop1WeatherN4p,
                         sizeof(note4_default_plugins::kDesktop1WeatherN4p),
                         nullptr, out_error);
    }
    return ReplacePlugin(0, note4_default_plugins::kDesktop1WeatherN4p,
                         sizeof(note4_default_plugins::kDesktop1WeatherN4p),
                         out_error);
}

esp_err_t Note4PluginManager::RestoreFactoryDesktops(std::string* out_error) {
    esp_err_t err = RestoreFactoryDesktop1(out_error);
    if (err != ESP_OK) {
        return err;
    }

    while (Count() > 2) {
        err = RemovePlugin(Count() - 1, out_error);
        if (err != ESP_OK) {
            return err;
        }
    }

    if (Count() < 2) {
        err = AddPlugin(note4_default_plugins::kDesktop2AgentN4p,
                        sizeof(note4_default_plugins::kDesktop2AgentN4p),
                        nullptr, out_error);
    } else {
        err = ReplacePlugin(1, note4_default_plugins::kDesktop2AgentN4p,
                            sizeof(note4_default_plugins::kDesktop2AgentN4p),
                            out_error);
    }
    if (err == ESP_OK) {
        TouchMarkerFile(storage_dir_ + "/.d2_seeded");
    }
    return err;
}

void Note4PluginManager::UpdateHostContext(const Note4PluginHostContext& ctx) {
    std::vector<std::shared_ptr<Note4DesktopPlugin>> snapshot;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_ctx_ = ctx;
        snapshot = slots_;
    }
    for (auto& p : snapshot) {
        p->SetHostContext(ctx);
    }
}

void Note4PluginManager::BindToManagers(
    Note4PageManager& page_mgr, Note4SyncManager& sync_mgr,
    const std::vector<Note4SyncProvider*>& system_providers) {
    const size_t prev_active = page_mgr.ActiveIndex();
    const bool was_minus_one = page_mgr.IsShowingMinusOne();

    std::vector<std::shared_ptr<Note4DesktopPlugin>> new_bound;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        new_bound = slots_;
    }

    page_mgr.ClearPages();
    for (auto& p : new_bound) {
        page_mgr.RegisterPage(p.get());
    }
    if (!new_bound.empty()) {
        page_mgr.SetActiveIndex(std::min(prev_active, new_bound.size() - 1));
    }
    if (was_minus_one) {
        page_mgr.ShowMinusOne();
    }

    sync_mgr.ClearProviders();
    for (Note4SyncProvider* sys : system_providers) {
        sync_mgr.RegisterProvider(sys);
    }
    for (auto& p : new_bound) {
        sync_mgr.RegisterProvider(p.get());
    }

    // Only drop previous plugin instances AFTER PageManager and SyncManager
    // no longer hold raw pointers to them.
    std::vector<std::shared_ptr<Note4DesktopPlugin>> retired;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        retired = std::move(bound_slots_);
        bound_slots_ = std::move(new_bound);
    }
}

size_t Note4PluginManager::Count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return slots_.size();
}

std::shared_ptr<Note4DesktopPlugin> Note4PluginManager::At(size_t index) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (index < slots_.size()) ? slots_[index] : nullptr;
}

std::shared_ptr<Note4DesktopPlugin> Note4PluginManager::FindById(
    const std::string& id) const {
    if (id.empty()) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& p : slots_) {
        if (p != nullptr && p->id() != nullptr && id == p->id()) {
            return p;
        }
    }
    return nullptr;
}

std::vector<Note4PluginSlotInfo> Note4PluginManager::ListSlots() const {
    std::lock_guard<std::mutex> lock(mutex_);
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
