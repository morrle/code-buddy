#ifndef NOTE4_PLUGIN_RUNTIME_H_
#define NOTE4_PLUGIN_RUNTIME_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "cJSON.h"
#include "esp_err.h"
#include "note4_config.h"
#include "note4_data_types.h"
#include "note4_page.h"
#include "note4_plugin_format.h"
#include "note4_sync_manager.h"

struct Note4PluginHostContext {
    std::tm local_tm = {};
    bool time_valid = false;
    Note4Config config = {};
    ZectrixPowerSnapshot power = {};
};

struct Note4PluginPushedItem {
    std::map<std::string, std::string> fields;
    uint32_t elapsed_sec = 0;
    bool has_elapsed = false;
    bool ticking = false;
};

// Dynamic single-file desktop plugin loaded from a .n4p package.
// Implements both Note4Page (UI rendering) and Note4SyncProvider (network sync)
// with zero hard coupling to firmware/main.
class Note4DesktopPlugin : public Note4Page, public Note4SyncProvider {
public:
    Note4DesktopPlugin() = default;
    ~Note4DesktopPlugin() override;

    Note4DesktopPlugin(const Note4DesktopPlugin&) = delete;
    Note4DesktopPlugin& operator=(const Note4DesktopPlugin&) = delete;

    // Parse, verify CRC32/API/JSON/assets, load defaults & caches, and dry-run
    // render onto a scratch canvas. Returns ESP_OK only if 100% valid.
    esp_err_t LoadFromPackage(const uint8_t* pkg_data, size_t pkg_len,
                              std::string* out_error = nullptr);

    void SetHostContext(const Note4PluginHostContext& ctx);
    void SetSlotIndex(size_t slot_index) {
        slot_index_.store(slot_index, std::memory_order_release);
    }
    size_t SlotIndex() const {
        return slot_index_.load(std::memory_order_acquire);
    }

    const char* version() const { return version_.c_str(); }
    const char* author() const { return author_.c_str(); }
    uint32_t crc32() const { return package_crc32_; }
    size_t package_size() const { return package_size_; }

    // Note4Page interface
    const char* id() const override { return id_.c_str(); }
    const char* status_label() const override { return name_.c_str(); }
    void Render(Note4Canvas& canvas, const Note4Rect& rect) override;
    bool OnUpDownClick(int delta) override;
    bool OnOkDoubleClick() override;
    bool NeedsPeriodicPartialRefresh(int64_t now_us,
                                     int64_t* out_interval_us) const override;

    // Monotonic counter incremented whenever user clears completed tasks on device.
    uint32_t ClearDoneGeneration() const;

    // Live CLI data push (variables + paginated item list + local timer baseline).
    void ApplyPushedData(const std::map<std::string, std::string>& vars,
                         bool replace_vars,
                         const std::vector<Note4PluginPushedItem>& items,
                         bool has_items,
                         size_t page_size,
                         uint32_t ttl_sec,
                         bool reset_page);

    // Note4SyncProvider interface
    const char* display_name() const override { return name_.c_str(); }
    bool ShouldSync(const Note4Config& config) const override;
    bool HasWeatherData() const override {
        return HasDataSourceType("open_meteo_weather");
    }
    esp_err_t Sync(const Note4Config& config, int timeout_ms) override;

    // Restore cached data (weather/quote/generic) from NVS after loading.
    void RestoreCachedData();

    // Introspection helpers for targeted CLI refresh (e.g. target="weather").
    bool HasDataSourceType(const char* type) const;
    Note4WeatherSnapshot LastWeather() const;

private:
    struct BundledAsset {
        std::string name;
        uint16_t width = 0;
        uint16_t height = 0;
        std::vector<uint8_t> bitmap;
    };

    struct HttpJsonExtract {
        std::string var_key;
        std::string json_path;
    };

    struct DataSourceDef {
        std::string type;  // "open_meteo_weather", "online_quote", "http_json"
        std::string name;
        std::string url;
        std::vector<HttpJsonExtract> extracts;
    };

    void Reset();
    void ApplyWeatherSnapshotLocked(const Note4WeatherSnapshot& w);
    void ApplyQuoteSnapshotLocked(const Note4QuoteSnapshot& q);
    bool PruneCompletedItemsLocked(bool record_dismissed);
    void RebuildAgentSummaryVarsLocked();
    void BuildLiveVarsLocked(std::map<std::string, std::string>* out_vars) const;
    std::string ExpandTemplate(std::string_view tmpl,
                               const std::map<std::string, std::string>& vars) const;
    const Note4BitmapFont& ResolveFont(const char* font_name) const;
    void ExecuteLayoutArray(Note4Canvas& canvas, const Note4Rect& rect,
                            const cJSON* array,
                            const std::map<std::string, std::string>& vars,
                            int depth) const;
    void ExecuteDrawOp(Note4Canvas& canvas, const Note4Rect& rect,
                       const cJSON* node,
                       const std::map<std::string, std::string>& vars,
                       int depth) const;
    const BundledAsset* FindAsset(const char* name) const;
    esp_err_t SyncGenericHttpJson(const DataSourceDef& ds,
                                  const Note4Config& config, int timeout_ms);

    mutable std::mutex mutex_;
    std::string id_;
    std::string name_;
    std::string version_;
    std::string author_;
    uint32_t package_crc32_ = 0;
    size_t package_size_ = 0;
    std::atomic<size_t> slot_index_{0};

    cJSON* manifest_root_ = nullptr;
    const cJSON* layout_array_ = nullptr;  // Owned by manifest_root_
    std::vector<DataSourceDef> data_sources_;
    std::vector<BundledAsset> assets_;
    std::map<std::string, std::string> vars_;
    std::map<std::string, std::string> pushed_vars_;
    std::vector<Note4PluginPushedItem> pushed_items_;
    std::set<std::string> dismissed_done_ids_;
    uint32_t clear_done_gen_ = 0;
    size_t page_size_ = 4;
    size_t current_page_ = 0;
    int64_t pushed_at_us_ = 0;
    uint32_t push_ttl_sec_ = 90;
    mutable bool expired_rendered_ = false;
    Note4WeatherSnapshot last_weather_ = {};
    Note4QuoteSnapshot last_quote_ = {};
    int64_t last_quote_sync_us_ = 0;
    Note4PluginHostContext host_ctx_ = {};
};

#endif  // NOTE4_PLUGIN_RUNTIME_H_
