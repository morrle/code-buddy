#ifndef NOTE4_DATA_TYPES_H_
#define NOTE4_DATA_TYPES_H_

#include <array>
#include <cstdint>

struct Note4ForecastDay {
    char label[16] = {};     // e.g. "明天", "周四", "周五"
    char date_str[8] = {};   // e.g. "12/02"
    int wmo_code = 0;
    int temp_min = 0;
    int temp_max = 0;
};

struct Note4WeatherSnapshot {
    bool valid = false;
    int current_temp = 24;
    int current_humidity = 62;
    int current_wmo_code = 2;   // 2 = 多云
    int current_aqi = 38;
    bool aqi_valid = true;
    int64_t updated_epoch = 0;
    std::array<Note4ForecastDay, 3> forecast = {};
};

struct Note4QuoteSnapshot {
    bool valid = false;
    char text[128] = {};
    char author[48] = {};
    int64_t updated_epoch = 0;
};

#endif  // NOTE4_DATA_TYPES_H_
