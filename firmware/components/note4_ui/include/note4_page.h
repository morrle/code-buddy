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

    // Optional in-page navigation on short-press UP (-1) / DOWN (+1).
    // Returns true if the page handled the event and needs a partial redraw.
    virtual bool OnUpDownClick(int delta) {
        (void)delta;
        return false;
    }

    // Optional in-page action on double-click OK (e.g. clear completed tasks).
    // Returns true if the page handled the event and needs a partial redraw.
    virtual bool OnOkDoubleClick() { return false; }

    // Optional periodic partial refresh hook (e.g. local elapsed timers on
    // live-pushed desktops). Only polled while this page is actively shown.
    virtual bool NeedsPeriodicPartialRefresh(int64_t now_us,
                                             int64_t* out_interval_us) const {
        (void)now_us;
        (void)out_interval_us;
        return false;
    }
};

#endif  // NOTE4_PAGE_H_
