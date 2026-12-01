#ifndef NOTE4_PAGE_H_
#define NOTE4_PAGE_H_

#include "note4_canvas.h"
#include "zectrix_board.h"

class Note4Page {
public:
    virtual ~Note4Page() = default;

    // Stable page identifier (e.g. "weather", "quote").
    virtual const char* id() const = 0;

    // Short ASCII label shown in the status bar left slot (optional, may be nullptr).
    virtual const char* status_label() const { return nullptr; }

    // Render page content inside content_rect (below the fixed top status bar).
    virtual void Render(Note4Canvas& canvas, const Note4Rect& content_rect) = 0;

    // Handle a physical button event when this page is active.
    // Return true if the page content changed and needs a screen refresh.
    virtual bool OnButton(const ZectrixButtonEvent& event) {
        (void)event;
        return false;
    }
};

#endif  // NOTE4_PAGE_H_
