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
    // Save only the fields touched by stock MV Bitmap.drawText so we avoid
    // copying CanvasStyle's path vectors and gradient stops on every text call.
    std::string savedFont = std::move(s.font);
    std::string savedAlign = std::move(s.textAlign);
    std::string savedBaseline = std::move(s.textBaseline);
    const float savedAlpha = s.globalAlpha;
    const float savedLineWidth = s.lineWidth;
    std::string savedLineJoin = std::move(s.lineJoin);
    std::string savedStrokeStyle = std::move(s.strokeStyle);
    const uint8_t savedSR = s.strokeR, savedSG = s.strokeG, savedSB = s.strokeB, savedSA = s.strokeA;
    std::string savedFillStyle = std::move(s.fillStyle);
    const uint8_t savedFR = s.fillR, savedFG = s.fillG, savedFB = s.fillB, savedFA = s.fillA;
    const bool savedHasGrad = s.hasGradientFill, savedHasPat = s.hasPatternFill;
    dom::Canvas *savedPat = s.patternCanvas;

    s.font = font;
    s.textAlign = align;
    s.textBaseline = "alphabetic";
    s.lineWidth = thickness;
    s.lineJoin = "round";
    s.strokeStyle = outline;
    parseColor(s.strokeStyle, s.strokeR, s.strokeG, s.strokeB, s.strokeA);
    s.fillStyle = fill;
    s.hasGradientFill = false;
    s.hasPatternFill = false;
    s.patternCanvas = nullptr;
    parseColor(s.fillStyle, s.fillR, s.fillG, s.fillB, s.fillA);

    const dom::RGBA strokeCol{s.strokeR, s.strokeG, s.strokeB, s.strokeA};
    const dom::RGBA fillCol{s.fillR, s.fillG, s.fillB,
                            (uint8_t)(s.fillA * savedAlpha)};
    drawTextFused(c, text, x, y, width, strokeCol, fillCol);

    s.font = std::move(savedFont);
    s.textAlign = std::move(savedAlign);
    s.textBaseline = std::move(savedBaseline);
    s.globalAlpha = savedAlpha;
    s.lineWidth = savedLineWidth;
    s.lineJoin = std::move(savedLineJoin);
    s.strokeStyle = std::move(savedStrokeStyle);
    s.strokeR = savedSR; s.strokeG = savedSG; s.strokeB = savedSB; s.strokeA = savedSA;
    s.fillStyle = std::move(savedFillStyle);
    s.fillR = savedFR; s.fillG = savedFG; s.fillB = savedFB; s.fillA = savedFA;
    s.hasGradientFill = savedHasGrad;
    s.hasPatternFill = savedHasPat;
    s.patternCanvas = savedPat;
}

} // namespace canvas2d
