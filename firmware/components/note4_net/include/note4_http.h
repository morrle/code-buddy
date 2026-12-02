#ifndef NOTE4_HTTP_H_
#define NOTE4_HTTP_H_

#include <cstddef>
#include <string>

#include "esp_err.h"

namespace note4_http {

// Perform a synchronous HTTP/HTTPS GET request with TLS root CA bundle
// verification, optional Bearer Authorization header, transparent gzip
// decompression, and bounded response body collection.
esp_err_t Get(const char* url, std::string* out_body, int timeout_ms = 10000,
              size_t max_body_bytes = 16384,
              const char* bearer_token = nullptr);

}  // namespace note4_http

#endif  // NOTE4_HTTP_H_
