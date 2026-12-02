#ifndef NOTE4_PLUGIN_MANAGER_H_
#define NOTE4_PLUGIN_MANAGER_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "esp_err.h"
#include "note4_plugin_format.h"
#include "note4_plugin_runtime.h"

class Note4PageManager;
class Note4SyncManager;

struct Note4PluginSlotInfo {
    size_t slot_index = 0;
    std::string id;
    std::string name;
    std::string version;
    uint32_t crc32 = 0;
    size_t package_size = 0;
};

// Manages single-file (.n4p) desktop plugins stored on the 6MB SPIFFS `assets`
// partition. Supports transactional Add / Replace / Remove with automatic
// rollback on validation, dry-run render, or storage failure.
class Note4PluginManager {
public:
    explicit Note4PluginManager(const char* storage_dir = "/storage");
    ~Note4PluginManager();

    // Mount SPIFFS (on ESP32), recover any interrupted replacement backups,
    // load all persisted slot_*.n4p plugins, and install built-in Desktop 1 & 2 if missing.
    esp_err_t Init();

    // Transactional ADD: validates .n4p + dry-run renders + atomically persists.
    // On failure, leaves existing slots completely untouched.
    esp_err_t AddPlugin(const uint8_t* pkg_data, size_t pkg_len,
                        size_t* out_slot_index = nullptr,
                        std::string* out_error = nullptr);

    // Transactional REPLACE of an existing desktop slot (0..Count()-1).
    // Preserves a .bak copy and automatically rolls back to the previous plugin
    // if validation, dry-run render, flash write, or reload fails.
    esp_err_t ReplacePlugin(size_t slot_index, const uint8_t* pkg_data,
                            size_t pkg_len, std::string* out_error = nullptr);

    // Remove a desktop slot (always keeps at least 1 desktop active).
    esp_err_t RemovePlugin(size_t slot_index, std::string* out_error = nullptr);

    // Restore built-in factory Desktop 1 (.n4p) into slot 0.
    esp_err_t RestoreFactoryDesktop1(std::string* out_error = nullptr);

    // Restore built-in factory Desktop 1 (slot 0) and Desktop 2 (slot 1).
    esp_err_t RestoreFactoryDesktops(std::string* out_error = nullptr);

    // Update host context (time/config/battery) across all active plugins.
    void UpdateHostContext(const Note4PluginHostContext& ctx);

    // Bind active plugins into Note4PageManager & Note4SyncManager cleanly.
    // Permanent Minus-One Screen and system_providers (e.g. TimeSyncProvider) are preserved.
    void BindToManagers(Note4PageManager& page_mgr,
                        Note4SyncManager& sync_mgr,
                        const std::vector<Note4SyncProvider*>& system_providers);

    void SetOnChangedCallback(std::function<void()> cb) {
        std::lock_guard<std::mutex> lock(mutex_);
        on_changed_ = std::move(cb);
    }

    size_t Count() const;
    std::shared_ptr<Note4DesktopPlugin> At(size_t index) const;
    std::shared_ptr<Note4DesktopPlugin> FindById(const std::string& id) const;
    std::vector<Note4PluginSlotInfo> ListSlots() const;

private:
    std::string SlotPath(size_t slot_index, const char* ext) const;
    esp_err_t WriteAndVerifyFile(const std::string& path,
                                 const uint8_t* data, size_t len) const;
    esp_err_t ReadFile(const std::string& path,
                       std::vector<uint8_t>* out) const;
    void RecoverInterruptedBackups();
    void RefreshSlotIndicesLocked();
    void NotifyChanged();

    mutable std::mutex mutex_;
    std::string storage_dir_;
    bool mounted_ = false;
    std::vector<std::shared_ptr<Note4DesktopPlugin>> slots_;
    // Keeps plugins currently registered in PageManager/SyncManager alive until
    // the main thread runs BindToManagers(), preventing cross-thread UAF.
    std::vector<std::shared_ptr<Note4DesktopPlugin>> bound_slots_;
    Note4PluginHostContext last_ctx_ = {};
    std::function<void()> on_changed_;
};

#endif  // NOTE4_PLUGIN_MANAGER_H_
