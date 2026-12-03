#ifndef NOTE4_QUOTE_CLIENT_H_
#define NOTE4_QUOTE_CLIENT_H_

#include "esp_err.h"
#include "note4_data_types.h"

namespace note4_quote {

// Fetch a concise Chinese inspiring quote / classic poem line online.
// Primary: Hitokoto (v1.hitokoto.cn, max_length=16); Fallback: Jinrishici.
esp_err_t FetchOnlineQuote(Note4QuoteSnapshot* out_quote,
                           int timeout_ms = 10000);

// Persist/restore latest online quote in NVS for offline continuity.
esp_err_t SaveCache(const Note4QuoteSnapshot& quote);
esp_err_t LoadCache(Note4QuoteSnapshot* out_quote);

// Returns true when system local clock is synced (year >= 2024).
bool IsSystemTimeValid();

// Returns true if `quote` is valid and was already fetched on today's local
// calendar date, so callers can skip redundant network requests until tomorrow.
bool IsCacheFreshForToday(const Note4QuoteSnapshot& quote);

}  // namespace note4_quote

#endif  // NOTE4_QUOTE_CLIENT_H_
