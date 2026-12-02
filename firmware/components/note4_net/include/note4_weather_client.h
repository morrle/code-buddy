#ifndef NOTE4_WEATHER_CLIENT_H_
#define NOTE4_WEATHER_CLIENT_H_

#include "esp_err.h"
#include "note4_config.h"
#include "note4_data_types.h"

namespace note4_weather {

// Fetch current weather, 3-day forecast, and optional AQI from QWeather (和风天气)
// using Ed25519 JWT authentication (`Authorization: Bearer <JWT>`).
// Returns ESP_ERR_INVALID_STATE if QWeather JWT credentials have not been
// configured via CLI yet.
esp_err_t FetchWeather(const Note4Config& config,
                       Note4WeatherSnapshot* out_snapshot,
                       int timeout_ms = 10000);

// Persist/restore last successful weather snapshot in NVS for offline fallback.
esp_err_t SaveCache(const Note4WeatherSnapshot& snapshot);
esp_err_t LoadCache(Note4WeatherSnapshot* out_snapshot);

}  // namespace note4_weather

#endif  // NOTE4_WEATHER_CLIENT_H_
