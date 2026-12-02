#ifndef NOTE4_ED25519_H_
#define NOTE4_ED25519_H_

#include <cstddef>
#include <cstdint>
#include <string>

namespace note4_ed25519 {

constexpr size_t kSeedBytes = 32;
constexpr size_t kPublicKeyBytes = 32;
constexpr size_t kSignatureBytes = 64;

// Derive the 32-byte Ed25519 public key from a 32-byte private seed (RFC 8032).
void DerivePublicKey(const uint8_t seed[kSeedBytes],
                     uint8_t out_pub[kPublicKeyBytes]);

// Produce a 64-byte RFC 8032 PureEdDSA (Ed25519) signature over `msg`.
void Sign(const uint8_t* msg, size_t msg_len, const uint8_t seed[kSeedBytes],
          uint8_t out_sig[kSignatureBytes]);

// Decode a 64-char hex string into a 32-byte seed. Returns false if invalid.
bool DecodeSeedHex(const char* hex, uint8_t out_seed[kSeedBytes]);

// Encode raw bytes as unpadded Base64URL (RFC 4648 Section 5).
std::string Base64UrlEncode(const uint8_t* data, size_t len);

// Build a QWeather EdDSA JWT ("<b64url(header)>.<b64url(payload)>.<b64url(sig)>").
// Header:  {"alg":"EdDSA","kid":"<key_id>"}
// Payload: {"iss":"<developer_id>","sub":"<project_id>","iat":<now-30>,"exp":<now+900>}
bool BuildQWeatherJwt(const char* developer_id, const char* project_id,
                      const char* key_id, const uint8_t seed[kSeedBytes],
                      int64_t now_epoch, std::string* out_jwt);

}  // namespace note4_ed25519

#endif  // NOTE4_ED25519_H_
