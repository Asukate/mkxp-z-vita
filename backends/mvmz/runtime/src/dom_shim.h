#pragma once

#include <cstdint>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>
#include <unordered_map>

// Minimal DOM shim: every object the MV engine touches at boot.
// callbacks and state only, no rendering logic.

namespace dom {

struct Node;
struct Element;
struct Document;
struct Window;
struct Canvas;

// ---- callbacks ------------------------------------------------------------

using EventListener = std::function<void()>;
using XhrCallback = std::function<void()>;      // onload/onerror
using ImageCallback = std::function<void()>;   // load/error
using CanvasImageCallback = std::function<void(int /*texId*/)>;

// ---- Canvas 2D context state (CPU rasterizer) -----------------------------

struct RGBA { uint8_t r, g, b, a; };

struct GradientStop {
    float offset = 0.0f;
    RGBA color{0, 0, 0, 255};
};

// globalCompositeOperation as an enum: blendPixel runs per pixel, and a
// std::string compare there is measurably slow.
enum class Gco : uint8_t {
    SOURCE_OVER, LIGHTER, MULTIPLY, SCREEN, DIFFERENCE, DARKEN,
    COPY, SOURCE_ATOP, DESTINATION_IN, SUBTRACT, SATURATION, OTHER
};

struct CanvasStyle {
    std::string fillStyle = "#000000";
    std::string strokeStyle = "#000000";
    // cached parsed colors (rasterizer hot path; invalidated by setters)
    uint8_t fillR = 0, fillG = 0, fillB = 0, fillA = 255;
    uint8_t strokeR = 0, strokeG = 0, strokeB = 0, strokeA = 255;
    float globalAlpha = 1.0f;
    std::string globalCompositeOperation = "source-over";
    Gco gco = Gco::SOURCE_OVER;   // enum form used by the per-pixel blender
    std::string font = "28px GameFont";
    std::string textAlign = "start";
    std::string textBaseline = "alphabetic";
    float lineWidth = 1;
    std::string lineJoin = "miter";
    std::string lineCap = "butt";
    float miterLimit = 10;
    std::vector<float> lineDash;       // even length (setLineDash doubles odd lists)
    float lineDashOffset = 0;
    // Shadows and filters (canvas2d_effects.inc). shadowRGBA is the parsed
    // shadowColor (straight alpha); filter is a validated CSS filter list.
    std::string shadowColor = "rgba(0, 0, 0, 0)";
    RGBA shadowRGBA{0, 0, 0, 0};
    float shadowBlur = 0, shadowOffsetX = 0, shadowOffsetY = 0;
    std::string filter = "none";
    // Device offset of this canvas inside a larger one: set on the scratch
    // canvas an effect draws into, so path gradients and patterns (sampled
    // at device pixels) line up.
    int devOffX = 0, devOffY = 0;
    std::string imageSmoothingQuality = "low";
    std::string direction = "inherit";
    bool imageSmoothingEnabled = true;
    bool hasGradientFill = false;
    bool hasPatternFill = false;
    Canvas *patternCanvas = nullptr;
    bool patternRepeatX = true;
    bool patternRepeatY = true;
    // gradient coords (fill only)
    float gx0 = 0, gy0 = 0, gx1 = 0, gy1 = 0;
    bool gradientVertical = false;
    std::string gradColor0 = "#000000", gradColor1 = "#000000";
    // cached parsed gradient colors retained as first/last-stop fast data
    uint8_t gradR0 = 0, gradG0 = 0, gradB0 = 0, gradA0 = 255;
    uint8_t gradR1 = 0, gradG1 = 0, gradB1 = 0, gradA1 = 255;
    std::vector<GradientStop> gradientStops;
    // radial gradient (TerraxLighting createRadialGradient)
    float gradRadius0 = 0, gradRadius1 = 0;
    bool isRadial = false;
    // path state
    // Every point of the current path, in user space (the transform is
    // applied when the path is filled or stroked). subStart[i] is the index
    // of sub-path i's first point; subClosed[i] is set by closePath/rect.
    std::vector<float> pathX, pathY;
    std::vector<uint32_t> subStart;
    std::vector<uint8_t> subClosed;
    bool pathClosed = false;
    bool fillEvenOdd = false;          // the rule of the fill()/clip() being run
    bool clipping = false;
    float clipX = 0, clipY = 0, clipW = 0, clipH = 0;
    bool hasTransform = false;
    // affine matrix: sx' = m00*x + m10*y + m02, sy' = m01*x + m11*y + m12
    float m00 = 1, m01 = 0, m02 = 0;
    float m10 = 0, m11 = 1, m12 = 0;
};

struct Canvas {
    int width = 0, height = 0;
    std::vector<RGBA> pixels;          // premultiplied RGBA8888, row-major
    CanvasStyle state;
    std::vector<CanvasStyle> stack;
    bool dirty = true;
    int texId = -1;                    // assigned by renderer when uploaded
    std::string id;                    // 'GameCanvas' etc
    int offsetX = 0, offsetY = 0;      // for centering ('style.left/top' etc)
    float alpha = 1.0f;                // 'style.opacity'
    bool cssScreenBlend = false;       // 'style.mixBlendMode === "screen"'
    std::string cssMixBlendMode = "normal";
    int zIndex = 0;
    bool attachedToDOM = false;        // set when body.appendChild(canvas)
    bool preferCpu = false;            // stay CPU-drawn + plain GL_TEXTURE_2D (skip costly FBO creation)
    // Incremented by every real pixel mutation. Consumers can use it to
    // invalidate cached representations of this canvas.
    uint32_t version = 1;
    // Whole-canvas putImageData calls so far (frame players repeat them).
    uint32_t fullPuts = 0;
    // Render-thread synchronization metadata (written only on the main thread).
    uint32_t queuedFrame = 0;
    uint8_t hasGpuEntry = 0;
    uint8_t isTiledGpu = 0;
    uint8_t gpuTargetDirty = 0;
};

struct AudioElement {
    std::string url;
    bool exists = false;
    std::function<std::string(const std::string&)> canPlayType =
        [](const std::string&) { return ""; };
};

// Fonts are per-canvas byte-arrays so drawText can stay CPU-side.
using FontAtlasMap = std::unordered_map<std::string, void *>;

struct Document {
    std::string title = "";
    std::vector<Element *> scripts;    // script tags in insertion order
    Canvas *gameCanvas = nullptr;
    Canvas *hiddenCanvas = nullptr;
    std::vector<Canvas *> allCanvases;
    AudioElement *dummyAudio = nullptr;
    std::string bodyHtml = "";
};

struct Window {
    // host supplies these; JS side sees this object
    std::function<void()> onload = nullptr;
    int innerWidth = 816;
    int innerHeight = 624;
    std::string gameRoot;              // absolute path to www/
    Document doc;
};

} // namespace dom
