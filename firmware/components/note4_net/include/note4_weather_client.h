#ifndef NOTE4_WEATHER_CLIENT_H_
#define NOTE4_WEATHER_CLIENT_H_

#include "esp_err.h"
#include "note4_data_types.h"

namespace note4_weather {

// Fetch current weather + 3-day forecast + AQI from Open-Meteo (free, no API key).
esp_err_t FetchOpenMeteo(double latitude, double longitude,
                         Note4WeatherSnapshot* out_snapshot,
                         int timeout_ms = 10000);

// Persist/restore last successful weather snapshot in NVS for offline fallback.
esp_err_t SaveCache(const Note4WeatherSnapshot& snapshot);
esp_err_t LoadCache(Note4WeatherSnapshot* out_snapshot);

}  // namespace note4_weather

#endif  // NOTE4_WEATHER_CLIENT_H_
