#include "note4_cli_rpc.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_memory_utils.h"
#include "esp_ota_ops.h"
#include "esp_spiffs.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "mbedtls/sha256.h"
#include "note4_ed25519.h"
#include "note4_plugin_format.h"
#include "note4_version.h"
#include "note4_weather_client.h"
#include "sdkconfig.h"

namespace {

constexpr char kTag[] = "note4_cli_rpc";
constexpr char kProtocolVersion[] = "1.0";

std::string FormatMac(esp_mac_type_t type) {
    uint8_t mac[6] = {};
    if (esp_read_mac(mac, type) != ESP_OK) {
        return "00:00:00:00:00:00";
    }
    char buf[20] = {};
    std::snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                  mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return buf;
}

const char* ChipModelName(esp_chip_model_t model) {
    switch (model) {
        case CHIP_ESP32:
            return "ESP32";
        case CHIP_ESP32S2:
            return "ESP32-S2";
        case CHIP_ESP32S3:
            return "ESP32-S3";
        case CHIP_ESP32C3:
            return "ESP32-C3";
        case CHIP_ESP32C2:
            return "ESP32-C2";
        case CHIP_ESP32C6:
            return "ESP32-C6";
        case CHIP_ESP32H2:
            return "ESP32-H2";
        default:
            return "ESP32-S3";
    }
}

const char* WifiModeToStr(Note4WifiMode mode) {
    switch (mode) {
        case Note4WifiMode::kOnDemand:
            return "on_demand";
        case Note4WifiMode::kAlwaysOn:
            return "always_on";
        case Note4WifiMode::kOffline:
            return "offline";
    }
    return "on_demand";
}

bool ParseWifiMode(const char* s, Note4WifiMode* out) {
    if (s == nullptr || out == nullptr) return false;
    if (std::strcmp(s, "on_demand") == 0 || std::strcmp(s, "on-demand") == 0) {
        *out = Note4WifiMode::kOnDemand;
        return true;
    }
    if (std::strcmp(s, "always_on") == 0 || std::strcmp(s, "always-on") == 0) {
        *out = Note4WifiMode::kAlwaysOn;
        return true;
    }
    if (std::strcmp(s, "offline") == 0) {
        *out = Note4WifiMode::kOffline;
        return true;
    }
    return false;
}

std::string JsonString(const cJSON* obj, const char* key,
                       const char* fallback = "") {
    if (obj == nullptr || !cJSON_IsObject(obj)) return fallback;
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(item) && item->valuestring != nullptr) {
        return item->valuestring;
    }
    return fallback;
}

bool JsonBool(const cJSON* obj, const char* key, bool fallback = false) {
    if (obj == nullptr || !cJSON_IsObject(obj)) return fallback;
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsBool(item)) {
        return cJSON_IsTrue(item);
    }
    return fallback;
}

bool JsonHasNonNull(const cJSON* obj, const char* key) {
    if (obj == nullptr || !cJSON_IsObject(obj)) return false;
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return item != nullptr && !cJSON_IsNull(item);
}

uint64_t JsonU64(const cJSON* obj, const char* key, uint64_t fallback = 0) {
    if (obj == nullptr || !cJSON_IsObject(obj)) return fallback;
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsNumber(item) && std::isfinite(item->valuedouble) &&
        item->valuedouble >= 0.0 && item->valuedouble <= 1e18) {
        return static_cast<uint64_t>(item->valuedouble);
    }
    return fallback;
}

double JsonDouble(const cJSON* obj, const char* key, double fallback = 0.0) {
    if (obj == nullptr || !cJSON_IsObject(obj)) return fallback;
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsNumber(item)) {
        return item->valuedouble;
    }
    return fallback;
}

std::string SerializeAndFree(cJSON* obj) {
    if (obj == nullptr) {
        return "{}";
    }
    char* raw = cJSON_PrintUnformatted(obj);
    std::string out = (raw != nullptr) ? raw : "{}";
    if (raw != nullptr) {
        cJSON_free(raw);
    }
    cJSON_Delete(obj);
    return out;
}

std::string Base64Encode(const uint8_t* data, size_t len) {
    if (len == 0 || data == nullptr) {
        return {};
    }
    size_t out_cap = ((len + 2) / 3) * 4 + 4;
    std::string out(out_cap, '\0');
    size_t olen = 0;
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(out.data()),
                              out.size(), &olen, data, len) != 0) {
        return {};
    }
    out.resize(olen);
    return out;
}

bool Base64Decode(const std::string& b64, std::vector<uint8_t>* out) {
    if (out == nullptr) return false;
    out->clear();
    if (b64.empty()) return true;
    size_t max_len = (b64.size() * 3) / 4 + 4;
    out->resize(max_len);
    size_t olen = 0;
    const int rc = mbedtls_base64_decode(
        out->data(), out->size(), &olen,
        reinterpret_cast<const unsigned char*>(b64.data()), b64.size());
    if (rc != 0) {
        out->clear();
        return false;
    }
    out->resize(olen);
    return true;
}

void DeferredWifiDisconnectTask(void* arg) {
    auto* wifi = static_cast<Note4WifiManager*>(arg);
    vTaskDelay(pdMS_TO_TICKS(150));
    if (wifi != nullptr) {
        wifi->Disconnect();
    }
    vTaskDelete(nullptr);
}

}  // namespace

Note4CliRpc::Note4CliRpc(Note4CliHostCallbacks host) : host_(std::move(host)) {}

Note4CliRpc::~Note4CliRpc() {
    std::lock_guard<std::mutex> call_lock(exec_call_mutex_);
    {
        std::lock_guard<std::mutex> state_lock(exec_state_mutex_);
        if (exec_task_ != nullptr) {
            exec_stop_ = true;
            if (exec_req_sem_ != nullptr) {
                xSemaphoreGive(exec_req_sem_);
            }
        }
    }
    for (int i = 0; i < 100 && exec_running_.load(std::memory_order_acquire);
         ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (exec_req_sem_ != nullptr) {
        vSemaphoreDelete(exec_req_sem_);
        exec_req_sem_ = nullptr;
    }
    if (exec_done_sem_ != nullptr) {
        vSemaphoreDelete(exec_done_sem_);
        exec_done_sem_ = nullptr;
    }
}

void Note4CliRpc::ExecTaskEntry(void* arg) {
    const auto* self = static_cast<const Note4CliRpc*>(arg);
    constexpr TickType_t kIdleTimeoutTicks = pdMS_TO_TICKS(10000);
    while (true) {
        (void)xSemaphoreTake(self->exec_req_sem_, kIdleTimeoutTicks);
        void (*fn)(void*) = nullptr;
        void* ctx = nullptr;
        {
            std::lock_guard<std::mutex> lock(self->exec_state_mutex_);
            if (self->exec_stop_ || !self->exec_has_work_) {
                // Idle timeout or shutdown: exit and release 7KB internal SRAM.
                self->exec_task_ = nullptr;
                self->exec_running_.store(false, std::memory_order_release);
                break;
            }
            fn = self->exec_fn_;
            ctx = self->exec_ctx_;
            self->exec_fn_ = nullptr;
            self->exec_ctx_ = nullptr;
            self->exec_has_work_ = false;
        }
        if (fn != nullptr) {
            fn(ctx);
        }
        xSemaphoreGive(self->exec_done_sem_);
    }
    vTaskDelete(nullptr);
}

void Note4CliRpc::RunOnInternalStackRaw(void (*fn)(void*), void* ctx) const {
    // Fast path: already running on an internal DRAM stack (flash-safe).
    int stack_probe = 0;
    if (esp_ptr_in_dram(&stack_probe)) {
        fn(ctx);
        return;
    }

    std::lock_guard<std::mutex> call_lock(exec_call_mutex_);
    bool spawned_ok = true;
    {
        std::lock_guard<std::mutex> state_lock(exec_state_mutex_);
        if (exec_req_sem_ == nullptr) {
            exec_req_sem_ = xSemaphoreCreateBinary();
        }
        if (exec_done_sem_ == nullptr) {
            exec_done_sem_ = xSemaphoreCreateBinary();
        }
        if (exec_req_sem_ == nullptr || exec_done_sem_ == nullptr) {
            spawned_ok = false;
        } else {
            exec_fn_ = fn;
            exec_ctx_ = ctx;
            exec_has_work_ = true;
            if (exec_task_ == nullptr) {
                exec_stop_ = false;
                exec_running_.store(true, std::memory_order_release);
                // On-demand internal-SRAM worker for flash/NVS/SPIFFS/TLS RPCs.
                // Auto-exits after 10s idle so steady-state internal SRAM cost is 0.
                if (xTaskCreate(ExecTaskEntry, "note4_rpc", 11264,
                                const_cast<Note4CliRpc*>(this), 4,
                                &exec_task_) != pdPASS) {
                    exec_task_ = nullptr;
                    exec_running_.store(false, std::memory_order_release);
                    exec_fn_ = nullptr;
                    exec_ctx_ = nullptr;
                    exec_has_work_ = false;
                    spawned_ok = false;
                }
            }
            if (spawned_ok) {
                xSemaphoreGive(exec_req_sem_);
            }
        }
    }
    if (!spawned_ok) {
        ESP_LOGE(kTag, "failed to create internal-SRAM RPC worker");
        fn(ctx);
        return;
    }
    xSemaphoreTake(exec_done_sem_, portMAX_DELAY);
}

std::string Note4CliRpc::HandleRpcEnvelope(const std::string& req_json,
                                           Note4CliTransportKind transport) {
    cJSON* root = cJSON_Parse(req_json.c_str());
    if (root == nullptr || !cJSON_IsObject(root)) {
        if (root != nullptr) cJSON_Delete(root);
        cJSON* resp = cJSON_CreateObject();
        cJSON_AddNumberToObject(resp, "id", 0);
        cJSON_AddBoolToObject(resp, "ok", false);
        cJSON* err = cJSON_AddObjectToObject(resp, "error");
        cJSON_AddStringToObject(err, "code", "INVALID_JSON");
        cJSON_AddStringToObject(err, "message", "malformed JSON-RPC request");
        return SerializeAndFree(resp);
    }

    const uint64_t id = JsonU64(root, "id", 0);
    const std::string method = JsonString(root, "method", "");
    const cJSON* params = cJSON_GetObjectItemCaseSensitive(root, "params");

    cJSON* result_obj = nullptr;
    std::string err_code;
    std::string err_msg;
    const bool ok = DispatchMethod(method, params, transport, &result_obj,
                                   &err_code, &err_msg);
    cJSON_Delete(root);

    cJSON* resp = cJSON_CreateObject();
    cJSON_AddNumberToObject(resp, "id", static_cast<double>(id));
    cJSON_AddBoolToObject(resp, "ok", ok);
    if (ok) {
        cJSON_AddItemToObject(resp, "result",
                              result_obj != nullptr ? result_obj
                                                    : cJSON_CreateObject());
    } else {
        if (result_obj != nullptr) {
            cJSON_Delete(result_obj);
        }
        cJSON* err = cJSON_AddObjectToObject(resp, "error");
        cJSON_AddStringToObject(
            err, "code", err_code.empty() ? "INTERNAL_ERROR" : err_code.c_str());
        cJSON_AddStringToObject(
            err, "message", err_msg.empty() ? "request failed" : err_msg.c_str());
    }
    return SerializeAndFree(resp);
}

bool Note4CliRpc::ValidateDesktopPlan(size_t slot_1based,
                                      const std::string& mode,
                                      std::string* out_err_code,
                                      std::string* out_err_msg) const {
    if (host_.plugin_manager == nullptr) {
        *out_err_code = "NOT_READY";
        *out_err_msg = "plugin manager unavailable";
        return false;
    }
    if (slot_1based == 0) {
        *out_err_code = "INVALID_SLOT_ZERO";
        *out_err_msg = "槽位 0 为系统负一屏永久保留，禁止覆盖";
        return false;
    }
    if (slot_1based > note4_plugin::kMaxDesktopSlots) {
        *out_err_code = "SLOT_OUT_OF_RANGE";
        *out_err_msg = "桌面槽位超出上限 (1..8)";
        return false;
    }

    const size_t existing = host_.plugin_manager->Count();
    if (slot_1based > existing + 1) {
        *out_err_code = "SLOT_SKIP_FORBIDDEN";
        char buf[128] = {};
        std::snprintf(buf, sizeof(buf),
                      "禁止跳号安装桌面 #%u（当前仅有 %u 个桌面，仅可替换 1..%u 或顺序新增 #%u）",
                      static_cast<unsigned>(slot_1based),
                      static_cast<unsigned>(existing),
                      static_cast<unsigned>(existing),
                      static_cast<unsigned>(existing + 1));
        *out_err_msg = buf;
        return false;
    }

    if (mode == "replace") {
        if (slot_1based > existing) {
            *out_err_code = "SLOT_OUT_OF_RANGE";
            *out_err_msg = "替换模式指定的桌面槽位不存在";
            return false;
        }
    } else if (mode == "append") {
        if (existing >= note4_plugin::kMaxDesktopSlots) {
            *out_err_code = "SLOTS_FULL";
            *out_err_msg = "桌面槽位已满 (8/8)";
            return false;
        }
        if (slot_1based != existing + 1) {
            *out_err_code = "SLOT_SKIP_FORBIDDEN";
            *out_err_msg = "顺序新增模式必须指向下一个连续桌面槽位";
            return false;
        }
    } else {
        *out_err_code = "INVALID_ARG";
        *out_err_msg = "mode 必须为 replace 或 append";
        return false;
    }

    return true;
}

bool Note4CliRpc::ImportDesktopBinary(size_t slot_1based,
                                      const std::string& mode,
                                      const uint8_t* data,
                                      size_t len,
                                      bool has_crc32,
                                      uint32_t expected_crc32,
                                      cJSON** out_result,
                                      std::string* out_err_code,
                                      std::string* out_err_msg) {
    bool ok = false;
    RunOnInternalStack([&]() {
        ok = ImportDesktopBinaryImpl(slot_1based, mode, data, len, has_crc32,
                                     expected_crc32, out_result, out_err_code,
                                     out_err_msg);
    });
    return ok;
}

bool Note4CliRpc::ImportDesktopBinaryImpl(size_t slot_1based,
                                          const std::string& mode,
                                          const uint8_t* data,
                                          size_t len,
                                          bool has_crc32,
                                          uint32_t expected_crc32,
                                          cJSON** out_result,
                                          std::string* out_err_code,
                                          std::string* out_err_msg) {
    if (!ValidateDesktopPlan(slot_1based, mode, out_err_code, out_err_msg)) {
        return false;
    }
    if (data == nullptr || len == 0 || len > note4_plugin::kMaxPackageBytes) {
        *out_err_code = "INVALID_SIZE";
        *out_err_msg = "插件包大小无效或超过 64KB 限制";
        return false;
    }
    if (has_crc32) {
        const uint32_t actual = note4_plugin::ComputeCrc32(data, len);
        if (actual != expected_crc32) {
            *out_err_code = "CRC_MISMATCH";
            *out_err_msg = "传输包整包 CRC32 校验失败";
            return false;
        }
    }

    const bool is_replace = (mode == "replace");
    std::string plugin_err;
    size_t final_slot_0based = slot_1based - 1;
    esp_err_t err = ESP_OK;

    if (is_replace) {
        err = host_.plugin_manager->ReplacePlugin(final_slot_0based, data, len,
                                                  &plugin_err);
    } else {
        err = host_.plugin_manager->AddPlugin(data, len, &final_slot_0based,
                                              &plugin_err);
    }

    if (err != ESP_OK) {
        *out_err_code = "PLUGIN_INSTALL_FAILED";
        *out_err_msg = plugin_err.empty() ? esp_err_to_name(err) : plugin_err;
        return false;
    }

    const auto plugin = host_.plugin_manager->At(final_slot_0based);
    cJSON* res = cJSON_CreateObject();
    cJSON_AddNumberToObject(res, "slot",
                            static_cast<double>(final_slot_0based + 1));
    cJSON_AddBoolToObject(res, "replaced", is_replace);
    if (plugin != nullptr) {
        cJSON_AddStringToObject(res, "id", plugin->id());
        cJSON_AddStringToObject(res, "name", plugin->status_label());
        cJSON_AddStringToObject(res, "version", plugin->version());
        cJSON_AddNumberToObject(res, "crc32",
                                static_cast<double>(plugin->crc32()));
        cJSON_AddNumberToObject(res, "package_size",
                                static_cast<double>(plugin->package_size()));
    } else {
        cJSON_AddStringToObject(res, "id", "");
        cJSON_AddStringToObject(res, "name", "");
        cJSON_AddStringToObject(res, "version", "");
        cJSON_AddNumberToObject(res, "crc32", 0);
        cJSON_AddNumberToObject(res, "package_size", static_cast<double>(len));
    }
    *out_result = res;
    return true;
}

bool Note4CliRpc::ResolveBackupTarget(const std::string& scope,
                                      Note4CliBackupTarget* out_target,
                                      std::string* out_err_code,
                                      std::string* out_err_msg) const {
    bool ok = false;
    RunOnInternalStack([&]() {
        ok = ResolveBackupTargetImpl(scope, out_target, out_err_code,
                                     out_err_msg);
    });
    return ok;
}

bool Note4CliRpc::ResolveBackupTargetImpl(const std::string& scope,
                                          Note4CliBackupTarget* out_target,
                                          std::string* out_err_code,
                                          std::string* out_err_msg) const {
    if (out_target == nullptr) {
        *out_err_code = "INVALID_ARG";
        *out_err_msg = "null target";
        return false;
    }
    *out_target = {};
    out_target->scope = scope;

    if (scope == "full") {
        uint32_t flash_bytes = 0;
        if (esp_flash_get_size(nullptr, &flash_bytes) != ESP_OK ||
            flash_bytes == 0) {
            flash_bytes = 16U * 1024U * 1024U;
        }
        out_target->is_full_flash = true;
        out_target->total_bytes = flash_bytes;
        return true;
    }

    const esp_partition_t* part = nullptr;
    if (scope == "running") {
        part = esp_ota_get_running_partition();
    } else if (scope == "ota0") {
        part = esp_partition_find_first(ESP_PARTITION_TYPE_APP,
                                        ESP_PARTITION_SUBTYPE_APP_OTA_0,
                                        nullptr);
    } else if (scope == "ota1") {
        part = esp_partition_find_first(ESP_PARTITION_TYPE_APP,
                                        ESP_PARTITION_SUBTYPE_APP_OTA_1,
                                        nullptr);
    } else if (scope == "assets") {
        part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                        ESP_PARTITION_SUBTYPE_DATA_SPIFFS,
                                        "assets");
    } else if (scope == "nvs") {
        part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                        ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    } else {
        *out_err_code = "INVALID_SCOPE";
        *out_err_msg = "unsupported backup scope (expected running|assets|ota0|ota1|nvs|full)";
        return false;
    }

    if (part == nullptr) {
        *out_err_code = "PARTITION_NOT_FOUND";
        *out_err_msg = "requested flash partition not found";
        return false;
    }

    out_target->partition = part;
    out_target->total_bytes = part->size;
    return true;
}

esp_err_t Note4CliRpc::ReadBackupSlice(const Note4CliBackupTarget& target,
                                       uint64_t offset,
                                       size_t len,
                                       uint8_t* dst) const {
    esp_err_t err = ESP_FAIL;
    RunOnInternalStack([&]() {
        err = ReadBackupSliceImpl(target, offset, len, dst);
    });
    return err;
}

esp_err_t Note4CliRpc::ReadBackupSliceImpl(const Note4CliBackupTarget& target,
                                           uint64_t offset,
                                           size_t len,
                                           uint8_t* dst) const {
    if (dst == nullptr || len == 0 || offset >= target.total_bytes ||
        len > target.total_bytes - offset) {
        return ESP_ERR_INVALID_ARG;
    }
    if (target.is_full_flash) {
        return esp_flash_read(nullptr, dst, static_cast<uint32_t>(offset), len);
    }
    if (target.partition == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_partition_read(target.partition, static_cast<size_t>(offset),
                              dst, len);
}

esp_err_t Note4CliRpc::ComputeBackupSha256(const Note4CliBackupTarget& target,
                                           std::string* out_hex) const {
    esp_err_t err = ESP_FAIL;
    RunOnInternalStack([&]() {
        err = ComputeBackupSha256Impl(target, out_hex);
    });
    return err;
}

esp_err_t Note4CliRpc::ComputeBackupSha256Impl(const Note4CliBackupTarget& target,
                                               std::string* out_hex) const {
    if (out_hex == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    if (mbedtls_sha256_starts(&ctx, 0) != 0) {
        mbedtls_sha256_free(&ctx);
        return ESP_FAIL;
    }

    std::vector<uint8_t> buf(4096);
    uint64_t offset = 0;
    size_t iter = 0;
    while (offset < target.total_bytes) {
        const size_t chunk = static_cast<size_t>(
            std::min<uint64_t>(buf.size(), target.total_bytes - offset));
        const esp_err_t err = ReadBackupSlice(target, offset, chunk, buf.data());
        if (err != ESP_OK) {
            mbedtls_sha256_free(&ctx);
            return err;
        }
        mbedtls_sha256_update(&ctx, buf.data(), chunk);
        offset += chunk;
        // Yield periodically so watchdog stays happy on 5MB/16MB reads.
        if ((++iter & 0x1F) == 0) {
            vTaskDelay(1);
        }
    }

    uint8_t digest[32] = {};
    mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);

    char hex[65] = {};
    for (int i = 0; i < 32; ++i) {
        std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    *out_hex = hex;
    return ESP_OK;
}

cJSON* Note4CliRpc::BuildDesktopSlotsArrayJson() const {
    cJSON* arr = cJSON_CreateArray();
    if (host_.plugin_manager == nullptr) {
        return arr;
    }
    const auto slots = host_.plugin_manager->ListSlots();
    for (const auto& s : slots) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "slot",
                                static_cast<double>(s.slot_index + 1));
        cJSON_AddStringToObject(item, "id", s.id.c_str());
        cJSON_AddStringToObject(item, "name", s.name.c_str());
        cJSON_AddStringToObject(item, "version", s.version.c_str());
        cJSON_AddNumberToObject(item, "crc32", static_cast<double>(s.crc32));
        cJSON_AddNumberToObject(item, "package_size",
                                static_cast<double>(s.package_size));
        cJSON_AddItemToArray(arr, item);
    }
    return arr;
}

cJSON* Note4CliRpc::BuildDeviceInfoJson() const {
    Note4CliHardwareSnapshot snap;
    if (host_.get_hardware_snapshot) {
        snap = host_.get_hardware_snapshot();
    }

    cJSON* root = cJSON_CreateObject();

    // 1. firmware
    cJSON* fw = cJSON_AddObjectToObject(root, "firmware");
    cJSON_AddStringToObject(
        fw, "app_name",
        snap.app_name.empty() ? "Zectrix NOTE4 Dashboard" : snap.app_name.c_str());
    cJSON_AddStringToObject(
        fw, "version",
        snap.firmware_version.empty() ? kNote4FirmwareVersion : snap.firmware_version.c_str());
    cJSON_AddStringToObject(
        fw, "idf_version",
        snap.idf_version.empty() ? esp_get_idf_version() : snap.idf_version.c_str());
    cJSON_AddStringToObject(fw, "build_time", snap.build_time.c_str());
    cJSON_AddStringToObject(fw, "protocol_version", kProtocolVersion);
    const esp_partition_t* running = esp_ota_get_running_partition();
    cJSON_AddStringToObject(fw, "running_partition",
                            running != nullptr ? running->label : "unknown");
    const uint64_t uptime_secs =
        static_cast<uint64_t>(std::max<int64_t>(0, esp_timer_get_time() / 1000000LL));
    cJSON_AddNumberToObject(fw, "uptime_secs", static_cast<double>(uptime_secs));

    // 2. hardware
    esp_chip_info_t chip = {};
    esp_chip_info(&chip);
    char rev_buf[16] = {};
    std::snprintf(rev_buf, sizeof(rev_buf), "v%d.%d", chip.revision / 100,
                  chip.revision % 100);

    uint32_t flash_bytes = 0;
    esp_flash_get_size(nullptr, &flash_bytes);
    const uint32_t flash_mb = flash_bytes / (1024U * 1024U);
    const size_t psram_total_bytes = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    const uint32_t psram_mb = static_cast<uint32_t>(
        (psram_total_bytes + 512U * 1024U) / (1024U * 1024U));

    cJSON* hw = cJSON_AddObjectToObject(root, "hardware");
    cJSON_AddStringToObject(hw, "board", "Zectrix NOTE4");
    cJSON_AddStringToObject(hw, "chip_model", ChipModelName(chip.model));
    cJSON_AddStringToObject(hw, "chip_revision", rev_buf);
    cJSON_AddNumberToObject(hw, "cpu_cores", chip.cores);
    cJSON_AddNumberToObject(hw, "cpu_freq_mhz", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    cJSON_AddStringToObject(hw, "mac_wifi_sta",
                            FormatMac(ESP_MAC_WIFI_STA).c_str());
    cJSON_AddStringToObject(hw, "mac_wifi_ap",
                            FormatMac(ESP_MAC_WIFI_SOFTAP).c_str());
    cJSON_AddStringToObject(hw, "mac_ble", FormatMac(ESP_MAC_BT).c_str());
    cJSON_AddStringToObject(hw, "mac_base", FormatMac(ESP_MAC_BASE).c_str());
    cJSON_AddNumberToObject(hw, "flash_mb", flash_mb);
    cJSON_AddStringToObject(hw, "flash_mode", "DIO 80MHz");
    cJSON_AddNumberToObject(hw, "psram_mb", psram_mb);
    cJSON_AddStringToObject(hw, "psram_mode",
                            psram_mb > 0 ? "Octal 80MHz" : "None");
    cJSON_AddStringToObject(hw, "display", "4.2\" E-Paper 400x300 (SSD2683)");
    cJSON_AddBoolToObject(hw, "rtc_ok", snap.rtc_ok);
    if (snap.rtc_time_valid && !snap.rtc_time.empty()) {
        cJSON_AddStringToObject(hw, "rtc_time", snap.rtc_time.c_str());
    } else {
        cJSON_AddNullToObject(hw, "rtc_time");
    }
    cJSON_AddStringToObject(hw, "audio_codec", "ES8311");
    cJSON_AddBoolToObject(hw, "nfc_ok", false);
    cJSON_AddStringToObject(hw, "usb_interface", "USB-Serial/JTAG");

    // 3. resources
    const size_t sram_min_free =
        heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    const size_t psram_used =
        (psram_total_bytes > psram_free) ? (psram_total_bytes - psram_free) : 0;
    const uint32_t psram_total_kb =
        static_cast<uint32_t>(psram_total_bytes / 1024U);
    const uint32_t psram_used_kb = static_cast<uint32_t>(psram_used / 1024U);
    const uint8_t psram_pct =
        psram_total_bytes > 0
            ? static_cast<uint8_t>(std::min<size_t>(
                  100, (psram_used * 100U) / psram_total_bytes))
            : 0;

    size_t spiffs_total_b = 0;
    size_t spiffs_used_b = 0;
    if (esp_spiffs_info("assets", &spiffs_total_b, &spiffs_used_b) != ESP_OK) {
        spiffs_total_b = 0;
        spiffs_used_b = 0;
    }
    const uint32_t spiffs_total_kb =
        static_cast<uint32_t>(spiffs_total_b / 1024U);
    const uint32_t spiffs_used_kb = static_cast<uint32_t>(spiffs_used_b / 1024U);
    const uint8_t spiffs_pct =
        spiffs_total_b > 0
            ? static_cast<uint8_t>(std::min<size_t>(
                  100, (spiffs_used_b * 100U) / spiffs_total_b))
            : 0;

    cJSON* res = cJSON_AddObjectToObject(root, "resources");
    cJSON_AddNumberToObject(res, "cpu_percent", snap.metrics.cpu_percent);
    cJSON_AddNumberToObject(res, "ram_used_kb", snap.metrics.ram_used_kb);
    cJSON_AddNumberToObject(res, "ram_total_kb", snap.metrics.ram_total_kb);
    cJSON_AddNumberToObject(res, "ram_min_free_kb",
                            static_cast<uint32_t>(sram_min_free / 1024U));
    cJSON_AddNumberToObject(res, "ram_percent", snap.metrics.ram_percent);
    cJSON_AddNumberToObject(res, "psram_used_kb", psram_used_kb);
    cJSON_AddNumberToObject(res, "psram_total_kb", psram_total_kb);
    cJSON_AddNumberToObject(res, "psram_percent", psram_pct);
    cJSON_AddNumberToObject(res, "disk_used_kb", snap.metrics.disk_used_kb);
    cJSON_AddNumberToObject(res, "disk_total_kb", snap.metrics.disk_total_kb);
    cJSON_AddNumberToObject(res, "disk_percent", snap.metrics.disk_percent);
    cJSON_AddNumberToObject(res, "spiffs_used_kb", spiffs_used_kb);
    cJSON_AddNumberToObject(res, "spiffs_total_kb", spiffs_total_kb);
    cJSON_AddNumberToObject(res, "spiffs_percent", spiffs_pct);

    cJSON* bat = cJSON_AddObjectToObject(res, "battery");
    cJSON_AddBoolToObject(bat, "valid", snap.metrics.battery_valid);
    cJSON_AddNumberToObject(bat, "percent", snap.metrics.battery_percent);
    cJSON_AddNumberToObject(bat, "voltage_mv", snap.metrics.battery_mv);
    cJSON_AddBoolToObject(bat, "charging", snap.metrics.battery_charging);
    cJSON_AddBoolToObject(bat, "full", snap.metrics.battery_full);
    cJSON_AddBoolToObject(bat, "usb_powered", snap.power.charge.power_present);

    // 4. network
    Note4WifiLiveInfo wifi_live;
    if (host_.wifi_manager != nullptr) {
        wifi_live = host_.wifi_manager->GetLiveInfo();
    }
    Note4CliBleStatus ble_st;
    if (ble_status_cb_) {
        ble_st = ble_status_cb_();
    }

    cJSON* net = cJSON_AddObjectToObject(root, "network");
    cJSON_AddBoolToObject(net, "wifi_connected", wifi_live.connected);
    if (wifi_live.connected && !wifi_live.ssid.empty()) {
        cJSON_AddStringToObject(net, "wifi_ssid", wifi_live.ssid.c_str());
    } else {
        cJSON_AddNullToObject(net, "wifi_ssid");
    }
    if (wifi_live.connected && !wifi_live.ip.empty()) {
        cJSON_AddStringToObject(net, "ip", wifi_live.ip.c_str());
    } else {
        cJSON_AddNullToObject(net, "ip");
    }
    if (wifi_live.connected) {
        cJSON_AddNumberToObject(net, "rssi", wifi_live.rssi);
        cJSON_AddNumberToObject(net, "channel", wifi_live.channel);
    } else {
        cJSON_AddNullToObject(net, "rssi");
        cJSON_AddNullToObject(net, "channel");
    }
    cJSON_AddBoolToObject(net, "ble_enabled", ble_st.enabled);
    if (ble_st.enabled && !ble_st.name.empty()) {
        cJSON_AddStringToObject(net, "ble_name", ble_st.name.c_str());
    } else {
        cJSON_AddNullToObject(net, "ble_name");
    }
    cJSON_AddBoolToObject(net, "ble_connected", ble_st.connected);
    cJSON_AddBoolToObject(
        net, "cli_connected",
        host_.text_stream != nullptr && host_.text_stream->IsCliConnected());

    // 5. desktops
    cJSON* desk = cJSON_AddObjectToObject(root, "desktops");
    cJSON_AddNumberToObject(desk, "max_slots",
                            static_cast<double>(note4_plugin::kMaxDesktopSlots));
    cJSON_AddNumberToObject(desk, "active_slot",
                            static_cast<double>(snap.active_desktop_slot));
    cJSON_AddItemToObject(desk, "slots", BuildDesktopSlotsArrayJson());

    return root;
}

cJSON* Note4CliRpc::BuildWifiStatusJson(const Note4Config& cfg,
                                        const char* message) const {
    Note4WifiLiveInfo live;
    if (host_.wifi_manager != nullptr) {
        live = host_.wifi_manager->GetLiveInfo();
    }
    cJSON* obj = cJSON_CreateObject();
    cJSON_AddBoolToObject(obj, "configured", cfg.wifi_ssid[0] != '\0');
    cJSON_AddStringToObject(obj, "ssid", cfg.wifi_ssid);
    cJSON_AddStringToObject(obj, "mode", WifiModeToStr(cfg.wifi_mode));
    cJSON_AddNumberToObject(obj, "refresh_interval_min",
                            cfg.refresh_interval_min);
    cJSON_AddBoolToObject(obj, "standby_network", cfg.standby_network);
    cJSON_AddBoolToObject(obj, "connected", live.connected);
    if (live.connected && !live.ip.empty()) {
        cJSON_AddStringToObject(obj, "ip", live.ip.c_str());
    } else {
        cJSON_AddNullToObject(obj, "ip");
    }
    if (live.connected) {
        cJSON_AddNumberToObject(obj, "rssi", live.rssi);
        cJSON_AddNumberToObject(obj, "channel", live.channel);
    } else {
        cJSON_AddNullToObject(obj, "rssi");
        cJSON_AddNullToObject(obj, "channel");
    }
    if (message != nullptr && message[0] != '\0') {
        cJSON_AddStringToObject(obj, "message", message);
    } else {
        cJSON_AddNullToObject(obj, "message");
    }
    return obj;
}

cJSON* Note4CliRpc::BuildLocationJson(const Note4Config& cfg) const {
    cJSON* obj = cJSON_CreateObject();
    const char* name = (cfg.location_name[0] != '\0')
                           ? cfg.location_name
                           : Note4Config::kDefaultLocationName;
    cJSON_AddStringToObject(obj, "name", name);
    cJSON_AddNumberToObject(obj, "latitude", cfg.latitude);
    cJSON_AddNumberToObject(obj, "longitude", cfg.longitude);
    return obj;
}

bool Note4CliRpc::HandleStreamPushJson(const std::string& json_payload,
                                       std::string* out_err_code,
                                       std::string* out_err_msg) {
    cJSON* obj = cJSON_Parse(json_payload.c_str());
    if (obj == nullptr || !cJSON_IsObject(obj)) {
        if (obj != nullptr) cJSON_Delete(obj);
        if (out_err_code) *out_err_code = "INVALID_JSON";
        if (out_err_msg) *out_err_msg = "invalid stream JSON payload";
        return false;
    }
    cJSON* res = nullptr;
    std::string code, msg;
    const bool ok = DispatchMethod("stream.push", obj,
                                   Note4CliTransportKind::kBle, &res, &code, &msg);
    cJSON_Delete(obj);
    if (res != nullptr) cJSON_Delete(res);
    if (!ok) {
        if (out_err_code) *out_err_code = code;
        if (out_err_msg) *out_err_msg = msg;
    }
    return ok;
}

bool Note4CliRpc::DispatchMethod(const std::string& method,
                                 const cJSON* params,
                                 Note4CliTransportKind transport,
                                 cJSON** out_result,
                                 std::string* out_err_code,
                                 std::string* out_err_msg) {
    // Pure in-RAM RPC methods never touch SPI flash/NVS/SPIFFS write paths
    // and can run directly on the caller's PSRAM stack with zero internal SRAM cost.
    const bool ram_only =
        (method == "session.set" || method == "system.info" ||
         method == "desktop.list" || method == "desktop.push_data" ||
         method == "desktop.upload.begin" || method == "desktop.upload.chunk" ||
         method == "stream.push" || method == "stream.clear" ||
         method == "logs.subscribe" || method == "power.reboot" ||
         method == "power.shutdown" || method == "wifi.config.get" ||
         method == "location.get" || method == "weather.config.get");
    if (ram_only) {
        return DispatchMethodImpl(method, params, transport, out_result,
                                  out_err_code, out_err_msg);
    }

    bool ok = false;
    RunOnInternalStack([&]() {
        ok = DispatchMethodImpl(method, params, transport, out_result,
                                out_err_code, out_err_msg);
    });
    return ok;
}

bool Note4CliRpc::DispatchMethodImpl(const std::string& method,
                                     const cJSON* params,
                                     Note4CliTransportKind transport,
                                     cJSON** out_result,
                                     std::string* out_err_code,
                                     std::string* out_err_msg) {
    *out_result = nullptr;
    out_err_code->clear();
    out_err_msg->clear();

    // ---- 1. session.set ----
    if (method == "session.set") {
        const bool connected = JsonBool(params, "connected", true);
        if (host_.text_stream != nullptr) {
            host_.text_stream->SetCliConnected(connected);
        }
        if (host_.on_cli_session_changed) {
            host_.on_cli_session_changed();
        }
        cJSON* res = cJSON_CreateObject();
        cJSON_AddBoolToObject(res, "ok", true);
        *out_result = res;
        return true;
    }

    // ---- 2. system.info ----
    if (method == "system.info") {
        *out_result = BuildDeviceInfoJson();
        return true;
    }

    // ---- 3. desktop.list ----
    if (method == "desktop.list") {
        cJSON* res = cJSON_CreateObject();
        cJSON_AddItemToObject(res, "slots", BuildDesktopSlotsArrayJson());
        *out_result = res;
        return true;
    }

    // ---- 4. desktop.upload.begin ----
    if (method == "desktop.upload.begin") {
        const size_t slot = static_cast<size_t>(JsonU64(params, "slot", 0));
        const std::string mode = JsonString(params, "mode", "append");
        const size_t size = static_cast<size_t>(JsonU64(params, "size", 0));
        const uint32_t crc32 =
            static_cast<uint32_t>(JsonU64(params, "crc32", 0));

        if (!ValidateDesktopPlan(slot, mode, out_err_code, out_err_msg)) {
            return false;
        }
        if (size == 0 || size > note4_plugin::kMaxPackageBytes) {
            *out_err_code = "INVALID_SIZE";
            *out_err_msg = "插件包大小无效或超过 64KB 上限";
            return false;
        }

        std::string tx_id;
        {
            std::lock_guard<std::mutex> lock(upload_mutex_);
            char id_buf[24] = {};
            std::snprintf(id_buf, sizeof(id_buf), "tx_%lu",
                          static_cast<unsigned long>(next_transfer_seq_++));
            tx_id = id_buf;
            upload_.active = true;
            upload_.updated_at_us = esp_timer_get_time();
            upload_.transfer_id = tx_id;
            upload_.slot_1based = slot;
            upload_.mode = mode;
            upload_.expected_size = size;
            upload_.expected_crc32 = crc32;
            upload_.received_bytes = 0;
            upload_.buffer.assign(size, 0);
        }

        const size_t chunk_size =
            (transport == Note4CliTransportKind::kBle) ? 512U : 1024U;
        cJSON* res = cJSON_CreateObject();
        cJSON_AddStringToObject(res, "transfer_id", tx_id.c_str());
        cJSON_AddNumberToObject(res, "chunk_size",
                                static_cast<double>(chunk_size));
        *out_result = res;
        return true;
    }

    // ---- 5. desktop.upload.chunk ----
    if (method == "desktop.upload.chunk") {
        const std::string tx_id = JsonString(params, "transfer_id", "");
        const size_t offset = static_cast<size_t>(JsonU64(params, "offset", 0));
        const std::string data_b64 = JsonString(params, "data_b64", "");

        std::vector<uint8_t> decoded;
        if (!Base64Decode(data_b64, &decoded)) {
            *out_err_code = "INVALID_BASE64";
            *out_err_msg = "分块 base64 解码失败";
            return false;
        }

        size_t total_received = 0;
        {
            std::lock_guard<std::mutex> lock(upload_mutex_);
            constexpr int64_t kUploadStaleTimeoutUs = 60LL * 1000000LL;
            const int64_t now_us = esp_timer_get_time();
            if (upload_.active &&
                (now_us - upload_.updated_at_us) > kUploadStaleTimeoutUs) {
                upload_.active = false;
                upload_.transfer_id.clear();
                std::vector<uint8_t>().swap(upload_.buffer);
            }
            if (!upload_.active || upload_.transfer_id != tx_id) {
                *out_err_code = "INVALID_TRANSFER";
                *out_err_msg = "无效或已过期的 transfer_id";
                return false;
            }
            if (offset > upload_.expected_size ||
                decoded.size() > upload_.expected_size - offset) {
                *out_err_code = "CHUNK_OUT_OF_BOUNDS";
                *out_err_msg = "分块偏移量超出声明包大小";
                return false;
            }
            if (!decoded.empty()) {
                std::memcpy(upload_.buffer.data() + offset, decoded.data(),
                            decoded.size());
            }
            upload_.updated_at_us = now_us;
            upload_.received_bytes =
                std::max(upload_.received_bytes, offset + decoded.size());
            total_received = upload_.received_bytes;
        }

        cJSON* res = cJSON_CreateObject();
        cJSON_AddNumberToObject(res, "received",
                                static_cast<double>(total_received));
        *out_result = res;
        return true;
    }

    // ---- 6. desktop.upload.commit ----
    if (method == "desktop.upload.commit") {
        const std::string tx_id = JsonString(params, "transfer_id", "");
        const size_t slot = static_cast<size_t>(JsonU64(params, "slot", 0));
        const std::string mode = JsonString(params, "mode", "");
        const bool has_crc = JsonHasNonNull(params, "crc32");
        const uint32_t req_crc =
            static_cast<uint32_t>(JsonU64(params, "crc32", 0));

        std::vector<uint8_t> pkg_data;
        size_t eff_slot = slot;
        std::string eff_mode = mode;
        uint32_t eff_crc = req_crc;
        {
            std::lock_guard<std::mutex> lock(upload_mutex_);
            if (!upload_.active || upload_.transfer_id != tx_id) {
                *out_err_code = "INVALID_TRANSFER";
                *out_err_msg = "无效或已过期的 transfer_id";
                return false;
            }
            if (upload_.received_bytes != upload_.expected_size) {
                *out_err_code = "INCOMPLETE_UPLOAD";
                *out_err_msg = "插件包尚未传输完整";
                return false;
            }
            if (eff_slot == 0) eff_slot = upload_.slot_1based;
            if (eff_mode.empty()) eff_mode = upload_.mode;
            if (!has_crc) eff_crc = upload_.expected_crc32;
            pkg_data = std::move(upload_.buffer);
            upload_.active = false;
            upload_.transfer_id.clear();
            upload_.received_bytes = 0;
            upload_.expected_size = 0;
        }

        return ImportDesktopBinary(eff_slot, eff_mode, pkg_data.data(),
                                   pkg_data.size(), true, eff_crc, out_result,
                                   out_err_code, out_err_msg);
    }

    // ---- 7. desktop.remove ----
    if (method == "desktop.remove") {
        if (host_.plugin_manager == nullptr) {
            *out_err_code = "NOT_READY";
            *out_err_msg = "plugin manager unavailable";
            return false;
        }
        const size_t slot = static_cast<size_t>(JsonU64(params, "slot", 0));
        if (slot == 0) {
            *out_err_code = "INVALID_SLOT_ZERO";
            *out_err_msg = "槽位 0 为负一屏，禁止删除";
            return false;
        }
        const size_t existing = host_.plugin_manager->Count();
        if (existing <= 1) {
            *out_err_code = "LAST_DESKTOP";
            *out_err_msg = "禁止删除最后一个有效桌面";
            return false;
        }
        if (slot > existing) {
            *out_err_code = "SLOT_OUT_OF_RANGE";
            *out_err_msg = "指定桌面槽位不存在";
            return false;
        }
        std::string err_str;
        const esp_err_t err =
            host_.plugin_manager->RemovePlugin(slot - 1, &err_str);
        if (err != ESP_OK) {
            *out_err_code = "REMOVE_FAILED";
            *out_err_msg = err_str.empty() ? esp_err_to_name(err) : err_str;
            return false;
        }
        cJSON* res = cJSON_CreateObject();
        cJSON_AddBoolToObject(res, "ok", true);
        *out_result = res;
        return true;
    }

    // ---- 7b. desktop.push_data ----
    if (method == "desktop.push_data") {
        if (host_.plugin_manager == nullptr) {
            *out_err_code = "NOT_READY";
            *out_err_msg = "plugin manager unavailable";
            return false;
        }
        std::shared_ptr<Note4DesktopPlugin> target;
        const std::string plugin_id = JsonString(params, "plugin_id", "");
        const size_t slot = static_cast<size_t>(JsonU64(params, "slot", 0));
        if (!plugin_id.empty()) {
            target = host_.plugin_manager->FindById(plugin_id);
        }
        if (!target && slot > 0 && slot <= host_.plugin_manager->Count()) {
            target = host_.plugin_manager->At(slot - 1);
        }
        if (!target) {
            *out_err_code = "PLUGIN_NOT_FOUND";
            *out_err_msg = !plugin_id.empty()
                               ? ("未找到桌面插件: " + plugin_id)
                               : "指定桌面槽位不存在";
            return false;
        }

        constexpr size_t kMaxVars = 64;
        constexpr size_t kMaxVarValueLen = 512;
        constexpr size_t kMaxItemFields = 24;
        constexpr size_t kMaxFieldValueLen = 256;

        std::map<std::string, std::string> vars;
        const cJSON* vars_obj =
            params != nullptr ? cJSON_GetObjectItem(params, "vars") : nullptr;
        if (cJSON_IsObject(vars_obj)) {
            for (const cJSON* kv = vars_obj->child;
                 kv != nullptr && vars.size() < kMaxVars; kv = kv->next) {
                if (kv->string == nullptr) continue;
                if (cJSON_IsString(kv) && kv->valuestring != nullptr) {
                    const size_t vlen =
                        strnlen(kv->valuestring, kMaxVarValueLen);
                    vars[kv->string].assign(kv->valuestring, vlen);
                } else if (cJSON_IsBool(kv)) {
                    vars[kv->string] = cJSON_IsTrue(kv) ? "1" : "0";
                } else if (cJSON_IsNumber(kv) && std::isfinite(kv->valuedouble)) {
                    char num_buf[32] = {};
                    std::snprintf(num_buf, sizeof(num_buf), "%g",
                                  kv->valuedouble);
                    vars[kv->string] = num_buf;
                }
            }
        }

        std::vector<Note4PluginPushedItem> items;
        const cJSON* items_arr =
            params != nullptr ? cJSON_GetObjectItem(params, "items") : nullptr;
        const bool has_items = cJSON_IsArray(items_arr);
        if (has_items) {
            const int n = std::min(cJSON_GetArraySize(items_arr), 32);
            items.reserve(static_cast<size_t>(n));
            for (int i = 0; i < n; ++i) {
                const cJSON* it = cJSON_GetArrayItem(items_arr, i);
                if (!cJSON_IsObject(it)) continue;
                Note4PluginPushedItem pi;
                for (const cJSON* kv = it->child; kv != nullptr;
                     kv = kv->next) {
                    if (kv->string == nullptr) continue;
                    if (std::strcmp(kv->string, "elapsed_sec") == 0 &&
                        cJSON_IsNumber(kv) && std::isfinite(kv->valuedouble)) {
                        const double clamped =
                            std::clamp(kv->valuedouble, 0.0, 4294967295.0);
                        pi.elapsed_sec = static_cast<uint32_t>(clamped);
                        pi.has_elapsed = true;
                        continue;
                    }
                    if (std::strcmp(kv->string, "ticking") == 0 &&
                        cJSON_IsBool(kv)) {
                        pi.ticking = cJSON_IsTrue(kv);
                        pi.fields["ticking"] = pi.ticking ? "1" : "0";
                        continue;
                    }
                    if (pi.fields.size() >= kMaxItemFields) {
                        continue;
                    }
                    if (cJSON_IsString(kv) && kv->valuestring != nullptr) {
                        const size_t flen =
                            strnlen(kv->valuestring, kMaxFieldValueLen);
                        pi.fields[kv->string].assign(kv->valuestring, flen);
                    } else if (cJSON_IsBool(kv)) {
                        pi.fields[kv->string] = cJSON_IsTrue(kv) ? "1" : "0";
                    } else if (cJSON_IsNumber(kv) &&
                               std::isfinite(kv->valuedouble)) {
                        char num_buf[32] = {};
                        std::snprintf(num_buf, sizeof(num_buf), "%g",
                                      kv->valuedouble);
                        pi.fields[kv->string] = num_buf;
                    }
                }
                items.push_back(std::move(pi));
            }
        }

        const bool replace_vars = JsonBool(params, "replace_vars", false);
        const size_t page_size =
            static_cast<size_t>(JsonU64(params, "page_size", 4));
        const uint32_t ttl_sec =
            static_cast<uint32_t>(JsonU64(params, "ttl_sec", 90));
        const bool reset_page = JsonBool(params, "reset_page", false);

        target->ApplyPushedData(vars, replace_vars, items, has_items,
                                page_size, ttl_sec, reset_page);
        if (host_.text_stream != nullptr) {
            host_.text_stream->SetCliConnected(true);
        }
        if (host_.on_plugin_data_updated) {
            host_.on_plugin_data_updated(target->SlotIndex());
        }

        cJSON* res = cJSON_CreateObject();
        cJSON_AddBoolToObject(res, "ok", true);
        cJSON_AddNumberToObject(res, "slot",
                                static_cast<double>(target->SlotIndex() + 1));
        cJSON_AddStringToObject(res, "plugin_id", target->id());
        cJSON_AddNumberToObject(res, "item_count",
                                static_cast<double>(items.size()));
        cJSON_AddNumberToObject(res, "clear_done_gen",
                                static_cast<double>(target->ClearDoneGeneration()));
        *out_result = res;
        return true;
    }

    // ---- 8. firmware.backup.begin ----
    if (method == "firmware.backup.begin") {
        const std::string scope = JsonString(params, "scope", "running");
        Note4CliBackupTarget target;
        if (!ResolveBackupTarget(scope, &target, out_err_code, out_err_msg)) {
            return false;
        }
        std::string sha_hex;
        if (ComputeBackupSha256(target, &sha_hex) != ESP_OK) {
            *out_err_code = "FLASH_READ_ERROR";
            *out_err_msg = "计算分区 SHA-256 失败";
            return false;
        }

        std::string fw_ver;
        if (host_.get_hardware_snapshot) {
            fw_ver = host_.get_hardware_snapshot().firmware_version;
        }
        const size_t chunk_size =
            (transport == Note4CliTransportKind::kBle) ? 512U : 1024U;

        cJSON* res = cJSON_CreateObject();
        cJSON_AddStringToObject(res, "scope", target.scope.c_str());
        cJSON_AddNumberToObject(res, "total_bytes",
                                static_cast<double>(target.total_bytes));
        cJSON_AddNumberToObject(res, "chunk_size",
                                static_cast<double>(chunk_size));
        cJSON_AddStringToObject(res, "sha256", sha_hex.c_str());
        if (!fw_ver.empty()) {
            cJSON_AddStringToObject(res, "firmware_version", fw_ver.c_str());
        } else {
            cJSON_AddNullToObject(res, "firmware_version");
        }
        *out_result = res;
        return true;
    }

    // ---- 9. firmware.backup.chunk ----
    if (method == "firmware.backup.chunk") {
        const std::string scope = JsonString(params, "scope", "running");
        const uint64_t offset = JsonU64(params, "offset", 0);
        const uint64_t req_len = JsonU64(params, "length", 1024);

        Note4CliBackupTarget target;
        if (!ResolveBackupTarget(scope, &target, out_err_code, out_err_msg)) {
            return false;
        }
        if (offset >= target.total_bytes || req_len == 0) {
            cJSON* res = cJSON_CreateObject();
            cJSON_AddNumberToObject(res, "offset", static_cast<double>(offset));
            cJSON_AddStringToObject(res, "data_b64", "");
            *out_result = res;
            return true;
        }
        const size_t capped = static_cast<size_t>(
            std::min<uint64_t>({req_len, 4096ULL, target.total_bytes - offset}));
        std::vector<uint8_t> buf(capped);
        const esp_err_t err =
            ReadBackupSlice(target, offset, capped, buf.data());
        if (err != ESP_OK) {
            *out_err_code = "FLASH_READ_ERROR";
            *out_err_msg = esp_err_to_name(err);
            return false;
        }
        const std::string b64 = Base64Encode(buf.data(), buf.size());
        cJSON* res = cJSON_CreateObject();
        cJSON_AddNumberToObject(res, "offset", static_cast<double>(offset));
        cJSON_AddStringToObject(res, "data_b64", b64.c_str());
        *out_result = res;
        return true;
    }

    // ---- 10. logs.subscribe ----
    if (method == "logs.subscribe") {
        const bool enabled = JsonBool(params, "enabled", true);
        const size_t tail = static_cast<size_t>(JsonU64(params, "tail", 50));
        if (log_subscribe_cb_) {
            log_subscribe_cb_(enabled, tail);
        }
        cJSON* res = cJSON_CreateObject();
        cJSON_AddBoolToObject(res, "ok", true);
        *out_result = res;
        return true;
    }

    // ---- 11. stream.push ----
    if (method == "stream.push") {
        if (host_.text_stream == nullptr) {
            *out_err_code = "NOT_READY";
            *out_err_msg = "text stream unavailable";
            return false;
        }
        const std::string source = JsonString(params, "source", "CLI STREAM");
        const std::string text = JsonString(params, "text", "");
        if (text.empty()) {
            *out_err_code = "INVALID_TEXT_STREAM";
            *out_err_msg = "empty text payload";
            return false;
        }
        const esp_err_t err = host_.text_stream->PushChunk(
            reinterpret_cast<const uint8_t*>(text.data()), text.size(),
            source.empty() ? nullptr : source.c_str());
        if (err != ESP_OK) {
            *out_err_code = "INVALID_TEXT_STREAM";
            *out_err_msg = "text payload rejected (must be valid printable UTF-8)";
            return false;
        }
        cJSON* res = cJSON_CreateObject();
        cJSON_AddBoolToObject(res, "ok", true);
        *out_result = res;
        return true;
    }

    // ---- 12. stream.clear ----
    if (method == "stream.clear") {
        if (host_.text_stream != nullptr) {
            host_.text_stream->Clear();
        }
        cJSON* res = cJSON_CreateObject();
        cJSON_AddBoolToObject(res, "ok", true);
        *out_result = res;
        return true;
    }

    // ---- 13. power.reboot / power.shutdown ----
    if (method == "power.reboot" || method == "power.shutdown") {
        const bool is_shutdown = (method == "power.shutdown");
        uint32_t delay_ms =
            static_cast<uint32_t>(JsonU64(params, "delay_ms", 200));
        delay_ms = std::clamp<uint32_t>(delay_ms, 50U, 60000U);

        if (is_shutdown) {
            if (host_.request_shutdown) {
                host_.request_shutdown(delay_ms);
            }
        } else {
            if (host_.request_reboot) {
                host_.request_reboot(delay_ms);
            }
        }

        cJSON* res = cJSON_CreateObject();
        cJSON_AddBoolToObject(res, "accepted", true);
        cJSON_AddStringToObject(res, "action",
                                is_shutdown ? "shutdown" : "reboot");
        cJSON_AddNumberToObject(res, "delay_ms", delay_ms);
        *out_result = res;
        return true;
    }

    // ---- 14. wifi.config.set ----
    if (method == "wifi.config.set") {
        if (!host_.get_config || !host_.save_and_apply_config) {
            *out_err_code = "NOT_READY";
            *out_err_msg = "config callbacks unavailable";
            return false;
        }
        const std::string ssid = JsonString(params, "ssid", "");
        const std::string password = JsonString(params, "password", "");
        const bool connect_now = JsonBool(params, "connect_now", true);

        if (ssid.empty() || ssid.size() > 32) {
            *out_err_code = "INVALID_ARG";
            *out_err_msg = "Wi-Fi SSID 长度必须为 1..32 字节";
            return false;
        }
        if (password.size() > 64) {
            *out_err_code = "INVALID_ARG";
            *out_err_msg = "Wi-Fi 密码超过 64 字节上限";
            return false;
        }

        Note4Config cfg = host_.get_config();
        std::memset(cfg.wifi_ssid, 0, sizeof(cfg.wifi_ssid));
        std::memcpy(cfg.wifi_ssid, ssid.data(), ssid.size());
        std::memset(cfg.wifi_password, 0, sizeof(cfg.wifi_password));
        if (!password.empty()) {
            std::memcpy(cfg.wifi_password, password.data(), password.size());
        }

        if (JsonHasNonNull(params, "mode")) {
            const std::string mode_s = JsonString(params, "mode", "");
            Note4WifiMode parsed_mode = cfg.wifi_mode;
            if (!ParseWifiMode(mode_s.c_str(), &parsed_mode)) {
                *out_err_code = "INVALID_ARG";
                *out_err_msg = "无效的 Wi-Fi 模式 (需为 on_demand/always_on/offline)";
                return false;
            }
            cfg.wifi_mode = parsed_mode;
        }

        if (JsonHasNonNull(params, "refresh_interval_min")) {
            const uint64_t iv = JsonU64(params, "refresh_interval_min", 0);
            if (iv < 5 || iv > 1440) {
                *out_err_code = "INVALID_ARG";
                *out_err_msg = "刷新间隔必须在 5..1440 分钟之间";
                return false;
            }
            cfg.refresh_interval_min = static_cast<uint16_t>(iv);
        }

        if (JsonHasNonNull(params, "standby_network")) {
            cfg.standby_network = JsonBool(params, "standby_network", false);
        }

        const esp_err_t save_err = host_.save_and_apply_config(cfg);
        if (save_err != ESP_OK) {
            *out_err_code = "NVS_WRITE_FAILED";
            *out_err_msg = esp_err_to_name(save_err);
            return false;
        }

        std::string msg = "saved to NVS";
        if (connect_now && cfg.wifi_mode != Note4WifiMode::kOffline &&
            host_.wifi_manager != nullptr) {
            const Note4WifiConnectResult conn =
                host_.wifi_manager->Connect(cfg.wifi_ssid, cfg.wifi_password, 10000);
            switch (conn) {
                case Note4WifiConnectResult::kConnected:
                    msg = "Wi-Fi connected";
                    break;
                case Note4WifiConnectResult::kDisconnectedOrUnreachable: {
                    const esp_err_t drv_err = host_.wifi_manager->LastError();
                    const uint8_t reason = host_.wifi_manager->LastDisconnectReason();
                    if (drv_err != ESP_OK) {
                        msg = std::string("Wi-Fi driver error: ") +
                              esp_err_to_name(drv_err);
                    } else if (reason != 0) {
                        msg = "AP unreachable or authentication failed (reason=" +
                              std::to_string(reason) + ")";
                    } else {
                        msg = "AP unreachable or authentication failed";
                    }
                    break;
                }
                case Note4WifiConnectResult::kTimeoutPoorNetwork:
                    msg = "Wi-Fi connection timed out";
                    break;
                case Note4WifiConnectResult::kUnconfigured:
                    msg = "Wi-Fi unconfigured";
                    break;
            }
        }

        if (host_.on_wifi_config_updated) {
            host_.on_wifi_config_updated(connect_now);
        }

        *out_result = BuildWifiStatusJson(cfg, msg.c_str());
        return true;
    }

    // ---- 15. wifi.config.get ----
    if (method == "wifi.config.get") {
        Note4Config cfg;
        if (host_.get_config) {
            cfg = host_.get_config();
        }
        *out_result = BuildWifiStatusJson(cfg, nullptr);
        return true;
    }

    // ---- 16. wifi.scan ----
    if (method == "wifi.scan") {
        if (host_.wifi_manager == nullptr) {
            *out_err_code = "NOT_READY";
            *out_err_msg = "wifi manager unavailable";
            return false;
        }
        std::vector<Note4WifiApRecord> aps;
        const esp_err_t err = host_.wifi_manager->ScanAps(&aps);
        if (err != ESP_OK) {
            *out_err_code = "WIFI_SCAN_FAILED";
            *out_err_msg = esp_err_to_name(err);
            return false;
        }

        cJSON* res = cJSON_CreateObject();
        cJSON* arr = cJSON_AddArrayToObject(res, "aps");
        for (const auto& ap : aps) {
            cJSON* item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "ssid", ap.ssid.c_str());
            if (!ap.bssid.empty()) {
                cJSON_AddStringToObject(item, "bssid", ap.bssid.c_str());
            } else {
                cJSON_AddNullToObject(item, "bssid");
            }
            cJSON_AddNumberToObject(item, "rssi", ap.rssi);
            cJSON_AddNumberToObject(item, "channel", ap.channel);
            cJSON_AddStringToObject(item, "auth_mode", ap.auth_mode.c_str());
            cJSON_AddItemToArray(arr, item);
        }
        *out_result = res;
        return true;
    }

    // ---- 17. wifi.config.clear ----
    if (method == "wifi.config.clear") {
        if (!host_.get_config || !host_.save_and_apply_config) {
            *out_err_code = "NOT_READY";
            *out_err_msg = "config callbacks unavailable";
            return false;
        }
        Note4Config cfg = host_.get_config();
        std::memset(cfg.wifi_ssid, 0, sizeof(cfg.wifi_ssid));
        std::memset(cfg.wifi_password, 0, sizeof(cfg.wifi_password));

        // If invoked over Wi-Fi HTTP, defer the physical disconnect by 150ms so
        // the HTTP 200 OK response reaches the CLI cleanly first.
        if (transport == Note4CliTransportKind::kWifi) {
            if (host_.on_wifi_cleared) {
                host_.on_wifi_cleared();
            }
            if (host_.wifi_manager != nullptr) {
                if (xTaskCreate(DeferredWifiDisconnectTask, "wifi_disc", 4096,
                                host_.wifi_manager, 4, nullptr) != pdPASS) {
                    host_.wifi_manager->Disconnect();
                }
            }
        } else {
            const esp_err_t save_err = host_.save_and_apply_config(cfg);
            if (save_err != ESP_OK) {
                *out_err_code = "NVS_WRITE_FAILED";
                *out_err_msg = esp_err_to_name(save_err);
                return false;
            }
        }

        cJSON* res = cJSON_CreateObject();
        cJSON_AddBoolToObject(res, "ok", true);
        *out_result = res;
        return true;
    }

    // ---- 18. location.set ----
    if (method == "location.set") {
        if (!host_.get_config || !host_.save_and_apply_config) {
            *out_err_code = "NOT_READY";
            *out_err_msg = "config callbacks unavailable";
            return false;
        }
        const std::string name = JsonString(params, "name", "");
        const double lat = JsonDouble(params, "latitude", NAN);
        const double lon = JsonDouble(params, "longitude", NAN);
        const bool refresh_now = JsonBool(params, "refresh_now", true);

        if (name.empty() || name.size() > 47) {
            *out_err_code = "INVALID_ARG";
            *out_err_msg = "地点名称不能为空且不得超过 47 字节";
            return false;
        }
        if (!std::isfinite(lat) || lat < -90.0 || lat > 90.0) {
            *out_err_code = "INVALID_ARG";
            *out_err_msg = "纬度超出有效范围 (-90..90)";
            return false;
        }
        if (!std::isfinite(lon) || lon < -180.0 || lon > 180.0) {
            *out_err_code = "INVALID_ARG";
            *out_err_msg = "经度超出有效范围 (-180..180)";
            return false;
        }

        Note4Config cfg = host_.get_config();
        std::memset(cfg.location_name, 0, sizeof(cfg.location_name));
        std::memcpy(cfg.location_name, name.data(), name.size());
        cfg.latitude = lat;
        cfg.longitude = lon;

        const esp_err_t save_err = host_.save_and_apply_config(cfg);
        if (save_err != ESP_OK) {
            *out_err_code = "NVS_WRITE_FAILED";
            *out_err_msg = esp_err_to_name(save_err);
            return false;
        }

        if (refresh_now && host_.run_network_refresh) {
            const bool keep_wifi = (transport == Note4CliTransportKind::kWifi);
            host_.run_network_refresh("weather", true, keep_wifi);
        }

        *out_result = BuildLocationJson(cfg);
        return true;
    }

    // ---- 19. location.get ----
    if (method == "location.get") {
        Note4Config cfg;
        if (host_.get_config) {
            cfg = host_.get_config();
        }
        *out_result = BuildLocationJson(cfg);
        return true;
    }

    // ---- 20. network.refresh ----
    if (method == "network.refresh") {
        if (!host_.run_network_refresh) {
            *out_err_code = "NOT_READY";
            *out_err_msg = "network refresh callback unavailable";
            return false;
        }
        const std::string target = JsonString(params, "target", "all");
        if (target != "all" && target != "time" && target != "weather" &&
            target != "plugins") {
            *out_err_code = "INVALID_ARG";
            *out_err_msg = "target 必须为 all / time / weather / plugins";
            return false;
        }
        const bool render = JsonBool(params, "render", true);
        const bool keep_wifi = (transport == Note4CliTransportKind::kWifi);

        const Note4CliRefreshResult r =
            host_.run_network_refresh(target, render, keep_wifi);

        cJSON* res = cJSON_CreateObject();
        cJSON_AddStringToObject(res, "status", r.status.c_str());
        cJSON_AddStringToObject(res, "target", r.target.c_str());
        cJSON_AddNumberToObject(res, "duration_ms",
                                static_cast<double>(r.duration_ms));
        cJSON* arr = cJSON_AddArrayToObject(res, "synced_providers");
        for (const auto& p : r.synced_providers) {
            cJSON_AddItemToArray(arr, cJSON_CreateString(p.c_str()));
        }
        cJSON_AddBoolToObject(res, "time_synced", r.time_synced);
        if (r.has_local_time && !r.local_time.empty()) {
            cJSON_AddStringToObject(res, "local_time", r.local_time.c_str());
        } else {
            cJSON_AddNullToObject(res, "local_time");
        }
        if (r.has_weather_summary && !r.weather_summary.empty()) {
            cJSON_AddStringToObject(res, "weather_summary",
                                    r.weather_summary.c_str());
        } else {
            cJSON_AddNullToObject(res, "weather_summary");
        }
        cJSON_AddBoolToObject(res, "screen_refreshed", r.screen_refreshed);
        if (!r.message.empty()) {
            cJSON_AddStringToObject(res, "message", r.message.c_str());
        } else {
            cJSON_AddNullToObject(res, "message");
        }
        *out_result = res;
        return true;
    }

    auto build_weather_config_json = [&](const Note4Config& cfg,
                                         const char* msg) -> cJSON* {
        cJSON* res = cJSON_CreateObject();
        cJSON_AddStringToObject(res, "provider", "qweather");
        cJSON_AddStringToObject(res, "auth_mode", "jwt");
        cJSON_AddBoolToObject(res, "activated", cfg.IsWeatherActivated());
        if (cfg.qweather_api_host[0] != '\0') {
            cJSON_AddStringToObject(res, "api_host", cfg.qweather_api_host);
        } else {
            cJSON_AddNullToObject(res, "api_host");
        }
        if (cfg.qweather_developer_id[0] != '\0') {
            cJSON_AddStringToObject(res, "developer_id",
                                    cfg.qweather_developer_id);
        } else {
            cJSON_AddNullToObject(res, "developer_id");
        }
        if (cfg.qweather_project_id[0] != '\0') {
            cJSON_AddStringToObject(res, "project_id", cfg.qweather_project_id);
        } else {
            cJSON_AddNullToObject(res, "project_id");
        }
        if (cfg.qweather_key_id[0] != '\0') {
            cJSON_AddStringToObject(res, "key_id", cfg.qweather_key_id);
        } else {
            cJSON_AddNullToObject(res, "key_id");
        }
        const bool has_priv = cfg.qweather_private_key[0] != '\0';
        cJSON_AddBoolToObject(res, "has_private_key", has_priv);
        if (has_priv) {
            uint8_t seed[note4_ed25519::kSeedBytes] = {};
            if (note4_ed25519::DecodeSeedHex(cfg.qweather_private_key, seed)) {
                uint8_t pub[note4_ed25519::kPublicKeyBytes] = {};
                note4_ed25519::DerivePublicKey(seed, pub);
                char fp[24] = {};
                std::snprintf(fp, sizeof(fp), "%02x%02x%02x%02x..%02x%02x%02x%02x",
                              pub[0], pub[1], pub[2], pub[3],
                              pub[28], pub[29], pub[30], pub[31]);
                cJSON_AddStringToObject(res, "public_key_fingerprint", fp);
            } else {
                cJSON_AddNullToObject(res, "public_key_fingerprint");
            }
        } else {
            cJSON_AddNullToObject(res, "public_key_fingerprint");
        }
        if (msg != nullptr && msg[0] != '\0') {
            cJSON_AddStringToObject(res, "message", msg);
        } else {
            cJSON_AddNullToObject(res, "message");
        }
        return res;
    };

    // ---- 21. weather.config.get ----
    if (method == "weather.config.get") {
        Note4Config cfg;
        if (host_.get_config) {
            cfg = host_.get_config();
        }
        *out_result = build_weather_config_json(cfg, nullptr);
        return true;
    }

    // ---- 22. weather.config.set ----
    if (method == "weather.config.set") {
        if (!host_.get_config || !host_.save_and_apply_config) {
            *out_err_code = "NOT_READY";
            *out_err_msg = "config callbacks unavailable";
            return false;
        }
        Note4Config cfg = host_.get_config();

        if (JsonHasNonNull(params, "api_host")) {
            std::string host = JsonString(params, "api_host");
            if (host.rfind("https://", 0) == 0) host.erase(0, 8);
            else if (host.rfind("http://", 0) == 0) host.erase(0, 7);
            while (!host.empty() && host.back() == '/') host.pop_back();
            if (host.empty() || host.size() >= sizeof(cfg.qweather_api_host)) {
                *out_err_code = "INVALID_ARG";
                *out_err_msg = "api_host 不能为空且长度需 <= 95";
                return false;
            }
            std::memset(cfg.qweather_api_host, 0, sizeof(cfg.qweather_api_host));
            std::memcpy(cfg.qweather_api_host, host.data(), host.size());
        }

        if (JsonHasNonNull(params, "developer_id")) {
            const std::string iss = JsonString(params, "developer_id");
            if (iss.empty() || iss.size() >= sizeof(cfg.qweather_developer_id)) {
                *out_err_code = "INVALID_ARG";
                *out_err_msg = "developer_id (iss) 不能为空且长度需 <= 47";
                return false;
            }
            std::memset(cfg.qweather_developer_id, 0,
                        sizeof(cfg.qweather_developer_id));
            std::memcpy(cfg.qweather_developer_id, iss.data(), iss.size());
        }

        if (JsonHasNonNull(params, "project_id")) {
            const std::string sub = JsonString(params, "project_id");
            if (sub.empty() || sub.size() >= sizeof(cfg.qweather_project_id)) {
                *out_err_code = "INVALID_ARG";
                *out_err_msg = "project_id (sub) 不能为空且长度需 <= 47";
                return false;
            }
            std::memset(cfg.qweather_project_id, 0, sizeof(cfg.qweather_project_id));
            std::memcpy(cfg.qweather_project_id, sub.data(), sub.size());
        }

        if (JsonHasNonNull(params, "key_id")) {
            const std::string kid = JsonString(params, "key_id");
            if (kid.empty() || kid.size() >= sizeof(cfg.qweather_key_id)) {
                *out_err_code = "INVALID_ARG";
                *out_err_msg = "key_id (kid) 不能为空且长度需 <= 47";
                return false;
            }
            std::memset(cfg.qweather_key_id, 0, sizeof(cfg.qweather_key_id));
            std::memcpy(cfg.qweather_key_id, kid.data(), kid.size());
        }

        if (JsonHasNonNull(params, "private_key_hex")) {
            const std::string priv_hex = JsonString(params, "private_key_hex");
            uint8_t test_seed[note4_ed25519::kSeedBytes] = {};
            if (!note4_ed25519::DecodeSeedHex(priv_hex.c_str(), test_seed)) {
                *out_err_code = "INVALID_ARG";
                *out_err_msg =
                    "private_key_hex 必须是合法的 64 位十六进制 Ed25519 私钥种子";
                return false;
            }
            std::memset(cfg.qweather_private_key, 0, sizeof(cfg.qweather_private_key));
            std::memcpy(cfg.qweather_private_key, priv_hex.data(), 64);
        }

        if (!cfg.IsWeatherActivated()) {
            *out_err_code = "INVALID_ARG";
            *out_err_msg =
                "和风天气 JWT 认证需要完整配置 api_host、developer_id (iss)、project_id (sub)、key_id (kid) 与 Ed25519 私钥";
            return false;
        }

        const esp_err_t save_err = host_.save_and_apply_config(cfg);
        if (save_err != ESP_OK) {
            *out_err_code = "NVS_WRITE_FAILED";
            *out_err_msg = esp_err_to_name(save_err);
            return false;
        }

        std::string msg = "QWeather JWT activated";
        const bool sync_now = JsonBool(params, "sync_now", true);
        if (sync_now && host_.run_network_refresh) {
            const bool keep_wifi = (transport == Note4CliTransportKind::kWifi);
            // Sync time + weather if system clock isn't valid yet so JWT iat/exp is accurate.
            const std::string target =
                (static_cast<int64_t>(std::time(nullptr)) < 1700000000LL)
                    ? "all"
                    : "weather";
            const Note4CliRefreshResult r =
                host_.run_network_refresh(target, true, keep_wifi);
            if (r.status == "ok" && r.has_weather_summary) {
                msg = "weather synced: " + r.weather_summary;
            } else if (!r.message.empty()) {
                msg = r.message;
            } else {
                msg = "sync status: " + r.status;
            }
        }

        *out_result = build_weather_config_json(cfg, msg.c_str());
        return true;
    }

    // ---- 23. weather.config.clear ----
    if (method == "weather.config.clear") {
        if (!host_.get_config || !host_.save_and_apply_config) {
            *out_err_code = "NOT_READY";
            *out_err_msg = "config callbacks unavailable";
            return false;
        }
        Note4Config cfg = host_.get_config();
        std::memset(cfg.qweather_api_host, 0, sizeof(cfg.qweather_api_host));
        std::memset(cfg.qweather_developer_id, 0,
                    sizeof(cfg.qweather_developer_id));
        std::memset(cfg.qweather_project_id, 0, sizeof(cfg.qweather_project_id));
        std::memset(cfg.qweather_key_id, 0, sizeof(cfg.qweather_key_id));
        std::memset(cfg.qweather_private_key, 0, sizeof(cfg.qweather_private_key));
        const esp_err_t save_err = host_.save_and_apply_config(cfg);
        if (save_err != ESP_OK) {
            *out_err_code = "NVS_WRITE_FAILED";
            *out_err_msg = esp_err_to_name(save_err);
            return false;
        }
        *out_result = build_weather_config_json(
            cfg, "QWeather JWT credentials cleared (weather disabled)");
        return true;
    }

    ESP_LOGW(kTag, "unknown RPC method: %s", method.c_str());
    *out_err_code = "METHOD_NOT_FOUND";
    *out_err_msg = "unknown RPC method: " + method;
    return false;
}
