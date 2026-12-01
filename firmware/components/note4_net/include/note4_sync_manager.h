#ifndef NOTE4_SYNC_MANAGER_H_
#define NOTE4_SYNC_MANAGER_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "esp_err.h"
#include "note4_config.h"
#include "note4_status_bar.h"

class Note4WifiManager;

enum class Note4SyncStatus : uint8_t {
    kOk = 0,
    kUnconfigured,  // Wi-Fi SSID is empty
    kOfflineMode,   // Wi-Fi mode is set to offline
    kDisconnected,  // Wi-Fi AP unreachable / link disconnected
    kNetworkError,  // Poor network: failed after 3 retries (5s + 10s + 15s)
};

// Extensible interface for any network-backed data module (time, weather,
// daily quote, and future Desktop 2 / Desktop 3 widgets).
class Note4SyncProvider {
public:
    virtual ~Note4SyncProvider() = default;

    // Stable internal ID (e.g. "time", "weather", "daily_quote").
    virtual const char* id() const = 0;

    // Short Chinese display name shown in sync progress UI.
    virtual const char* display_name() const = 0;

    // Optional gate (e.g. skip syncing if the owning page is hidden).
    virtual bool ShouldSync(const Note4Config& config) const {
        (void)config;
        return true;
    }

    // Whether this provider fetches weather data (used by CLI `refresh --target weather`).
    virtual bool HasWeatherData() const { return false; }

    // Perform one network sync attempt within timeout_ms.
    virtual esp_err_t Sync(const Note4Config& config, int timeout_ms) = 0;
};

struct Note4SyncReport {
    Note4SyncStatus status = Note4SyncStatus::kOk;
    bool wifi_connected = false;
    size_t providers_total = 0;
    size_t providers_succeeded = 0;
    std::vector<std::string> synced_provider_ids;
    WifiIconState final_wifi_icon = WifiIconState::kOff;
    char summary[80] = {};
};

using Note4SyncProgressCb =
    std::function<void(const char* message, WifiIconState wifi_icon)>;
using Note4SyncProviderFilter =
    std::function<bool(const Note4SyncProvider& provider)>;

class Note4SyncManager {
public:
    // Progressive 3-attempt retry timeouts: 5s -> 10s -> 15s (30s total).
    static constexpr int kRetryTimeoutsMs[3] = {5000, 10000, 15000};
    static constexpr size_t kMaxAttempts = 3;

    explicit Note4SyncManager(Note4WifiManager* wifi);

    void ClearProviders() { providers_.clear(); }
    void RegisterProvider(Note4SyncProvider* provider);
    size_t ProviderCount() const { return providers_.size(); }

    // Run full or filtered network sync with unified 3-attempt (5s/10s/15s) retry policy.
    // manual_trigger=true: invoked from Settings "立即同步", OK button, or CLI refresh.
    // manual_trigger=false: background periodic sync.
    // keep_wifi_connected=true: do not drop Wi-Fi after sync (e.g. while CLI HTTP is active).
    Note4SyncReport SyncAll(const Note4Config& config,
                            bool manual_trigger = false,
                            Note4SyncProgressCb on_progress = nullptr,
                            Note4SyncProviderFilter provider_filter = nullptr,
                            bool keep_wifi_connected = false);

private:
    Note4WifiManager* wifi_ = nullptr;
    std::vector<Note4SyncProvider*> providers_;
};

#endif  // NOTE4_SYNC_MANAGER_H_
