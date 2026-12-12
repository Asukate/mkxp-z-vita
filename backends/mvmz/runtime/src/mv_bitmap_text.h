#pragma once

#include "canvas2d.h"
#include <utility>

namespace canvas2d {

// Equivalent to stock MV Bitmap.drawText's save, stroke, fill and restore.
// No callbacks while state is temporary. The JS context retains the original
// pattern owner throughout, even with a pattern selected before the draw.
inline void drawBitmapText(dom::Canvas *c, const std::string &text, float x, float y,
                           float width, const std::string &font, const std::string &align,
                           const std::string &outline, float thickness, const std::string &fill) {
    auto &s = c->state;
    auto saved = s;
    s.font = font;
    s.textAlign = align;
    s.textBaseline = "alphabetic";
    s.globalAlpha = 1;
    s.lineWidth = thickness;
    s.lineJoin = "round";
    s.strokeStyle = outline;
    parseColor(s.strokeStyle, s.strokeR, s.strokeG, s.strokeB, s.strokeA);
    strokeText(c, text, x, y, width);
    s.globalAlpha = saved.globalAlpha;
    s.fillStyle = fill;
    s.hasGradientFill = false;
    s.hasPatternFill = false;
    s.patternCanvas = nullptr;
    parseColor(s.fillStyle, s.fillR, s.fillG, s.fillB, s.fillA);
    fillText(c, text, x, y, width);
    s = std::move(saved);
}

} // namespace canvas2d
