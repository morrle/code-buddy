#ifndef NOTE4_LUNAR_H_
#define NOTE4_LUNAR_H_

#include <cstddef>
#include <cstdint>

struct Note4LunarDate {
    int year = 0;
    int month = 1;       // 1..12
    int day = 1;         // 1..30
    bool is_leap = false;
    bool valid = false;
};

// Convert Gregorian date (1900..2099) to Chinese lunar calendar date.
Note4LunarDate Note4SolarToLunar(int year, int month, int day);

// Format as "农历十月廿三" (or "十月廿三" when include_prefix is false).
void Note4FormatLunar(const Note4LunarDate& lunar, char* out, size_t out_size,
                      bool include_prefix = true);

// Short weekday string in Chinese: "周日", "周一", ..., "周六" (wday 0=Sun..6=Sat).
const char* Note4WeekdayShortZh(int tm_wday);

#endif  // NOTE4_LUNAR_H_
