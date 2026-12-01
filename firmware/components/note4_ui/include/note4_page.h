#ifndef NOTE4_PAGE_H_
#define NOTE4_PAGE_H_

#include "note4_canvas.h"

class Note4Page {
public:
    virtual ~Note4Page() = default;

    // Stable page identifier (e.g. "weather", "quote").
    virtual const char* id() const = 0;

    // Short label shown in the status bar left slot (optional, may be nullptr).
    virtual const char* status_label() const { return nullptr; }

    // Render page content inside content_rect (below the fixed top status bar).
    virtual void Render(Note4Canvas& canvas, const Note4Rect& content_rect) = 0;
};

#endif  // NOTE4_PAGE_H_
