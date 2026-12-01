#ifndef NOTE4_PLUGIN_FORMAT_H_
#define NOTE4_PLUGIN_FORMAT_H_

#include <cstddef>
#include <cstdint>

// Single-file Zectrix NOTE4 Desktop Plugin Package Format (.n4p)
//
// Binary layout (little-endian):
//   [Note4PluginHeader (48 bytes)]
//   [manifest_json_size bytes of UTF-8 JSON]
//   [asset_count * Note4PluginAssetEntry (28 bytes each)]
//   [concatenated 1bpp MSB-first icon bitmaps]

namespace note4_plugin {

inline constexpr char kMagic[4] = {'N', '4', 'P', '1'};
inline constexpr uint16_t kFormatVersion = 1;
inline constexpr uint16_t kRuntimeApiVersion = 1;
inline constexpr size_t kMaxPackageBytes = 64 * 1024;  // 64 KB safety cap per plugin
inline constexpr size_t kMaxDesktopSlots = 8;

struct __attribute__((packed)) Header {
    char magic[4];
    uint16_t format_version;
    uint16_t min_api_version;
    uint32_t payload_size;
    uint32_t payload_crc32;
    char plugin_id[24];
    uint32_t manifest_json_size;
    uint32_t asset_count;
};

struct __attribute__((packed)) AssetEntry {
    char name[16];
    uint16_t width;
    uint16_t height;
    uint32_t offset;
    uint32_t byte_len;
};

static_assert(sizeof(Header) == 48, "Note4Plugin Header must be 48 bytes");
static_assert(sizeof(AssetEntry) == 28, "Note4Plugin AssetEntry must be 28 bytes");

// Standard IEEE 802.3 CRC32 (matches Python zlib.crc32).
inline uint32_t ComputeCrc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            const uint32_t mask = -(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

}  // namespace note4_plugin

#endif  // NOTE4_PLUGIN_FORMAT_H_
