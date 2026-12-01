#ifndef NOTE4_FONT_H_
#define NOTE4_FONT_H_

#include <cstdint>

struct Note4GlyphEntry {
    uint16_t codepoint;
    uint32_t offset;
    uint8_t width;
    uint8_t height;
    int8_t x_offset;
    int8_t y_offset;
    uint8_t advance;
};

struct Note4BitmapFont {
    uint8_t line_height;
    uint32_t glyph_count;
    const Note4GlyphEntry* entries;
    const uint8_t* bitmaps;
};

// Built-in fonts exposed via accessors (defined in note4_fonts.cc).
const Note4BitmapFont& Note4FontClock62();
const Note4BitmapFont& Note4FontTemp42();
const Note4BitmapFont& Note4FontNum15();
const Note4BitmapFont& Note4FontZh12();
const Note4BitmapFont& Note4FontZh14();

#endif  // NOTE4_FONT_H_
