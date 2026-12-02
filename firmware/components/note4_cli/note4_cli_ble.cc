#include "note4_cli_ble.h"

#include <algorithm>
#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/idf_additions.h"
#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "note4_cli_log_hub.h"
#include "note4_cli_rpc.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

namespace {

constexpr char kTag[] = "note4_cli_ble";

// Custom 128-bit UUIDs matching cli/src/protocol.rs (little-endian byte order for NimBLE):
//   Service:   c0de0001-b0dd-4e04-a530-4e4f54453400
//   RPC_RX:    c0de0002-b0dd-4e04-a530-4e4f54453400
//   RPC_TX:    c0de0003-b0dd-4e04-a530-4e4f54453400
//   LOG_TX:    c0de0004-b0dd-4e04-a530-4e4f54453400
//   STREAM_RX: c0de0005-b0dd-4e04-a530-4e4f54453400
const ble_uuid128_t kUuidService = BLE_UUID128_INIT(
    0x00, 0x34, 0x45, 0x54, 0x4f, 0x4e, 0x30, 0xa5,
    0x04, 0x4e, 0xdd, 0xb0, 0x01, 0x00, 0xde, 0xc0);
const ble_uuid128_t kUuidRpcRx = BLE_UUID128_INIT(
    0x00, 0x34, 0x45, 0x54, 0x4f, 0x4e, 0x30, 0xa5,
    0x04, 0x4e, 0xdd, 0xb0, 0x02, 0x00, 0xde, 0xc0);
const ble_uuid128_t kUuidRpcTx = BLE_UUID128_INIT(
    0x00, 0x34, 0x45, 0x54, 0x4f, 0x4e, 0x30, 0xa5,
    0x04, 0x4e, 0xdd, 0xb0, 0x03, 0x00, 0xde, 0xc0);
const ble_uuid128_t kUuidLogTx = BLE_UUID128_INIT(
    0x00, 0x34, 0x45, 0x54, 0x4f, 0x4e, 0x30, 0xa5,
    0x04, 0x4e, 0xdd, 0xb0, 0x04, 0x00, 0xde, 0xc0);
const ble_uuid128_t kUuidStreamRx = BLE_UUID128_INIT(
    0x00, 0x34, 0x45, 0x54, 0x4f, 0x4e, 0x30, 0xa5,
    0x04, 0x4e, 0xdd, 0xb0, 0x05, 0x00, 0xde, 0xc0);

Note4CliBle* g_ble_instance = nullptr;
struct ble_gatt_chr_def g_gatt_chrs[5] = {};
struct ble_gatt_svc_def g_gatt_svcs[2] = {};

}  // namespace

void Note4BleFrameReassembler::Reset() {
    buffer_.clear();
    expected_seq_ = 0;
    in_progress_ = false;
}

bool Note4BleFrameReassembler::Push(const uint8_t* data, size_t len,
                                    std::string* out_msg) {
    if (data == nullptr || len < 5 || out_msg == nullptr) {
        return false;
    }
    const uint8_t flags = data[0];
    const uint16_t seq =
        static_cast<uint16_t>(data[1]) | (static_cast<uint16_t>(data[2]) << 8);
    const uint16_t payload_len =
        static_cast<uint16_t>(data[3]) | (static_cast<uint16_t>(data[4]) << 8);
    if (len < static_cast<size_t>(5) + payload_len) {
        Reset();
        return false;
    }

    if ((flags & kFlagStart) != 0) {
        buffer_.clear();
        expected_seq_ = 0;
        in_progress_ = true;
    }
    if (!in_progress_ || seq != expected_seq_) {
        Reset();
        return false;
    }
    if (buffer_.size() + payload_len > kMaxMessageBytes) {
        Reset();
        return false;
    }
    if (payload_len > 0) {
        buffer_.append(reinterpret_cast<const char*>(data + 5), payload_len);
    }
    expected_seq_ = static_cast<uint16_t>(expected_seq_ + 1);

    if ((flags & kFlagEnd) != 0) {
        in_progress_ = false;
        *out_msg = std::move(buffer_);
        buffer_.clear();
        return true;
    }
    return false;
}

Note4CliBle::Note4CliBle(Note4CliRpc* rpc, Note4CliLogHub* log_hub)
    : rpc_(rpc), log_hub_(log_hub) {}

Note4CliBle::~Note4CliBle() { Stop(); }

esp_err_t Note4CliBle::Start(const std::string& device_name) {
    if (running_.load(std::memory_order_acquire)) {
        return ESP_OK;
    }

    device_name_ = device_name.empty() ? "code-buddy" : device_name;
    g_ble_instance = this;

    worker_sem_ = xSemaphoreCreateBinary();
    if (worker_sem_ == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "nimble_port_init failed: %s", esp_err_to_name(err));
        vSemaphoreDelete(worker_sem_);
        worker_sem_ = nullptr;
        return err;
    }

    ble_hs_cfg.reset_cb = &Note4CliBle::OnReset;
    ble_hs_cfg.sync_cb = &Note4CliBle::OnSync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    ble_att_set_preferred_mtu(256);
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(device_name_.c_str());

    // Populate GATT characteristic table (avoids C++ compound-literal extensions).
    std::memset(g_gatt_chrs, 0, sizeof(g_gatt_chrs));
    g_gatt_chrs[0].uuid = &kUuidRpcRx.u;
    g_gatt_chrs[0].access_cb = &Note4CliBle::GattAccessCb;
    g_gatt_chrs[0].arg = this;
    g_gatt_chrs[0].flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP;
    g_gatt_chrs[0].val_handle = &rpc_rx_val_handle_;

    g_gatt_chrs[1].uuid = &kUuidRpcTx.u;
    g_gatt_chrs[1].access_cb = &Note4CliBle::GattAccessCb;
    g_gatt_chrs[1].arg = this;
    g_gatt_chrs[1].flags = BLE_GATT_CHR_F_NOTIFY;
    g_gatt_chrs[1].val_handle = &rpc_tx_val_handle_;

    g_gatt_chrs[2].uuid = &kUuidLogTx.u;
    g_gatt_chrs[2].access_cb = &Note4CliBle::GattAccessCb;
    g_gatt_chrs[2].arg = this;
    g_gatt_chrs[2].flags = BLE_GATT_CHR_F_NOTIFY;
    g_gatt_chrs[2].val_handle = &log_tx_val_handle_;

    g_gatt_chrs[3].uuid = &kUuidStreamRx.u;
    g_gatt_chrs[3].access_cb = &Note4CliBle::GattAccessCb;
    g_gatt_chrs[3].arg = this;
    g_gatt_chrs[3].flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE;
    g_gatt_chrs[3].val_handle = &stream_rx_val_handle_;

    std::memset(g_gatt_svcs, 0, sizeof(g_gatt_svcs));
    g_gatt_svcs[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
    g_gatt_svcs[0].uuid = &kUuidService.u;
    g_gatt_svcs[0].characteristics = g_gatt_chrs;

    auto cleanup_start_fail = [&]() {
        running_.store(false, std::memory_order_release);
        worker_running_.store(false, std::memory_order_release);
        nimble_port_deinit();
        if (worker_sem_ != nullptr) {
            vSemaphoreDelete(worker_sem_);
            worker_sem_ = nullptr;
        }
        if (g_ble_instance == this) {
            g_ble_instance = nullptr;
        }
    };

    int rc = ble_gatts_count_cfg(g_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_gatts_count_cfg failed: %d", rc);
        cleanup_start_fail();
        return ESP_FAIL;
    }
    rc = ble_gatts_add_svcs(g_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_gatts_add_svcs failed: %d", rc);
        cleanup_start_fail();
        return ESP_FAIL;
    }

    running_.store(true, std::memory_order_release);
    worker_running_.store(true, std::memory_order_release);
    if (xTaskCreateWithCaps(WorkerTaskEntry, "note4_cli_ble", 8192, this, 4,
                            &worker_task_,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        cleanup_start_fail();
        return ESP_ERR_NO_MEM;
    }

    if (log_hub_ != nullptr) {
        log_sink_id_ = log_hub_->AddSink([this](const std::string& line) {
            if (log_stream_enabled_.load(std::memory_order_acquire) &&
                log_tx_subscribed_.load(std::memory_order_acquire) &&
                connected_.load(std::memory_order_acquire)) {
                SendLogRawText(line);
            }
        });
    }

    enabled_.store(true, std::memory_order_release);
    host_running_.store(true, std::memory_order_release);
    if (xTaskCreatePinnedToCoreWithCaps(
            &Note4CliBle::NimbleHostTask, "nimble_host",
            CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE, this,
            configMAX_PRIORITIES - 4, &host_task_,
            CONFIG_BT_NIMBLE_PINNED_TO_CORE,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        host_running_.store(false, std::memory_order_release);
        host_task_ = nullptr;
        // Fallback to default NimBLE host task in internal SRAM.
        nimble_port_freertos_init(&Note4CliBle::NimbleHostTask);
    }
    ESP_LOGI(kTag, "BLE GATT server starting (%s)", device_name_.c_str());
    return ESP_OK;
}

void Note4CliBle::Stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    enabled_.store(false, std::memory_order_release);
    connected_.store(false, std::memory_order_release);
    log_stream_enabled_.store(false, std::memory_order_release);
    SyncLogHubSubscription();

    if (log_hub_ != nullptr && log_sink_id_ != 0) {
        log_hub_->RemoveSink(log_sink_id_);
        log_sink_id_ = 0;
    }
    if (worker_sem_ != nullptr) {
        xSemaphoreGive(worker_sem_);
    }
    for (int i = 0; i < 150 && worker_running_.load(std::memory_order_acquire);
         ++i) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (!worker_running_.load(std::memory_order_acquire)) {
        if (worker_task_ != nullptr) {
            vTaskDeleteWithCaps(worker_task_);
            worker_task_ = nullptr;
        }
        if (worker_sem_ != nullptr) {
            vSemaphoreDelete(worker_sem_);
            worker_sem_ = nullptr;
        }
    }
    nimble_port_stop();
    if (host_task_ != nullptr) {
        for (int i = 0; i < 100 && host_running_.load(std::memory_order_acquire);
             ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (!host_running_.load(std::memory_order_acquire)) {
            vTaskDeleteWithCaps(host_task_);
            host_task_ = nullptr;
        }
    }
    nimble_port_deinit();
    NotifyState(BleIconState::kOff);
    if (g_ble_instance == this) {
        g_ble_instance = nullptr;
    }
}

void Note4CliBle::SyncLogHubSubscription() {
    const bool want = log_stream_enabled_.load(std::memory_order_acquire) &&
                      log_tx_subscribed_.load(std::memory_order_acquire) &&
                      connected_.load(std::memory_order_acquire);
    const bool prev = log_hub_counted_.exchange(want, std::memory_order_acq_rel);
    if (log_hub_ != nullptr && want != prev) {
        log_hub_->SetLiveSubscriberDelta(want ? 1 : -1);
    }
}

void Note4CliBle::SetLogSubscription(bool enabled, size_t tail_lines) {
    log_stream_enabled_.store(enabled, std::memory_order_release);
    SyncLogHubSubscription();
    if (enabled && log_hub_ != nullptr && tail_lines > 0 &&
        log_tx_subscribed_.load(std::memory_order_acquire) &&
        connected_.load(std::memory_order_acquire)) {
        const auto lines = log_hub_->GetTailLines(tail_lines);
        for (const auto& l : lines) {
            if (!log_stream_enabled_.load(std::memory_order_acquire) ||
                !connected_.load(std::memory_order_acquire)) {
                break;
            }
            SendLogRawText(l);
        }
    }
}

void Note4CliBle::NimbleHostTask(void* param) {
    auto* self = static_cast<Note4CliBle*>(param);
    nimble_port_run();
    if (self != nullptr && self->host_task_ != nullptr) {
        self->host_running_.store(false, std::memory_order_release);
        vTaskSuspend(nullptr);
    } else {
        nimble_port_freertos_deinit();
    }
}

void Note4CliBle::OnReset(int reason) {
    ESP_LOGW(kTag, "NimBLE reset (reason=%d)", reason);
}

void Note4CliBle::OnSync() {
    Note4CliBle* self = g_ble_instance;
    if (self == nullptr) {
        return;
    }
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_hs_util_ensure_addr failed: %d", rc);
        return;
    }
    rc = ble_hs_id_infer_auto(0, &self->own_addr_type_);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_hs_id_infer_auto failed: %d", rc);
        return;
    }
    self->StartAdvertising();
}

void Note4CliBle::StartAdvertising() {
    if (!running_.load(std::memory_order_acquire)) {
        return;
    }

    // Main ADV payload (<= 31 bytes): Flags (3B) + Complete 128-bit Service UUID (18B) = 21B.
    struct ble_hs_adv_fields adv_fields = {};
    adv_fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    adv_fields.uuids128 = &kUuidService;
    adv_fields.num_uuids128 = 1;
    adv_fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&adv_fields);
    if (rc != 0) {
        ESP_LOGE(kTag, "ble_gap_adv_set_fields failed: %d", rc);
        return;
    }

    // Scan Response payload (<= 31 bytes): Complete Local Name + TX Power.
    struct ble_hs_adv_fields rsp_fields = {};
    rsp_fields.name = reinterpret_cast<const uint8_t*>(device_name_.data());
    rsp_fields.name_len = static_cast<uint8_t>(
        std::min<size_t>(device_name_.size(), 24));
    rsp_fields.name_is_complete = 1;
    rsp_fields.tx_pwr_lvl_is_present = 1;
    rsp_fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;
    rc = ble_gap_adv_rsp_set_fields(&rsp_fields);
    if (rc != 0) {
        ESP_LOGW(kTag, "ble_gap_adv_rsp_set_fields failed: %d", rc);
    }

    struct ble_gap_adv_params adv_params = {};
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    // 300-500ms interval cuts idle BLE RF duty cycle by ~60% while keeping <1s discovery.
    adv_params.itvl_min = BLE_GAP_ADV_ITVL_MS(300);
    adv_params.itvl_max = BLE_GAP_ADV_ITVL_MS(500);

    rc = ble_gap_adv_start(own_addr_type_, nullptr, BLE_HS_FOREVER, &adv_params,
                           &Note4CliBle::GapEventCb, this);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(kTag, "ble_gap_adv_start failed: %d", rc);
        return;
    }

    NotifyState(BleIconState::kAdvertising);
    ESP_LOGI(kTag, "BLE advertising started (%s)", device_name_.c_str());
}

void Note4CliBle::NotifyState(BleIconState state) {
    if (on_state_changed_) {
        on_state_changed_(state);
    }
}

int Note4CliBle::GapEventCb(struct ble_gap_event* event, void* arg) {
    auto* self = static_cast<Note4CliBle*>(arg);
    if (self == nullptr || event == nullptr) {
        return 0;
    }

    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0) {
                self->conn_handle_.store(event->connect.conn_handle,
                                         std::memory_order_release);
                self->connected_.store(true, std::memory_order_release);
                self->mtu_.store(
                    ble_att_mtu(event->connect.conn_handle),
                    std::memory_order_release);
                {
                    std::lock_guard<std::mutex> lock(self->rx_mutex_);
                    self->rpc_reassembler_.Reset();
                    self->stream_reassembler_.Reset();
                }
                self->NotifyState(BleIconState::kConnected);
                ESP_LOGI(kTag, "BLE connected (handle=%u, mtu=%u)",
                         static_cast<unsigned>(event->connect.conn_handle),
                         static_cast<unsigned>(
                             self->mtu_.load(std::memory_order_acquire)));
            } else {
                self->StartAdvertising();
            }
            return 0;

        case BLE_GAP_EVENT_DISCONNECT:
            ESP_LOGI(kTag, "BLE disconnected (reason=%d)",
                     event->disconnect.reason);
            self->conn_handle_.store(BLE_HS_CONN_HANDLE_NONE,
                                     std::memory_order_release);
            self->connected_.store(false, std::memory_order_release);
            self->rpc_tx_subscribed_.store(false, std::memory_order_release);
            self->log_tx_subscribed_.store(false, std::memory_order_release);
            self->log_stream_enabled_.store(false, std::memory_order_release);
            self->SyncLogHubSubscription();
            {
                std::lock_guard<std::mutex> lock(self->rx_mutex_);
                self->rpc_reassembler_.Reset();
                self->stream_reassembler_.Reset();
            }
            self->StartAdvertising();
            return 0;

        case BLE_GAP_EVENT_ADV_COMPLETE:
            if (!self->connected_.load(std::memory_order_acquire)) {
                self->StartAdvertising();
            }
            return 0;

        case BLE_GAP_EVENT_MTU:
            self->mtu_.store(event->mtu.value, std::memory_order_release);
            ESP_LOGI(kTag, "BLE MTU updated: %u",
                     static_cast<unsigned>(event->mtu.value));
            return 0;

        case BLE_GAP_EVENT_SUBSCRIBE:
            if (event->subscribe.attr_handle == self->rpc_tx_val_handle_) {
                self->rpc_tx_subscribed_.store(event->subscribe.cur_notify != 0,
                                               std::memory_order_release);
            } else if (event->subscribe.attr_handle ==
                       self->log_tx_val_handle_) {
                const bool sub = (event->subscribe.cur_notify != 0);
                self->log_tx_subscribed_.store(sub, std::memory_order_release);
                if (!sub) {
                    self->log_stream_enabled_.store(false,
                                                    std::memory_order_release);
                }
                self->SyncLogHubSubscription();
            }
            return 0;

        default:
            return 0;
    }
}

int Note4CliBle::GattAccessCb(uint16_t conn_handle,
                              uint16_t attr_handle,
                              struct ble_gatt_access_ctxt* ctxt,
                              void* arg) {
    auto* self = static_cast<Note4CliBle*>(arg);
    if (self == nullptr || ctxt == nullptr) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return 0;
    }

    const uint16_t om_len = OS_MBUF_PKTLEN(ctxt->om);
    if (om_len == 0 || om_len > 517) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }

    uint8_t flat[520];
    uint16_t copied = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, flat, sizeof(flat), &copied) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    if (attr_handle == self->rpc_rx_val_handle_) {
        std::string full_msg;
        bool complete = false;
        {
            std::lock_guard<std::mutex> lock(self->rx_mutex_);
            complete = self->rpc_reassembler_.Push(flat, copied, &full_msg);
        }
        if (complete) {
            {
                std::lock_guard<std::mutex> lock(self->queue_mutex_);
                if (self->rpc_queue_.size() < 8) {
                    self->rpc_queue_.push_back(
                        {conn_handle, std::move(full_msg), false});
                }
            }
            if (self->worker_sem_ != nullptr) {
                xSemaphoreGive(self->worker_sem_);
            }
        }
        return 0;
    }

    if (attr_handle == self->stream_rx_val_handle_) {
        std::string full_msg;
        bool complete = false;
        {
            std::lock_guard<std::mutex> lock(self->rx_mutex_);
            complete = self->stream_reassembler_.Push(flat, copied, &full_msg);
        }
        if (complete) {
            // Dispatch onto worker task (12KB stack) instead of parsing JSON
            // inside the smaller NimBLE host task stack.
            {
                std::lock_guard<std::mutex> lock(self->queue_mutex_);
                if (self->rpc_queue_.size() < 16) {
                    self->rpc_queue_.push_back(
                        {conn_handle, std::move(full_msg), true});
                }
            }
            if (self->worker_sem_ != nullptr) {
                xSemaphoreGive(self->worker_sem_);
            }
        }
        return 0;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

void Note4CliBle::WorkerTaskEntry(void* arg) {
    auto* self = static_cast<Note4CliBle*>(arg);
    self->WorkerLoop();
    self->worker_running_.store(false, std::memory_order_release);
    vTaskSuspend(nullptr);
}

void Note4CliBle::WorkerLoop() {
    while (running_.load(std::memory_order_acquire)) {
        xSemaphoreTake(worker_sem_, portMAX_DELAY);
        while (running_.load(std::memory_order_acquire)) {
            PendingRpc item;
            {
                std::lock_guard<std::mutex> lock(queue_mutex_);
                if (rpc_queue_.empty()) {
                    break;
                }
                item = std::move(rpc_queue_.front());
                rpc_queue_.pop_front();
            }

            if (rpc_ == nullptr) {
                continue;
            }
            if (item.is_stream_push) {
                rpc_->HandleStreamPushJson(item.payload, nullptr, nullptr);
                continue;
            }
            const std::string resp = rpc_->HandleRpcEnvelope(
                item.payload, Note4CliTransportKind::kBle);
            SendRpcResponseFrames(item.conn_handle, resp);
        }
    }
}

void Note4CliBle::SendRpcResponseFrames(uint16_t conn_handle,
                                        const std::string& payload) {
    if (!connected_.load(std::memory_order_acquire) ||
        conn_handle == BLE_HS_CONN_HANDLE_NONE ||
        conn_handle != conn_handle_.load(std::memory_order_acquire)) {
        return;
    }

    const uint16_t att_mtu = mtu_.load(std::memory_order_acquire);
    const size_t max_att_val = (att_mtu > 3) ? (att_mtu - 3) : 20;
    const size_t max_chunk =
        std::clamp<size_t>((max_att_val > 5) ? (max_att_val - 5) : 15, 15, 160);

    const size_t total_len = payload.size();
    const size_t total_frames =
        (total_len == 0) ? 1 : ((total_len + max_chunk - 1) / max_chunk);

    std::vector<uint8_t> frame;
    frame.reserve(5 + max_chunk);

    for (size_t idx = 0; idx < total_frames; ++idx) {
        if (!connected_.load(std::memory_order_acquire)) {
            break;
        }
        const size_t offset = idx * max_chunk;
        const size_t chunk_len =
            (total_len == 0) ? 0 : std::min(max_chunk, total_len - offset);
        uint8_t flags = 0;
        if (idx == 0) flags |= Note4BleFrameReassembler::kFlagStart;
        if (idx + 1 == total_frames) flags |= Note4BleFrameReassembler::kFlagEnd;

        frame.resize(5 + chunk_len);
        frame[0] = flags;
        frame[1] = static_cast<uint8_t>(idx & 0xFF);
        frame[2] = static_cast<uint8_t>((idx >> 8) & 0xFF);
        frame[3] = static_cast<uint8_t>(chunk_len & 0xFF);
        frame[4] = static_cast<uint8_t>((chunk_len >> 8) & 0xFF);
        if (chunk_len > 0) {
            std::memcpy(frame.data() + 5, payload.data() + offset, chunk_len);
        }

        // Retry briefly if NimBLE mbuf pool is temporarily busy under burst traffic.
        for (int attempt = 0; attempt < 15; ++attempt) {
            struct os_mbuf* om =
                ble_hs_mbuf_from_flat(frame.data(), frame.size());
            if (om == nullptr) {
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            const int rc =
                ble_gatts_notify_custom(conn_handle, rpc_tx_val_handle_, om);
            if (rc == 0) {
                break;
            }
            if (rc == BLE_HS_ENOMEM) {
                vTaskDelay(pdMS_TO_TICKS(15));
                continue;
            }
            ESP_LOGW(kTag, "RPC_TX notify failed: rc=%d", rc);
            return;
        }
        if (total_frames > 1) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
}

void Note4CliBle::SendLogRawText(const std::string& text) {
    const uint16_t handle = conn_handle_.load(std::memory_order_acquire);
    if (handle == BLE_HS_CONN_HANDLE_NONE || text.empty()) {
        return;
    }
    const uint16_t att_mtu = mtu_.load(std::memory_order_acquire);
    const size_t max_chunk = std::max<size_t>(20, (att_mtu > 3) ? (att_mtu - 3) : 20);

    size_t offset = 0;
    while (offset < text.size()) {
        if (!connected_.load(std::memory_order_acquire)) {
            break;
        }
        const size_t n = std::min(max_chunk, text.size() - offset);
        struct os_mbuf* om = ble_hs_mbuf_from_flat(text.data() + offset, n);
        if (om == nullptr) {
            break;
        }
        const int rc = ble_gatts_notify_custom(handle, log_tx_val_handle_, om);
        if (rc != 0) {
            break;
        }
        offset += n;
    }
}
