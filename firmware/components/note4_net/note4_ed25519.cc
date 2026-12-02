#include "note4_ed25519.h"

#include <cstdio>
#include <cstring>

#ifdef NOTE4_ED25519_HOST_TEST
#include <CommonCrypto/CommonDigest.h>
#include <cstdlib>
#else
#include "esp_heap_caps.h"
#include "mbedtls/sha512.h"
#endif

namespace note4_ed25519 {

namespace {

using gf = int64_t[16];

// Heap/PSRAM scratch buffers so Ed25519 signing never consumes >3KB of task stack.
struct Ed25519Scratch {
    gf p[4];
    gf q[4];
    gf a, b, c, d, t, e, f, g, h;
    gf tx, ty, zi;
    int64_t x[64];
    uint8_t digest[64];
    uint8_t r[64];
    uint8_t hram[64];
    uint8_t pub[32];
};

Ed25519Scratch* AllocScratch() {
#ifdef NOTE4_ED25519_HOST_TEST
    return static_cast<Ed25519Scratch*>(std::calloc(1, sizeof(Ed25519Scratch)));
#else
    return static_cast<Ed25519Scratch*>(heap_caps_calloc_prefer(
        1, sizeof(Ed25519Scratch), 2,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT));
#endif
}

void FreeScratch(Ed25519Scratch* s) {
    if (s == nullptr) return;
    std::memset(s, 0, sizeof(Ed25519Scratch));
#ifdef NOTE4_ED25519_HOST_TEST
    std::free(s);
#else
    heap_caps_free(s);
#endif
}

// Field constants for Curve25519 / Ed25519 (p = 2^255 - 19)
// Each gf[i] holds a signed limb with radix 2^16.
constexpr gf kGf0 = {0};
constexpr gf kGf1 = {1};
// d = -121665 / 121666 mod p
constexpr gf kD = {0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
                   0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203};
// 2*d mod p
constexpr gf kD2 = {0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
                    0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406};
// Base point B = (X, Y)
constexpr gf kX = {0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
                   0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169};
constexpr gf kY = {0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
                   0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666};

// Group order L = 2^252 + 27742317777372353535851937790883648493 (little-endian bytes)
constexpr uint8_t kL[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
    0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
};

void Sha512(const uint8_t* a, size_t a_len,
            const uint8_t* b, size_t b_len,
            const uint8_t* c, size_t c_len,
            uint8_t out[64]) {
#ifdef NOTE4_ED25519_HOST_TEST
    CC_SHA512_CTX ctx;
    CC_SHA512_Init(&ctx);
    if (a != nullptr && a_len > 0) CC_SHA512_Update(&ctx, a, static_cast<CC_LONG>(a_len));
    if (b != nullptr && b_len > 0) CC_SHA512_Update(&ctx, b, static_cast<CC_LONG>(b_len));
    if (c != nullptr && c_len > 0) CC_SHA512_Update(&ctx, c, static_cast<CC_LONG>(c_len));
    CC_SHA512_Final(out, &ctx);
#else
    mbedtls_sha512_context ctx;
    mbedtls_sha512_init(&ctx);
    mbedtls_sha512_starts(&ctx, 0 /* is384 = false -> SHA-512 */);
    if (a != nullptr && a_len > 0) mbedtls_sha512_update(&ctx, a, a_len);
    if (b != nullptr && b_len > 0) mbedtls_sha512_update(&ctx, b, b_len);
    if (c != nullptr && c_len > 0) mbedtls_sha512_update(&ctx, c, c_len);
    mbedtls_sha512_finish(&ctx, out);
    mbedtls_sha512_free(&ctx);
#endif
}

void Set25519(gf r, const gf a) {
    for (int i = 0; i < 16; ++i) r[i] = a[i];
}

void Car25519(gf o) {
    for (int i = 0; i < 16; ++i) {
        o[i] += (1LL << 16);
        const int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

void Sel25519(gf p, gf q, int b) {
    const int64_t c = ~(static_cast<int64_t>(b) - 1);
    for (int i = 0; i < 16; ++i) {
        const int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

void Pack25519(uint8_t o[32], const gf n) {
    gf t, m;
    for (int i = 0; i < 16; ++i) t[i] = n[i];
    Car25519(t);
    Car25519(t);
    Car25519(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        const int b = static_cast<int>((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        Sel25519(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i] = static_cast<uint8_t>(t[i] & 0xff);
        o[2 * i + 1] = static_cast<uint8_t>(t[i] >> 8);
    }
}

void A(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}

void Z(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}

void M(gf o, const gf a, const gf b) {
    int64_t t[31] = {};
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; ++i) {
        t[i] += 38 * t[i + 16];
    }
    for (int i = 0; i < 16; ++i) o[i] = t[i];
    Car25519(o);
    Car25519(o);
}

void S(gf o, const gf a) { M(o, a, a); }

void Inv25519(gf o, const gf i) {
    gf c;
    for (int a = 0; a < 16; ++a) c[a] = i[a];
    for (int a = 253; a >= 0; --a) {
        S(c, c);
        if (a != 2 && a != 4) M(c, c, i);
    }
    for (int a = 0; a < 16; ++a) o[a] = c[a];
}

uint8_t Par25519(const gf a) {
    uint8_t d[32];
    Pack25519(d, a);
    return d[0] & 1;
}

void Add(gf p[4], gf q[4], Ed25519Scratch* ws) {
    Z(ws->a, p[1], p[0]);
    Z(ws->t, q[1], q[0]);
    M(ws->a, ws->a, ws->t);
    A(ws->b, p[0], p[1]);
    A(ws->t, q[0], q[1]);
    M(ws->b, ws->b, ws->t);
    M(ws->c, p[3], q[3]);
    M(ws->c, ws->c, kD2);
    M(ws->d, p[2], q[2]);
    A(ws->d, ws->d, ws->d);
    Z(ws->e, ws->b, ws->a);
    Z(ws->f, ws->d, ws->c);
    A(ws->g, ws->d, ws->c);
    A(ws->h, ws->b, ws->a);

    M(p[0], ws->e, ws->f);
    M(p[1], ws->h, ws->g);
    M(p[2], ws->g, ws->f);
    M(p[3], ws->e, ws->h);
}

void CSwap(gf p[4], gf q[4], uint8_t b) {
    for (int i = 0; i < 4; ++i) {
        Sel25519(p[i], q[i], b);
    }
}

void PackPoint(uint8_t r[32], gf p[4], Ed25519Scratch* ws) {
    Inv25519(ws->zi, p[2]);
    M(ws->tx, p[0], ws->zi);
    M(ws->ty, p[1], ws->zi);
    Pack25519(r, ws->ty);
    r[31] ^= static_cast<uint8_t>(Par25519(ws->tx) << 7);
}

void ScalarMult(gf p[4], gf q[4], const uint8_t s[32], Ed25519Scratch* ws) {
    Set25519(p[0], kGf0);
    Set25519(p[1], kGf1);
    Set25519(p[2], kGf1);
    Set25519(p[3], kGf0);
    for (int i = 255; i >= 0; --i) {
        const uint8_t b = (s[i / 8] >> (i & 7)) & 1;
        CSwap(p, q, b);
        Add(q, p, ws);
        Add(p, p, ws);
        CSwap(p, q, b);
    }
}

void ScalarBase(gf p[4], const uint8_t s[32], Ed25519Scratch* ws) {
    Set25519(ws->q[0], kX);
    Set25519(ws->q[1], kY);
    Set25519(ws->q[2], kGf1);
    M(ws->q[3], kX, kY);
    ScalarMult(p, ws->q, s, ws);
}

void ModL(uint8_t r[32], int64_t x[64]) {
    for (int i = 63; i >= 32; --i) {
        int64_t carry = 0;
        for (int j = i - 32; j < i - 12; ++j) {
            x[j] += carry - 16 * x[i] * kL[j - (i - 32)];
            carry = (x[j] + 128) >> 8;
            x[j] -= carry << 8;
        }
        x[i - 12] += carry;
        x[i] = 0;
    }
    int64_t carry = 0;
    for (int j = 0; j < 32; ++j) {
        x[j] += carry - (x[31] >> 4) * kL[j];
        carry = x[j] >> 8;
        x[j] &= 255;
    }
    for (int j = 0; j < 32; ++j) {
        x[j] -= carry * kL[j];
    }
    for (int i = 0; i < 32; ++i) {
        x[i + 1] += x[i] >> 8;
        r[i] = static_cast<uint8_t>(x[i] & 255);
    }
}

void Reduce64(uint8_t r[64], int64_t x[64]) {
    for (int i = 0; i < 64; ++i) x[i] = r[i];
    std::memset(r, 0, 64);
    ModL(r, x);
}

int HexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

}  // namespace

void DerivePublicKey(const uint8_t seed[kSeedBytes],
                     uint8_t out_pub[kPublicKeyBytes]) {
    Ed25519Scratch* ws = AllocScratch();
    if (ws == nullptr) {
        std::memset(out_pub, 0, kPublicKeyBytes);
        return;
    }
    Sha512(seed, kSeedBytes, nullptr, 0, nullptr, 0, ws->digest);
    ws->digest[0] &= 248;
    ws->digest[31] &= 127;
    ws->digest[31] |= 64;

    ScalarBase(ws->p, ws->digest, ws);
    PackPoint(out_pub, ws->p, ws);
    FreeScratch(ws);
}

void Sign(const uint8_t* msg, size_t msg_len, const uint8_t seed[kSeedBytes],
          uint8_t out_sig[kSignatureBytes]) {
    Ed25519Scratch* ws = AllocScratch();
    if (ws == nullptr) {
        std::memset(out_sig, 0, kSignatureBytes);
        return;
    }

    // 1. Expand 32-byte seed -> (scalar a in digest[0..31], nonce prefix in digest[32..63])
    Sha512(seed, kSeedBytes, nullptr, 0, nullptr, 0, ws->digest);
    ws->digest[0] &= 248;
    ws->digest[31] &= 127;
    ws->digest[31] |= 64;

    // 2. Public key A = a * B
    ScalarBase(ws->p, ws->digest, ws);
    PackPoint(ws->pub, ws->p, ws);

    // 3. Deterministic nonce r = SHA-512(prefix || msg) mod L
    Sha512(ws->digest + 32, 32, msg, msg_len, nullptr, 0, ws->r);
    Reduce64(ws->r, ws->x);

    // 4. R = r * B -> out_sig[0..31]
    ScalarBase(ws->p, ws->r, ws);
    PackPoint(out_sig, ws->p, ws);

    // 5. k = SHA-512(R || A || msg) mod L
    Sha512(out_sig, 32, ws->pub, 32, msg, msg_len, ws->hram);
    Reduce64(ws->hram, ws->x);

    // 6. S = (r + k * a) mod L -> out_sig[32..63]
    std::memset(ws->x, 0, sizeof(ws->x));
    for (int i = 0; i < 32; ++i) {
        ws->x[i] = static_cast<int64_t>(ws->r[i]);
    }
    for (int i = 0; i < 32; ++i) {
        for (int j = 0; j < 32; ++j) {
            ws->x[i + j] += static_cast<int64_t>(ws->hram[i]) *
                            static_cast<int64_t>(ws->digest[j]);
        }
    }
    ModL(out_sig + 32, ws->x);
    FreeScratch(ws);
}

bool DecodeSeedHex(const char* hex, uint8_t out_seed[kSeedBytes]) {
    if (hex == nullptr || out_seed == nullptr ||
        std::strlen(hex) != kSeedBytes * 2) {
        return false;
    }
    for (size_t i = 0; i < kSeedBytes; ++i) {
        const int hi = HexNibble(hex[i * 2]);
        const int lo = HexNibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out_seed[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string Base64UrlEncode(const uint8_t* data, size_t len) {
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= len) {
        const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) |
                           (static_cast<uint32_t>(data[i + 1]) << 8) |
                           static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back(kTable[(v >> 6) & 0x3F]);
        out.push_back(kTable[v & 0x3F]);
        i += 3;
    }
    const size_t rem = len - i;
    if (rem == 1) {
        const uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
    } else if (rem == 2) {
        const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) |
                           (static_cast<uint32_t>(data[i + 1]) << 8);
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back(kTable[(v >> 6) & 0x3F]);
    }
    return out;
}

bool BuildQWeatherJwt(const char* developer_id, const char* project_id,
                      const char* key_id, const uint8_t seed[kSeedBytes],
                      int64_t now_epoch, std::string* out_jwt) {
    if (developer_id == nullptr || developer_id[0] == '\0' ||
        project_id == nullptr || project_id[0] == '\0' ||
        key_id == nullptr || key_id[0] == '\0' ||
        seed == nullptr || out_jwt == nullptr || now_epoch < 1700000000LL) {
        return false;
    }

    char header_json[128] = {};
    const int hlen = std::snprintf(
        header_json, sizeof(header_json),
        "{\"alg\":\"EdDSA\",\"kid\":\"%s\"}", key_id);
    if (hlen <= 0 || static_cast<size_t>(hlen) >= sizeof(header_json)) {
        return false;
    }

    const int64_t iat = now_epoch - 30;
    const int64_t exp = now_epoch + 900;
    char payload_json[256] = {};
    const int plen = std::snprintf(
        payload_json, sizeof(payload_json),
        "{\"iss\":\"%s\",\"sub\":\"%s\",\"iat\":%lld,\"exp\":%lld}",
        developer_id, project_id, static_cast<long long>(iat),
        static_cast<long long>(exp));
    if (plen <= 0 || static_cast<size_t>(plen) >= sizeof(payload_json)) {
        return false;
    }

    std::string signing_input =
        Base64UrlEncode(reinterpret_cast<const uint8_t*>(header_json),
                        static_cast<size_t>(hlen));
    signing_input.push_back('.');
    signing_input +=
        Base64UrlEncode(reinterpret_cast<const uint8_t*>(payload_json),
                        static_cast<size_t>(plen));

    uint8_t sig[kSignatureBytes] = {};
    Sign(reinterpret_cast<const uint8_t*>(signing_input.data()),
         signing_input.size(), seed, sig);

    out_jwt->clear();
    out_jwt->reserve(signing_input.size() + 1 + 86);
    *out_jwt = signing_input;
    out_jwt->push_back('.');
    *out_jwt += Base64UrlEncode(sig, sizeof(sig));
    return true;
}

}  // namespace note4_ed25519
