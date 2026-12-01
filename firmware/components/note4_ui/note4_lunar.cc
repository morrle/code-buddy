#include "note4_lunar.h"

#include <cstdio>

namespace {

// Compact lunar calendar table for 1900..2099 (200 entries).
// Bits 19..16: leap month days (1=30, 0=29); bits 15..4: months 1..12 (1=30, 0=29);
// bits 3..0: leap month index (1..12, or 0 if none).
constexpr uint32_t kLunarInfo[200] = {
    0x04BD8, 0x04AE0, 0x0A570, 0x054D5, 0x0D260, 0x0D950, 0x16554, 0x056A0,
    0x09AD0, 0x055D2, 0x04AE0, 0x0A5B6, 0x0A4D0, 0x0D250, 0x1D255, 0x0B540,
    0x0D6A0, 0x0ADA2, 0x095B0, 0x14977, 0x04970, 0x0A4B0, 0x0B4B5, 0x06A50,
    0x06D40, 0x1AB54, 0x02B60, 0x09570, 0x052F2, 0x04970, 0x06566, 0x0D4A0,
    0x0EA50, 0x06E95, 0x05AD0, 0x02B60, 0x186E3, 0x092E0, 0x1C8D7, 0x0C950,
    0x0D4A0, 0x1D8A6, 0x0B550, 0x056A0, 0x1A5B4, 0x025D0, 0x092D0, 0x0D2B2,
    0x0A950, 0x0B557, 0x06CA0, 0x0B550, 0x15355, 0x04DA0, 0x0A5B0, 0x14573,
    0x052B0, 0x0A9A8, 0x0E950, 0x06AA0, 0x0AEA6, 0x0AB50, 0x04B60, 0x0AAE4,
    0x0A570, 0x05260, 0x0F263, 0x0D950, 0x05B57, 0x056A0, 0x096D0, 0x04DD5,
    0x04AD0, 0x0A4D0, 0x0D4D4, 0x0D250, 0x0D558, 0x0B540, 0x0B6A0, 0x195A6,
    0x095B0, 0x049B0, 0x0A974, 0x0A4B0, 0x0B27A, 0x06A50, 0x06D40, 0x0AF46,
    0x0AB60, 0x09570, 0x04AF5, 0x04970, 0x064B0, 0x074A3, 0x0EA50, 0x06B58,
    0x055C0, 0x0AB60, 0x096D5, 0x092E0,
    // 2000..2099
    0x0C960, 0x0D954, 0x0D4A0, 0x0DA50, 0x07552, 0x056A0, 0x0ABB7, 0x025D0,
    0x092D0, 0x0CAB5, 0x0A950, 0x0B4A0, 0x0BAA4, 0x0AD50, 0x055D9, 0x04BA0,
    0x0A5B0, 0x15176, 0x052B0, 0x0A930, 0x07954, 0x06AA0, 0x0AD50, 0x05B52,
    0x04B60, 0x0A6E6, 0x0A4E0, 0x0D260, 0x0EA65, 0x0D530, 0x05AA0, 0x076A3,
    0x096D0, 0x04AFB, 0x04AD0, 0x0A4D0, 0x1D0B6, 0x0D250, 0x0D520, 0x0DD45,
    0x0B5A0, 0x056D0, 0x055B2, 0x049B0, 0x0A577, 0x0A4B0, 0x0AA50, 0x1B255,
    0x06D20, 0x0ADA0, 0x14B63, 0x09370, 0x049F8, 0x04970, 0x064B0, 0x168A6,
    0x0EA50, 0x06B20, 0x1A6C4, 0x0AAE0, 0x0A2E0, 0x0D2E3, 0x0C960, 0x0D557,
    0x0D4A0, 0x0DA50, 0x05D55, 0x056A0, 0x0A6D0, 0x055D4, 0x052D0, 0x0A9B8,
    0x0A950, 0x0B4A0, 0x0B6A6, 0x0AD50, 0x055A0, 0x0ABA4, 0x0A5B0, 0x052B0,
    0x0B273, 0x06930, 0x07337, 0x06AA0, 0x0AD50, 0x14B55, 0x04B60, 0x0A570,
    0x054E4, 0x0D160, 0x0E968, 0x0D520, 0x0DAA0, 0x16AA6, 0x056D0, 0x04AE0,
    0x0A9D4, 0x0A2D0, 0x0D150, 0x0F252,
};

// Days from civil date using Howard Hinnant's algorithm.
int64_t DaysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2 ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

int LeapMonth(int year) {
    return static_cast<int>(kLunarInfo[year - 1900] & 0xFU);
}

int LeapDays(int year) {
    if (LeapMonth(year) == 0) {
        return 0;
    }
    return (kLunarInfo[year - 1900] & 0x10000U) ? 30 : 29;
}

int MonthDays(int year, int month) {
    return (kLunarInfo[year - 1900] & (0x10000U >> month)) ? 30 : 29;
}

int YearDays(int year) {
    int sum = 348;
    const uint32_t info = kLunarInfo[year - 1900];
    for (uint32_t mask = 0x8000U; mask > 0x8U; mask >>= 1) {
        if ((info & mask) != 0) {
            sum += 1;
        }
    }
    return sum + LeapDays(year);
}

constexpr const char* kMonthNames[12] = {
    "正月", "二月", "三月", "四月", "五月", "六月",
    "七月", "八月", "九月", "十月", "冬月", "腊月",
};

constexpr const char* kDayNames[30] = {
    "初一", "初二", "初三", "初四", "初五", "初六", "初七", "初八", "初九", "初十",
    "十一", "十二", "十三", "十四", "十五", "十六", "十七", "十八", "十九", "二十",
    "廿一", "廿二", "廿三", "廿四", "廿五", "廿六", "廿七", "廿八", "廿九", "三十",
};

constexpr const char* kWeekdays[7] = {
    "周日", "周一", "周二", "周三", "周四", "周五", "周六",
};

}  // namespace

Note4LunarDate Note4SolarToLunar(int year, int month, int day) {
    Note4LunarDate res;
    if (year < 1900 || year > 2099 || month < 1 || month > 12 ||
        day < 1 || day > 31) {
        return res;
    }

    const int64_t base = DaysFromCivil(1900, 1, 31);
    int64_t offset = DaysFromCivil(year, static_cast<unsigned>(month),
                                   static_cast<unsigned>(day)) -
                     base;
    if (offset < 0) {
        return res;
    }

    int ly = 1900;
    while (ly < 2100) {
        const int yd = YearDays(ly);
        if (offset < yd) {
            break;
        }
        offset -= yd;
        ++ly;
    }
    if (ly >= 2100) {
        return res;
    }

    const int leap = LeapMonth(ly);
    bool is_leap = false;
    int lm = 1;
    while (lm <= 12) {
        int md = 0;
        if (leap > 0 && lm == leap + 1 && !is_leap) {
            --lm;
            is_leap = true;
            md = LeapDays(ly);
        } else {
            md = MonthDays(ly, lm);
        }
        if (offset < md) {
            break;
        }
        offset -= md;
        if (is_leap && lm == leap) {
            is_leap = false;
        }
        ++lm;
    }

    res.year = ly;
    res.month = lm;
    res.day = static_cast<int>(offset) + 1;
    res.is_leap = is_leap;
    res.valid = (res.month >= 1 && res.month <= 12 && res.day >= 1 && res.day <= 30);
    return res;
}

void Note4FormatLunar(const Note4LunarDate& lunar, char* out, size_t out_size,
                      bool include_prefix) {
    if (out == nullptr || out_size == 0) {
        return;
    }
    if (!lunar.valid) {
        std::snprintf(out, out_size, "%s", include_prefix ? "农历--" : "--");
        return;
    }
    std::snprintf(out, out_size, "%s%s%s%s",
                  include_prefix ? "农历" : "",
                  lunar.is_leap ? "闰" : "",
                  kMonthNames[lunar.month - 1],
                  kDayNames[lunar.day - 1]);
}

const char* Note4WeekdayShortZh(int tm_wday) {
    if (tm_wday < 0 || tm_wday > 6) {
        return "周一";
    }
    return kWeekdays[tm_wday];
}
