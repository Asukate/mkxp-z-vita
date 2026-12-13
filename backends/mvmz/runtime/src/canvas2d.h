#pragma once

#include "dom_shim.h"
#include <string>
#include <vector>
#include <unordered_map>

// CPU rasterizer implementing the subset of Canvas2D the MV engine uses:
//   fillRect, clearRect, drawImage (with 4/8/9-arg forms), putImageData,
//   getImageData, save/restore, globalAlpha/composite, gradients,
//   beginPath/rect/arc/clip, fillText/strokeText via stb_truetype.
//
// All drawing is done in canvas-local coordinates; the renderer uploads the
// finished pixel buffer as a GL texture each frame (see _setDirty).

namespace canvas2d {

struct Stats {
    uint64_t fillRectCalls = 0;
    uint64_t clearRectCalls = 0;
    uint64_t drawImageCalls = 0;
    uint64_t putImageDataCalls = 0;
    uint64_t textCalls = 0;
    uint64_t pathCalls = 0;
    uint64_t strokeCalls = 0;

    uint64_t gpuFillRect = 0;
    uint64_t gpuClearRect = 0;
    uint64_t gpuDrawImage = 0;
    uint64_t gpuPutImageData = 0;
    uint64_t gpuText = 0;
    uint64_t gpuPath = 0;
    uint64_t gpuStroke = 0;

    uint64_t fullReadbacks = 0;
    uint64_t partialReadbacks = 0;
    uint64_t readbackPixels = 0;

    // Time spent inside the native draw calls (microseconds).
    uint64_t fillRectUs = 0;
    uint64_t clearRectUs = 0;
    uint64_t drawImageUs = 0;

    // Batched sprite draws (drawImageBatch): items, batches, GPU draw calls.
    uint64_t batchItems = 0;
    uint64_t batchCalls = 0;
    uint64_t batchGlDraws = 0;
};

// One axis-aligned clear rectangle for clearAndDrawImageBatch.
struct ClearRect {
    int x = 0, y = 0, w = 0, h = 0;
};

// One queued drawImage with the context state it was issued under:
// setTransform(m[0..5]), globalAlpha, globalCompositeOperation.
struct DrawItem {
    const dom::Canvas *src = nullptr;
    int sx = 0, sy = 0, sw = 0, sh = 0, dx = 0, dy = 0, dw = 0, dh = 0;
    float m[6] = {1, 0, 0, 1, 0, 0};
    float alpha = 1;
    dom::Gco gco = dom::Gco::SOURCE_OVER;
};

// One additive radial light (white -> color1 at brightness -> black at r1)
// drawn into a cleared lightmask canvas in a single GPU pass.
struct RadialLightItem {
    float cx = 0, cy = 0, r0 = 0, r1 = 0;
    float r = 1, g = 1, b = 1;
    float brightness = 0;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

const Stats &stats();
void resetStats();

struct TextGlyph {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
};

struct TextRun {
    const uint8_t *atlasPixels = nullptr;
    int atlasWidth = 0;
    int atlasHeight = 0;
    dom::RGBA color{255, 255, 255, 255};
    std::vector<TextGlyph> glyphs;
    // The atlas gains glyphs as new characters are drawn: version goes up by
    // one per change, with the changed rows in [dirtyY0, dirtyY1) since the
    // previous run of this atlas; any other jump means upload all of it.
    uint32_t atlasVersion = 0;
    int dirtyY0 = 0, dirtyY1 = 0;
};

struct PrepackedTile {
    int tw = 0;
    int th = 0;
    uint8_t texFmt = 0;
    std::vector<uint8_t> packed16;
};

class Backend {
public:
    virtual ~Backend() = default;

    virtual void canvasCreated(dom::Canvas *c) {}
    // A decoded image (premultiplied pixels in place) is about to get its
    // first texture. Backends may store that texture in a smaller format.
    virtual void imageLoading(dom::Canvas *c) {}
    // True when the backend can hold a new, fully transparent canvas without
    // CPU pixels (it fills its texture itself). CPU paths still get a zeroed
    // buffer through syncToCpu() when they need one.
    virtual bool lazyBlankCanvases() { return false; }
    // A freshly decoded image has been uploaded successfully. Backends may
    // replace its CPU pixels with an exact, restorable representation.
    // When encodedData/encodedSize are provided, the original compressed image
    // bytes can be retained directly without re-running zlib deflate on raw RGBA.
    virtual void imageDecoded(dom::Canvas *c, const uint8_t *encodedData = nullptr,
                              size_t encodedSize = 0) {}
    // Upload a decoded image that was already classified and packed to 16-bit
    // on a worker thread, avoiding main-thread scan/pack overhead.
    // Optional texW/texH (< c->width/c->height) store a downscaled GPU texture
    // while keeping the canvas's logical dimensions unchanged.
    virtual bool uploadPrepackedImage(dom::Canvas *c, uint8_t texFmt,
                                      const uint8_t *packed16, size_t packedBytes,
                                      const uint8_t *encodedData, size_t encodedSize,
                                      int texW = 0, int texH = 0) {
        return false;
    }
    // Upload a large tiled image whose 512x512 16-bit tiles were already
    // decoded, premultiplied, classified, and packed on a worker thread.
    // The backend may take ownership of the buffers on success.
    virtual bool uploadPrepackedTiledImage(dom::Canvas *c, int w, int h,
                                           int tileSize, int cols, int rows,
                                           std::vector<PrepackedTile> &tiles,
                                           std::vector<uint8_t> &encoded) {
        return false;
    }
    // Big decoded images as a grid of tile textures, filled strip by strip
    // while the PNG decodes, so no full-size block is ever needed. Rows are
    // premultiplied RGBA; strips never cross a tile row. A backend without
    // tiling returns false from begin and the image is decoded whole.
    virtual bool beginTiledImage(dom::Canvas *c, int w, int h,
                                 const uint8_t *encodedData = nullptr,
                                 size_t encodedSize = 0) { return false; }
    virtual bool tiledImageRows(dom::Canvas *c, int y, int n,
                                const dom::RGBA *rows) { return false; }
    virtual bool endTiledImage(dom::Canvas *c, bool ok) { return false; }
    virtual bool adjustTone(dom::Canvas *c, double r, double g, double b) {
        return false;
    }
    virtual bool tintBlit(dom::Canvas *dst, const dom::Canvas *src,
                          int sx, int sy, int sw, int sh,
                          int br, int bg, int bb, int ba,
                          int tr, int tg, int tb, int tgray) {
        return false;
    }
    // A CPU putImageData just replaced every pixel of `c`. A backend may turn
    // such a canvas into an image (GPU texture + compressed master copy).
    virtual void fullPutDone(dom::Canvas *c) {}
    virtual void canvasFreed(dom::Canvas *c) {}
    // Return true only when an actual GPU->CPU readback occurred.
    virtual bool syncToCpu(dom::Canvas *c) { return false; }
    virtual bool readPixels(dom::Canvas *c, int x, int y, int w, int h,
                            uint8_t *out) { return false; }
    virtual void cpuModified(dom::Canvas *c) {}
    // Rows y0..y0+n-1 of a canvas that has no CPU pixels, for reading only,
    // without bringing the whole image back to the CPU (big tiled images).
    // The pointer is valid until the next call or until the canvas changes.
    virtual const dom::RGBA *sourceRows(const dom::Canvas *c, int y0, int n) { return nullptr; }
    // One exact straight pixel (0xRRGGBBAA) of a big unchanged image, read
    // from its compressed copy, for pixel lookups such as collision maps.
    // False when the backend has no exact copy to read from.
    virtual bool exactPixel(dom::Canvas *c, int x, int y, uint32_t *rgba) { return false; }

    virtual bool fillRect(dom::Canvas *c, int x, int y, int w, int h) {
        return false;
    }
    virtual bool clearRect(dom::Canvas *c, int x, int y, int w, int h) {
        return false;
    }
    virtual bool drawImage(dom::Canvas *dst, const dom::Canvas *src,
                           int sx, int sy, int sw, int sh,
                           int dx, int dy, int dw, int dh) {
        return false;
    }
    virtual bool putImageData(dom::Canvas *c, const uint8_t *rgba,
                              int x, int y, int w, int h) {
        return false;
    }
    virtual bool drawText(dom::Canvas *c, const TextRun &run) {
        return false;
    }
    virtual bool fillPath(dom::Canvas *c) {
        return false;
    }
    virtual bool strokePath(dom::Canvas *c) {
        return false;
    }

    virtual uint32_t nativeTexture(dom::Canvas *c) { return 0; }
    // Storage scale of the canvas's GPU texture (texture px per canvas px,
    // < 1 under render scale). textRasterScale() may allocate the draw
    // target; textureScale() only looks.
    virtual float textRasterScale(dom::Canvas *c) { return 1.f; }
    virtual float textureScale(dom::Canvas *c) { return 1.f; }

    // Draw the longest leading run of items the GPU can take in one go
    // (same pixels as drawImage per item, fewer GL draws). Returns how many
    // items it drew; 0 means the first item needs the ordinary path.
    virtual size_t drawImageRun(dom::Canvas *dst, const DrawItem *items, size_t n) { return 0; }
    // Clear a list of rectangles and draw a run of items inside a single target
    // pass (max 1 FBO scene regardless of dirty-rect count). Returns true when
    // all clears were applied on the GPU and writes how many items were drawn.
    virtual bool clearAndDrawImageRun(dom::Canvas *dst,
                                      const ClearRect *clears, size_t clearCount,
                                      const DrawItem *items, size_t n,
                                      size_t &drawnOut) {
        drawnOut = 0;
        return false;
    }
    // Clear canvas to opaque (bgR, bgG, bgB) and draw `n` additive radial lights
    // in a single target pass. Returns false if unsupported (caller falls back).
    virtual bool drawRadialLightBatch(dom::Canvas *dst, float bgR, float bgG, float bgB,
                                      const RadialLightItem *items, size_t n) { return false; }
};

void setBackend(Backend *backend);
Backend *backend();
// Called after each GPU->CPU readback (full sync or getImageData), with its size
// and duration, so the runtime can log who asked for it.
void setReadbackObserver(void (*fn)(int w, int h, double ms, bool full));
void syncToCpu(dom::Canvas *c);
uint32_t nativeTexture(dom::Canvas *c);
float nativeTextureScale(dom::Canvas *c);

void init();
void shutdown();

void createCanvas(dom::Canvas *c, int width, int height);
// Canvas dimension assignments clear pixels and reset the drawing state.
void resizeCanvas(dom::Canvas *c, int width, int height);
void freeCanvas(dom::Canvas *c);
void setDirty(dom::Canvas *c);
bool isDirty(const dom::Canvas *c);

void fillRect(dom::Canvas *c, int x, int y, int w, int h);
void clearRect(dom::Canvas *c, int x, int y, int w, int h);
void drawImage(dom::Canvas *dst, const dom::Canvas *src,
               int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh);
// The items in order, each as setTransform + globalAlpha + gco + drawImage.
// The canvas state is left as after the last item.
void drawImageBatch(dom::Canvas *dst, const DrawItem *items, size_t n);
void clearAndDrawImageBatch(dom::Canvas *dst, const ClearRect *clears, size_t clearCount,
                            const DrawItem *items, size_t n);
bool drawRadialLightBatch(dom::Canvas *dst, float bgR, float bgG, float bgB,
                          const RadialLightItem *items, size_t n);
// Off: every item goes through drawImage (no GPU runs), for comparisons.
void setBatchRuns(bool on);
// Backends count each GL draw a run issues.
void noteBatchGlDraw();
void putImageData(dom::Canvas *c, const uint8_t *rgba, int x, int y, int w, int h);
void getImageData(dom::Canvas *c, int x, int y, int w, int h, uint8_t *out);
// Bitmap.adjustTone(r, g, b) on the whole canvas (same pixels as the ImageData loop).
void adjustTone(dom::Canvas *c, double r, double g, double b);
// Bitmap.rotateHue(offset) on the whole canvas in-place (avoids getImageData/putImageData).
void rotateHue(dom::Canvas *c, double offset);
// One exact straight pixel (0xRRGGBBAA) without an ImageData; false when the
// backend cannot answer exactly (the caller then uses getImageData).
bool exactPixel(dom::Canvas *c, int x, int y, uint32_t *rgba);
// Single-pass MV Sprite._executeTint: copies src(sx,sy,sw,sh) into dst(0,0,sw,sh)
// applying optional tone (tr,tg,tb,tgray) and source-atop blend color (br,bg,bb,ba).
void tintBlit(dom::Canvas *dst, const dom::Canvas *src,
              int sx, int sy, int sw, int sh,
              int br, int bg, int bb, int ba,
              int tr, int tg, int tb, int tgray);

// Text: game fonts are TTF files loaded from disk; each canvas lazily builds
// a stb_truetype atlas cache keyed by (fontFile, size, style).
void loadFont(const std::string &family, const std::string &ttfPath);
bool isFontLoaded(const std::string &family);
// A font file tried, in order of adding, for characters the game's fonts
// lack (read only when first needed).
void addFallbackFont(const std::string &path);
void fillText(dom::Canvas *c, const std::string &text, float x, float y,
              float maxWidth);
void strokeText(dom::Canvas *c, const std::string &text, float x, float y,
                float maxWidth);
void drawTextFused(dom::Canvas *c, const std::string &text, float x, float y,
                   float maxWidth, dom::RGBA strokeCol, dom::RGBA fillCol);
float measureText(dom::Canvas *c, const std::string &text);
// rasterScale < 1 rasterizes glyphs for a target stored smaller than the
// canvas (render scale) while keeping glyph positions in canvas pixels.
bool buildTextRun(dom::Canvas *c, const std::string &text, float x, float y,
                  float maxWidth, bool stroke, TextRun &out, float rasterScale = 1.f);

// Path API, as in a browser: several sub-paths, curves flattened to lines.
void beginPath(dom::Canvas *c);
void rectPath(dom::Canvas *c, float x, float y, float w, float h);
void moveToPath(dom::Canvas *c, float x, float y);
void lineToPath(dom::Canvas *c, float x, float y);
void arcPath(dom::Canvas *c, float x, float y, float radius, float a0, float a1,
             bool anticlockwise = false);
void ellipsePath(dom::Canvas *c, float x, float y, float rx, float ry,
                 float rotation, float a0, float a1, bool anticlockwise);
void arcToPath(dom::Canvas *c, float x1, float y1, float x2, float y2, float radius);
void quadraticCurvePath(dom::Canvas *c, float cpx, float cpy, float x, float y);
void bezierCurvePath(dom::Canvas *c, float cp1x, float cp1y, float cp2x, float cp2y,
                     float x, float y);
// radii: x,y of the upper-left, upper-right, lower-right, lower-left corners.
void roundRectPath(dom::Canvas *c, float x, float y, float w, float h, const float radii[8]);
void closePath(dom::Canvas *c);
void fillPath(dom::Canvas *c, bool evenOdd = false);
void strokePath(dom::Canvas *c);
void strokeRect(dom::Canvas *c, float x, float y, float w, float h);
void clipPath(dom::Canvas *c, bool evenOdd = false);
// x, y in canvas pixels; the path goes through the current transform.
bool isPointInPath(dom::Canvas *c, float x, float y, bool evenOdd);
bool isPointInStroke(dom::Canvas *c, float x, float y);
void setTransform(dom::Canvas *c, float a, float b, float cc,
                  float d, float e, float f);
void scaleTransform(dom::Canvas *c, float sx, float sy);
void translateTransform(dom::Canvas *c, float tx, float ty);
void rotateTransform(dom::Canvas *c, float angle);
// transform(a, b, c, d, e, f): multiplies the current transform.
void multiplyTransform(dom::Canvas *c, float a, float b, float cc,
                       float d, float e, float f);
// ctx.reset(): default state, empty path and stack, transparent pixels.
void resetContext(dom::Canvas *c);

// Sub-path i of the current path as [begin, end) point indices.
size_t subpathCount(const dom::CanvasStyle &s);
void subpathRange(const dom::CanvasStyle &s, size_t i, size_t &begin, size_t &end,
                  bool &closed);
// Triangles (x,y per vertex, canvas pixels) covering stroke() of the current
// path with the style's width, joins, caps and dashes. Shared by the CPU and
// GPU strokes.
void buildStrokeTriangles(const dom::CanvasStyle &s, std::vector<float> &out);

// Color helpers shared with the JS bridge.
// A CSS color (hex, rgb/rgba, hsl/hsla, names, transparent) as straight
// RGBA. False for anything else (the caller keeps its old value).
bool parseColorStrict(const std::string &spec, dom::RGBA &out);
// True when spec is "none" or a CSS filter list this runtime can draw.
bool validFilter(const std::string &spec);
bool parseColor(const std::string &spec, uint8_t &r, uint8_t &g, uint8_t &b,
                uint8_t &a);

} // namespace canvas2d
