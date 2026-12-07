// Canvas 2D colors, shadows and filters. Included by canvas2d.cpp inside
// namespace canvas2d, after every drawing function, so it can use them.
//
// Drawing model (HTML canvas spec, "drawing model"): the shape is drawn on
// its own into a transparent scratch canvas, the filter list is applied to
// it, a shadow is made from its alpha (blurred, offset in device pixels),
// then the shadow and the shape are composited onto the canvas with the
// current globalAlpha, globalCompositeOperation and clip.
//
// The scratch canvas only covers the draw's device-space box plus the reach
// of the blur and the shadow, and is drawn on the CPU (the backend is left
// out while it is drawn). Big boxes fall back to drawing without effects so
// an effect can never ask for a large block of memory.

// ---- colors --------------------------------------------------------------------

namespace {

std::string lowerTrim(const std::string &in) {
    size_t a = 0, b = in.size();
    while (a < b && std::isspace((unsigned char)in[a])) ++a;
    while (b > a && std::isspace((unsigned char)in[b - 1])) --b;
    std::string out = in.substr(a, b - a);
    for (char &ch : out) ch = (char)std::tolower((unsigned char)ch);
    return out;
}

int hexDigit(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

uint8_t clamp255(float v) {
    if (!(v > 0.f)) return 0;
    if (v >= 255.f) return 255;
    return (uint8_t)(v + 0.5f);
}

struct NamedColor { const char *name; uint8_t r, g, b; };
const NamedColor kNamedColors[] = {
    {"black", 0, 0, 0}, {"white", 255, 255, 255}, {"red", 255, 0, 0},
    {"green", 0, 128, 0}, {"lime", 0, 255, 0}, {"blue", 0, 0, 255},
    {"yellow", 255, 255, 0}, {"cyan", 0, 255, 255}, {"aqua", 0, 255, 255},
    {"magenta", 255, 0, 255}, {"fuchsia", 255, 0, 255}, {"gray", 128, 128, 128},
    {"grey", 128, 128, 128}, {"silver", 192, 192, 192}, {"maroon", 128, 0, 0},
    {"olive", 128, 128, 0}, {"navy", 0, 0, 128}, {"purple", 128, 0, 128},
    {"teal", 0, 128, 128}, {"orange", 255, 165, 0}, {"pink", 255, 192, 203},
    {"brown", 165, 42, 42}, {"gold", 255, 215, 0}, {"darkgray", 169, 169, 169},
    {"darkgrey", 169, 169, 169}, {"lightgray", 211, 211, 211},
    {"lightgrey", 211, 211, 211}, {"dimgray", 105, 105, 105},
    {"dimgrey", 105, 105, 105}, {"darkred", 139, 0, 0},
    {"darkgreen", 0, 100, 0}, {"darkblue", 0, 0, 139},
    {"skyblue", 135, 206, 235}, {"lightblue", 173, 216, 230},
    {"violet", 238, 130, 238}, {"indigo", 75, 0, 130},
    {"crimson", 220, 20, 60}, {"coral", 255, 127, 80},
    {"salmon", 250, 128, 114}, {"tomato", 255, 99, 71},
    {"khaki", 240, 230, 140}, {"beige", 245, 245, 220},
    {"ivory", 255, 255, 240}, {"tan", 210, 180, 140},
    {"chocolate", 210, 105, 30}, {"orchid", 218, 112, 214},
    {"plum", 221, 160, 221}, {"turquoise", 64, 224, 208},
    {"darkorange", 255, 140, 0}, {"lightgreen", 144, 238, 144},
    {"yellowgreen", 154, 205, 50}, {"steelblue", 70, 130, 180},
    {"royalblue", 65, 105, 225}, {"slategray", 112, 128, 144},
    {"slategrey", 112, 128, 144}, {"whitesmoke", 245, 245, 245},
    {"snow", 255, 250, 250}, {"deeppink", 255, 20, 147},
    {"hotpink", 255, 105, 180}, {"firebrick", 178, 34, 34},
};

// One number of a CSS function with its unit ("", "%", "px", "deg", ...).
struct CssNum { float v = 0; std::string unit; };

// Splits "a, b c / d" style argument lists. Only numbers are accepted.
bool cssNumbers(const std::string &inner, std::vector<CssNum> &out) {
    out.clear();
    const char *p = inner.c_str();
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == '/' || *p == '\t') ++p;
        if (!*p) break;
        char *end = nullptr;
        const float v = std::strtof(p, &end);
        if (end == p || !std::isfinite(v)) return false;
        p = end;
        CssNum n;
        n.v = v;
        while (*p == '%' || std::isalpha((unsigned char)*p)) n.unit += *p++;
        out.push_back(n);
        if (out.size() > 4) return false;
    }
    return true;
}

float hueToRgb(float p, float q, float t) {
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.f / 6) return p + (q - p) * 6 * t;
    if (t < 0.5f) return q;
    if (t < 2.f / 3) return p + (q - p) * (2.f / 3 - t) * 6;
    return p;
}

float angleDeg(const CssNum &n, bool &ok) {
    ok = true;
    if (n.unit.empty() || n.unit == "deg") return n.v;
    if (n.unit == "rad") return n.v * 57.29577951f;
    if (n.unit == "grad") return n.v * 0.9f;
    if (n.unit == "turn") return n.v * 360.f;
    ok = false;
    return 0;
}

} // namespace

bool parseColorStrict(const std::string &spec, dom::RGBA &out) {
    const std::string s = lowerTrim(spec);
    if (s.empty()) return false;
    if (s[0] == '#') {
        const size_t n = s.size() - 1;
        int d[8];
        if (n != 3 && n != 4 && n != 6 && n != 8) return false;
        for (size_t i = 0; i < n; ++i)
            if ((d[i] = hexDigit(s[i + 1])) < 0) return false;
        if (n <= 4) {
            out = {(uint8_t)(d[0] * 17), (uint8_t)(d[1] * 17), (uint8_t)(d[2] * 17),
                   (uint8_t)(n == 4 ? d[3] * 17 : 255)};
        } else {
            out = {(uint8_t)(d[0] * 16 + d[1]), (uint8_t)(d[2] * 16 + d[3]),
                   (uint8_t)(d[4] * 16 + d[5]), (uint8_t)(n == 8 ? d[6] * 16 + d[7] : 255)};
        }
        return true;
    }
    if (s == "transparent") { out = {0, 0, 0, 0}; return true; }
    for (const NamedColor &nc : kNamedColors) {
        if (s == nc.name) { out = {nc.r, nc.g, nc.b, 255}; return true; }
    }
    const size_t open = s.find('(');
    if (open == std::string::npos || s.back() != ')') return false;
    const std::string fn = lowerTrim(s.substr(0, open));
    std::vector<CssNum> v;
    if (!cssNumbers(s.substr(open + 1, s.size() - open - 2), v)) return false;
    if (v.size() != 3 && v.size() != 4) return false;
    float alpha = 1.f;
    if (v.size() == 4) {
        alpha = v[3].unit == "%" ? v[3].v / 100.f : v[3].v;
        if (!v[3].unit.empty() && v[3].unit != "%") return false;
        alpha = std::min(1.f, std::max(0.f, alpha));
    }
    const uint8_t a8 = clamp255(alpha * 255.f);
    if (fn == "rgb" || fn == "rgba") {
        uint8_t ch[3];
        for (int i = 0; i < 3; ++i) {
            if (!v[i].unit.empty() && v[i].unit != "%") return false;
            ch[i] = clamp255(v[i].unit == "%" ? v[i].v * 2.55f : v[i].v);
        }
        out = {ch[0], ch[1], ch[2], a8};
        return true;
    }
    if (fn == "hsl" || fn == "hsla") {
        bool ok = true;
        float h = angleDeg(v[0], ok);
        if (!ok) return false;
        h = std::fmod(h, 360.f);
        if (h < 0) h += 360.f;
        h /= 360.f;
        const float sat = std::min(1.f, std::max(0.f, v[1].v / 100.f));
        const float lum = std::min(1.f, std::max(0.f, v[2].v / 100.f));
        float r = lum, g = lum, b = lum;
        if (sat > 0) {
            const float q = lum < 0.5f ? lum * (1 + sat) : lum + sat - lum * sat;
            const float p = 2 * lum - q;
            r = hueToRgb(p, q, h + 1.f / 3);
            g = hueToRgb(p, q, h);
            b = hueToRgb(p, q, h - 1.f / 3);
        }
        out = {clamp255(r * 255.f), clamp255(g * 255.f), clamp255(b * 255.f), a8};
        return true;
    }
    return false;
}

// ---- filters -------------------------------------------------------------------

namespace {

enum class FxKind : uint8_t {
    BLUR, BRIGHTNESS, CONTRAST, GRAYSCALE, SEPIA, SATURATE, HUE_ROTATE,
    INVERT, OPACITY, DROP_SHADOW
};

struct FilterOp {
    FxKind kind = FxKind::BLUR;
    float amount = 0;           // the function's argument (blur: std deviation)
    float dx = 0, dy = 0;       // drop-shadow offset
    dom::RGBA color{0, 0, 0, 255};
};

// Top-level space-separated tokens; parentheses keep "rgba(0, 0, 0, .5)" whole.
std::vector<std::string> splitTopLevel(const std::string &s) {
    std::vector<std::string> out;
    std::string cur;
    int depth = 0;
    for (char ch : s) {
        if (ch == '(') ++depth;
        if (ch == ')') --depth;
        if (depth == 0 && std::isspace((unsigned char)ch)) {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur += ch;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

bool cssLength(const std::string &tok, float &v) {
    std::vector<CssNum> n;
    if (!cssNumbers(tok, n) || n.size() != 1) return false;
    if (n[0].unit == "px" || (n[0].unit.empty() && n[0].v == 0)) { v = n[0].v; return true; }
    // Unitless lengths are invalid CSS, but older canvas code sends them.
    if (n[0].unit.empty()) { v = n[0].v; return true; }
    return false;
}

bool parseFilterList(const std::string &spec, std::vector<FilterOp> &ops) {
    ops.clear();
    const std::string s = lowerTrim(spec);
    if (s.empty() || s == "none") return true;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace((unsigned char)s[i])) ++i;
        if (i >= s.size()) break;
        size_t nameEnd = i;
        while (nameEnd < s.size() && (std::isalpha((unsigned char)s[nameEnd]) || s[nameEnd] == '-'))
            ++nameEnd;
        if (nameEnd == i || nameEnd >= s.size() || s[nameEnd] != '(') return false;
        const std::string name = s.substr(i, nameEnd - i);
        int depth = 0;
        size_t close = nameEnd;
        for (; close < s.size(); ++close) {
            if (s[close] == '(') ++depth;
            else if (s[close] == ')' && --depth == 0) break;
        }
        if (close >= s.size()) return false;
        const std::string args = lowerTrim(s.substr(nameEnd + 1, close - nameEnd - 1));
        i = close + 1;

        FilterOp op;
        if (name == "url") continue;   // SVG filter references: nothing to draw
        if (name == "drop-shadow") {
            op.kind = FxKind::DROP_SHADOW;
            std::vector<float> lens;
            bool haveColor = false;
            for (const std::string &tok : splitTopLevel(args)) {
                float len;
                if (cssLength(tok, len)) {
                    lens.push_back(len);
                } else if (!haveColor && (parseColorStrict(tok, op.color) || tok == "currentcolor")) {
                    if (tok == "currentcolor") op.color = {0, 0, 0, 255};
                    haveColor = true;
                } else {
                    return false;
                }
            }
            if (lens.size() < 2 || lens.size() > 3) return false;
            op.dx = lens[0];
            op.dy = lens[1];
            op.amount = lens.size() == 3 ? lens[2] : 0;
            if (op.amount < 0) return false;
            ops.push_back(op);
            continue;
        }
        if (name == "blur") {
            op.kind = FxKind::BLUR;
            op.amount = 0;
            if (!args.empty() && !cssLength(args, op.amount)) return false;
            if (op.amount < 0) return false;
            ops.push_back(op);
            continue;
        }
        if (name == "hue-rotate") {
            op.kind = FxKind::HUE_ROTATE;
            if (!args.empty()) {
                std::vector<CssNum> n;
                bool ok = false;
                if (!cssNumbers(args, n) || n.size() != 1) return false;
                op.amount = angleDeg(n[0], ok);
                if (!ok) return false;
            }
            ops.push_back(op);
            continue;
        }
        struct Amount { const char *name; FxKind kind; bool clampOne; };
        static const Amount kAmounts[] = {
            {"brightness", FxKind::BRIGHTNESS, false}, {"contrast", FxKind::CONTRAST, false},
            {"grayscale", FxKind::GRAYSCALE, true}, {"sepia", FxKind::SEPIA, true},
            {"saturate", FxKind::SATURATE, false}, {"invert", FxKind::INVERT, true},
            {"opacity", FxKind::OPACITY, true},
        };
        const Amount *found = nullptr;
        for (const Amount &a : kAmounts)
            if (name == a.name) found = &a;
        if (!found) return false;
        op.kind = found->kind;
        op.amount = 1;
        if (!args.empty()) {
            std::vector<CssNum> n;
            if (!cssNumbers(args, n) || n.size() != 1) return false;
            if (n[0].unit == "%") op.amount = n[0].v / 100.f;
            else if (n[0].unit.empty()) op.amount = n[0].v;
            else return false;
        }
        if (op.amount < 0) return false;
        if (found->clampOne) op.amount = std::min(1.f, op.amount);
        ops.push_back(op);
    }
    return true;
}

// The parsed filter of the last string seen (games set one and keep it).
const std::vector<FilterOp> *cachedFilter(const std::string &spec) {
    static std::string lastSpec = "none";
    static std::vector<FilterOp> lastOps;
    static bool lastOk = true;
    if (spec != lastSpec) {
        lastSpec = spec;
        lastOk = parseFilterList(spec, lastOps);
    }
    return lastOk ? &lastOps : nullptr;
}

// ---- Gaussian blur: three box blurs (W3C/Chrome use the same approximation) ----

// Box widths (odd) for a Gaussian of std deviation sigma.
void gaussBoxes(float sigma, int radii[3]) {
    const int n = 3;
    float wIdeal = std::sqrt(12.f * sigma * sigma / n + 1.f);
    int wl = (int)std::floor(wIdeal);
    if (wl % 2 == 0) wl--;
    if (wl < 1) wl = 1;
    const int wu = wl + 2;
    const float mIdeal = (12.f * sigma * sigma - n * wl * wl - 4.f * n * wl - 3.f * n) /
                         (-4.f * wl - 4.f);
    const int m = (int)std::lround(mIdeal);
    for (int i = 0; i < n; ++i) radii[i] = ((i < m ? wl : wu) - 1) / 2;
}

int blurReach(float sigma) {
    if (!(sigma > 0.f)) return 0;
    int r[3];
    gaussBoxes(sigma, r);
    return r[0] + r[1] + r[2];
}

// One box pass over a plane, along rows (step 1) or columns (step = width).
// Values outside the plane count as zero. tmp holds one line.
void boxLine(uint8_t *data, int count, int step, int r, std::vector<uint8_t> &tmp) {
    if (r <= 0 || count <= 0) return;
    tmp.resize(count);
    for (int i = 0; i < count; ++i) tmp[i] = data[(size_t)i * step];
    const uint32_t div = 2u * r + 1u;
    const uint32_t inv = (1u << 24) / div;   // fixed-point divide (no hardware divide on A9)
    uint32_t sum = 0;
    for (int i = 0; i <= r && i < count; ++i) sum += tmp[i];
    for (int i = 0; i < count; ++i) {
        data[(size_t)i * step] = (uint8_t)std::min<uint32_t>(255u, (sum * inv + (1u << 23)) >> 24);
        const int add = i + r + 1, sub = i - r;
        if (add < count) sum += tmp[add];
        if (sub >= 0) sum -= tmp[sub];
    }
}

void blurPlane(uint8_t *plane, int w, int h, float sigma) {
    if (!(sigma > 0.f) || w <= 0 || h <= 0) return;
    int radii[3];
    gaussBoxes(sigma, radii);
    std::vector<uint8_t> tmp;
    for (int pass = 0; pass < 3; ++pass) {
        for (int y = 0; y < h; ++y) boxLine(plane + (size_t)y * w, w, 1, radii[pass], tmp);
        for (int x = 0; x < w; ++x) boxLine(plane + x, h, w, radii[pass], tmp);
    }
}

// Blurs all four channels of premultiplied pixels in place.
void blurPixels(std::vector<dom::RGBA> &px, int w, int h, float sigma) {
    const size_t n = (size_t)w * h;
    std::vector<uint8_t> plane(n);
    for (int ch = 0; ch < 4; ++ch) {
        uint8_t *bytes = reinterpret_cast<uint8_t *>(px.data()) + ch;
        for (size_t i = 0; i < n; ++i) plane[i] = bytes[i * 4];
        blurPlane(plane.data(), w, h, sigma);
        for (size_t i = 0; i < n; ++i) bytes[i * 4] = plane[i];
    }
    // Rounding in separate channels can leave colour above alpha.
    for (dom::RGBA &p : px) {
        p.r = std::min(p.r, p.a);
        p.g = std::min(p.g, p.a);
        p.b = std::min(p.b, p.a);
    }
}

// Alpha of `src` (premultiplied, sw x sh) tinted with `color`, blurred, at
// (ox, oy) inside a transparent w x h buffer. Premultiplied result.
void shadowFromAlpha(const std::vector<dom::RGBA> &src, int sw, int sh,
                     std::vector<dom::RGBA> &out, int w, int h, int ox, int oy,
                     dom::RGBA color, float sigma) {
    std::vector<uint8_t> plane((size_t)w * h, 0);
    for (int y = 0; y < sh; ++y) {
        const int ty = y + oy;
        if (ty < 0 || ty >= h) continue;
        for (int x = 0; x < sw; ++x) {
            const int tx = x + ox;
            if (tx < 0 || tx >= w) continue;
            plane[(size_t)ty * w + tx] = src[(size_t)y * sw + x].a;
        }
    }
    blurPlane(plane.data(), w, h, sigma);
    out.assign((size_t)w * h, dom::RGBA{0, 0, 0, 0});
    const uint32_t ca = color.a;
    for (size_t i = 0; i < plane.size(); ++i) {
        const uint32_t a = (plane[i] * ca + 127u) / 255u;
        if (!a) continue;
        out[i] = {(uint8_t)((color.r * a + 127u) / 255u), (uint8_t)((color.g * a + 127u) / 255u),
                  (uint8_t)((color.b * a + 127u) / 255u), (uint8_t)a};
    }
}

// Source-over of b onto a (both premultiplied, same size): a = b over a.
void overInPlace(std::vector<dom::RGBA> &under, const std::vector<dom::RGBA> &top) {
    for (size_t i = 0; i < under.size(); ++i) {
        const dom::RGBA t = top[i];
        if (t.a == 255) { under[i] = t; continue; }
        if (t.a == 0) continue;
        const uint32_t inv = 255u - t.a;
        dom::RGBA &u = under[i];
        u.r = (uint8_t)std::min(255u, t.r + (u.r * inv + 127u) / 255u);
        u.g = (uint8_t)std::min(255u, t.g + (u.g * inv + 127u) / 255u);
        u.b = (uint8_t)std::min(255u, t.b + (u.b * inv + 127u) / 255u);
        u.a = (uint8_t)std::min(255u, t.a + (u.a * inv + 127u) / 255u);
    }
}

// A colour matrix op: c' = M * c + k on straight (unpremultiplied) colour.
void colorMatrix(std::vector<dom::RGBA> &px, const float m[9], const float k[3], float alphaMul) {
    for (dom::RGBA &p : px) {
        if (!p.a) continue;
        const float a = p.a / 255.f;
        const float r = p.r / 255.f / a, g = p.g / 255.f / a, b = p.b / 255.f / a;
        float nr = m[0] * r + m[1] * g + m[2] * b + k[0];
        float ng = m[3] * r + m[4] * g + m[5] * b + k[1];
        float nb = m[6] * r + m[7] * g + m[8] * b + k[2];
        nr = std::min(1.f, std::max(0.f, nr));
        ng = std::min(1.f, std::max(0.f, ng));
        nb = std::min(1.f, std::max(0.f, nb));
        const float na = std::min(1.f, a * alphaMul);
        p = {clamp255(nr * na * 255.f), clamp255(ng * na * 255.f), clamp255(nb * na * 255.f),
             clamp255(na * 255.f)};
    }
}

// Applies the filter list to w x h premultiplied pixels in place.
void applyFilters(std::vector<dom::RGBA> &px, int w, int h, const std::vector<FilterOp> &ops) {
    for (const FilterOp &op : ops) {
        const float a = op.amount, ia = 1.f - a;
        const float zero[3] = {0, 0, 0};
        switch (op.kind) {
        case FxKind::BLUR:
            blurPixels(px, w, h, a);
            break;
        case FxKind::DROP_SHADOW: {
            std::vector<dom::RGBA> shadow;
            shadowFromAlpha(px, w, h, shadow, w, h, (int)std::lround(op.dx), (int)std::lround(op.dy),
                            op.color, a / 2.f);
            overInPlace(shadow, px);
            px.swap(shadow);
            break;
        }
        case FxKind::OPACITY: {
            const float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            colorMatrix(px, m, zero, a);
            break;
        }
        case FxKind::BRIGHTNESS: {
            const float m[9] = {a, 0, 0, 0, a, 0, 0, 0, a};
            colorMatrix(px, m, zero, 1.f);
            break;
        }
        case FxKind::CONTRAST: {
            const float m[9] = {a, 0, 0, 0, a, 0, 0, 0, a};
            const float k[3] = {0.5f - 0.5f * a, 0.5f - 0.5f * a, 0.5f - 0.5f * a};
            colorMatrix(px, m, k, 1.f);
            break;
        }
        case FxKind::INVERT: {
            const float d = 1.f - 2.f * a;
            const float m[9] = {d, 0, 0, 0, d, 0, 0, 0, d};
            const float k[3] = {a, a, a};
            colorMatrix(px, m, k, 1.f);
            break;
        }
        case FxKind::GRAYSCALE: {
            const float m[9] = {
                0.2126f + 0.7874f * ia, 0.7152f - 0.7152f * ia, 0.0722f - 0.0722f * ia,
                0.2126f - 0.2126f * ia, 0.7152f + 0.2848f * ia, 0.0722f - 0.0722f * ia,
                0.2126f - 0.2126f * ia, 0.7152f - 0.7152f * ia, 0.0722f + 0.9278f * ia};
            colorMatrix(px, m, zero, 1.f);
            break;
        }
        case FxKind::SEPIA: {
            const float m[9] = {
                0.393f + 0.607f * ia, 0.769f - 0.769f * ia, 0.189f - 0.189f * ia,
                0.349f - 0.349f * ia, 0.686f + 0.314f * ia, 0.168f - 0.168f * ia,
                0.272f - 0.272f * ia, 0.534f - 0.534f * ia, 0.131f + 0.869f * ia};
            colorMatrix(px, m, zero, 1.f);
            break;
        }
        case FxKind::SATURATE: {
            const float m[9] = {
                0.213f + 0.787f * a, 0.715f - 0.715f * a, 0.072f - 0.072f * a,
                0.213f - 0.213f * a, 0.715f + 0.285f * a, 0.072f - 0.072f * a,
                0.213f - 0.213f * a, 0.715f - 0.715f * a, 0.072f + 0.928f * a};
            colorMatrix(px, m, zero, 1.f);
            break;
        }
        case FxKind::HUE_ROTATE: {
            const float rad = a * 0.01745329252f, c = std::cos(rad), s = std::sin(rad);
            const float m[9] = {
                0.213f + c * 0.787f - s * 0.213f, 0.715f - c * 0.715f - s * 0.715f,
                0.072f - c * 0.072f + s * 0.928f,
                0.213f - c * 0.213f + s * 0.143f, 0.715f + c * 0.285f + s * 0.140f,
                0.072f - c * 0.072f - s * 0.283f,
                0.213f - c * 0.213f - s * 0.787f, 0.715f - c * 0.715f + s * 0.715f,
                0.072f + c * 0.928f + s * 0.072f};
            colorMatrix(px, m, zero, 1.f);
            break;
        }
        }
    }
}

// How far the filter list can move pixels (blur spread, drop-shadow offset).
int filterReach(const std::vector<FilterOp> &ops) {
    int reach = 0;
    for (const FilterOp &op : ops) {
        if (op.kind == FxKind::BLUR) reach += blurReach(op.amount);
        else if (op.kind == FxKind::DROP_SHADOW)
            reach += blurReach(op.amount / 2.f) +
                     (int)std::ceil(std::max(std::fabs(op.dx), std::fabs(op.dy)));
    }
    return reach;
}

} // namespace

bool validFilter(const std::string &spec) {
    std::vector<FilterOp> ops;
    return parseFilterList(spec, ops);
}

// ---- the effect pass ------------------------------------------------------------

namespace effects {
namespace {

// Largest scratch canvas an effect may use (4 MB of pixels). Bigger draws
// are made without the effect rather than risk running out of memory.
constexpr int64_t kMaxScratchPixels = 1 << 20;

struct Fx {
    const std::vector<FilterOp> *filters = nullptr;
    bool shadow = false;
    float shadowSigma = 0;
    int shadowDx = 0, shadowDy = 0;
};

bool hasShadow(const dom::CanvasStyle &s) {
    return s.shadowRGBA.a != 0 &&
           (s.shadowBlur > 0 || s.shadowOffsetX != 0 || s.shadowOffsetY != 0);
}

bool hasFilter(const dom::CanvasStyle &s) {
    return !s.filter.empty() && s.filter != "none";
}

// Saved effect fields of a canvas while it draws without them.
struct Cleared {
    dom::CanvasStyle &s;
    std::string filter;
    float blur, ox, oy;
    explicit Cleared(dom::CanvasStyle &st)
        : s(st), filter(st.filter), blur(st.shadowBlur), ox(st.shadowOffsetX), oy(st.shadowOffsetY) {
        s.filter = "none";
        s.shadowBlur = s.shadowOffsetX = s.shadowOffsetY = 0;
    }
    ~Cleared() {
        s.filter = filter;
        s.shadowBlur = blur;
        s.shadowOffsetX = ox;
        s.shadowOffsetY = oy;
    }
};

void noteFallback(const char *why, int w, int h) {
    static unsigned n = 0;
    if (++n <= 8)
        logCA("[canvas-fx] drawn without shadow/filter: %s (%dx%d)\n", why, w, h);
}

// The draw call, on `target`, with the effects of `target` switched off.
template <class Draw>
void plain(dom::Canvas *c, Draw &&draw) {
    Cleared off(c->state);
    draw(c);
}

// Draws `draw` with the shadow and filter of c. (bx0, by0)-(bx1, by1) is the
// device-space box the plain draw can touch.
template <class Draw>
bool run(dom::Canvas *c, float bx0, float by0, float bx1, float by1, Draw &&draw) {
    dom::CanvasStyle &s = c->state;
    Fx fx;
    if (hasFilter(s)) {
        fx.filters = cachedFilter(s.filter);
        if (fx.filters && fx.filters->empty()) fx.filters = nullptr;
    }
    if (hasShadow(s)) {
        fx.shadow = true;
        fx.shadowSigma = s.shadowBlur / 2.f;
        fx.shadowDx = (int)std::lround(s.shadowOffsetX);
        fx.shadowDy = (int)std::lround(s.shadowOffsetY);
    }
    if (!fx.filters && !fx.shadow) { plain(c, draw); return true; }
    if (!(std::isfinite(bx0) && std::isfinite(by0) && std::isfinite(bx1) && std::isfinite(by1))) {
        plain(c, draw);
        return true;
    }

    const int fm = fx.filters ? filterReach(*fx.filters) : 0;
    const int sm = fx.shadow ? blurReach(fx.shadowSigma) : 0;
    const int reachX = fm + (fx.shadow ? sm + std::abs(fx.shadowDx) : 0);
    const int reachY = fm + (fx.shadow ? sm + std::abs(fx.shadowDy) : 0);
    // Only content that can still reach the canvas (through the blur or the
    // shadow offset) is drawn.
    const int x0 = std::max((int)std::floor(bx0) - fm - 1, -reachX);
    const int y0 = std::max((int)std::floor(by0) - fm - 1, -reachY);
    const int x1 = std::min((int)std::ceil(bx1) + fm + 1, c->width + reachX);
    const int y1 = std::min((int)std::ceil(by1) + fm + 1, c->height + reachY);
    if (x1 <= x0 || y1 <= y0) return true;
    const int tw = x1 - x0, th = y1 - y0;
    const int shW = fx.shadow ? tw + 2 * sm : 0, shH = fx.shadow ? th + 2 * sm : 0;
    if ((int64_t)tw * th > kMaxScratchPixels || (int64_t)shW * shH > kMaxScratchPixels) {
        noteFallback("area too big", tw, th);
        plain(c, draw);
        return true;
    }

    dom::Canvas t;
    try {
        t.pixels.assign((size_t)tw * th, dom::RGBA{0, 0, 0, 0});
    } catch (...) {
        noteFallback("no memory", tw, th);
        plain(c, draw);
        return true;
    }
    t.width = tw;
    t.height = th;
    t.preferCpu = true;
    t.state = s;
    {
        dom::CanvasStyle &ts = t.state;
        ts.filter = "none";
        ts.shadowBlur = ts.shadowOffsetX = ts.shadowOffsetY = 0;
        ts.globalAlpha = 1.f;
        ts.gco = dom::Gco::SOURCE_OVER;
        ts.globalCompositeOperation = "source-over";
        ts.clipping = false;
        ts.m02 -= (float)x0;
        ts.m12 -= (float)y0;
        updateHasTransform(ts);
        ts.devOffX = s.devOffX + x0;
        ts.devOffY = s.devOffY + y0;
    }
    if (s.hasPatternFill && s.patternCanvas) syncToCpu(s.patternCanvas);

    // The scratch canvas is drawn on the CPU only.
    Backend *const saved = g_backend;
    g_backend = nullptr;
    draw(&t);
    if (fx.filters) applyFilters(t.pixels, tw, th, *fx.filters);
    dom::Canvas sh;
    if (fx.shadow) {
        shadowFromAlpha(t.pixels, tw, th, sh.pixels, shW, shH, sm, sm, s.shadowRGBA, fx.shadowSigma);
        sh.width = shW;
        sh.height = shH;
        sh.preferCpu = true;
    }
    g_backend = saved;

    // Composite: shadow, then the shape, with the canvas's alpha, composite
    // mode and clip, and no transform (both are already in device pixels).
    {
        Cleared off(s);
        const float m00 = s.m00, m01 = s.m01, m02 = s.m02, m10 = s.m10, m11 = s.m11, m12 = s.m12;
        const bool hadTransform = s.hasTransform;
        s.m00 = 1; s.m01 = 0; s.m02 = 0; s.m10 = 0; s.m11 = 1; s.m12 = 0;
        s.hasTransform = false;
        if (fx.shadow) {
            if (g_backend) { g_backend->canvasCreated(&sh); g_backend->cpuModified(&sh); }
            canvas2d::drawImage(c, &sh, 0, 0, shW, shH,
                                x0 - sm + fx.shadowDx, y0 - sm + fx.shadowDy, shW, shH);
        }
        if (g_backend) { g_backend->canvasCreated(&t); g_backend->cpuModified(&t); }
        canvas2d::drawImage(c, &t, 0, 0, tw, th, x0, y0, tw, th);
        s.m00 = m00; s.m01 = m01; s.m02 = m02; s.m10 = m10; s.m11 = m11; s.m12 = m12;
        s.hasTransform = hadTransform;
    }
    if (fx.shadow) freeCanvas(&sh);
    freeCanvas(&t);
    return true;
}

void boxOf(const dom::CanvasStyle &s, float x, float y, float w, float h,
           float &bx0, float &by0, float &bx1, float &by1) {
    const float xs[2] = {x, x + w}, ys[2] = {y, y + h};
    bool first = true;
    for (float px : xs)
        for (float py : ys) {
            float ox, oy;
            transformPt(s, px, py, ox, oy);
            if (first) { bx0 = bx1 = ox; by0 = by1 = oy; first = false; }
            bx0 = std::min(bx0, ox); bx1 = std::max(bx1, ox);
            by0 = std::min(by0, oy); by1 = std::max(by1, oy);
        }
}

} // namespace

bool active(const dom::CanvasStyle &s) {
    return hasShadow(s) || hasFilter(s);
}

bool fillRect(dom::Canvas *c, int x, int y, int w, int h) {
    float bx0, by0, bx1, by1;
    boxOf(c->state, (float)x, (float)y, (float)w, (float)h, bx0, by0, bx1, by1);
    return run(c, bx0, by0, bx1, by1,
               [&](dom::Canvas *t) { canvas2d::fillRect(t, x, y, w, h); });
}

bool drawImage(dom::Canvas *dst, const dom::Canvas *src,
               int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh) {
    if (!src || src->width <= 0 || src->height <= 0) return false;
    float bx0, by0, bx1, by1;
    boxOf(dst->state, (float)dx, (float)dy, (float)dw, (float)dh, bx0, by0, bx1, by1);
    // The scratch draw runs without the backend, so the source pixels must be
    // on the CPU first: the rows it reads for a tiled image, else all of it.
    dom::Canvas rows;
    const dom::Canvas *use = src;
    int useSy = sy;
    const size_t srcCount = (size_t)src->width * src->height;
    if (g_backend && src->pixels.size() < srcCount) {
        const int lo = std::max(0, sy), hi = std::min(src->height, sy + sh);
        const dom::RGBA *p = hi > lo ? g_backend->sourceRows(src, lo, hi - lo) : nullptr;
        if (p) {
            try {
                rows.pixels.assign(p, p + (size_t)src->width * (hi - lo));
            } catch (...) {
                return false;
            }
            rows.width = src->width;
            rows.height = hi - lo;
            use = &rows;
            useSy = sy - lo;
        }
    }
    if (use == src) syncToCpu(const_cast<dom::Canvas *>(src));
    return run(dst, bx0, by0, bx1, by1, [&](dom::Canvas *t) {
        if (t == dst) canvas2d::drawImage(t, src, sx, sy, sw, sh, dx, dy, dw, dh);
        else canvas2d::drawImage(t, use, sx, useSy, sw, sh, dx, dy, dw, dh);
    });
}

bool text(dom::Canvas *c, const std::string &str, float x, float y, float maxWidth, bool stroke) {
    TextRun probe;
    if (!buildTextRun(c, str, x, y, maxWidth, stroke, probe, 1.f)) return false;
    if (probe.glyphs.empty()) return true;
    float bx0 = probe.glyphs[0].x0, by0 = probe.glyphs[0].y0;
    float bx1 = probe.glyphs[0].x1, by1 = probe.glyphs[0].y1;
    for (const TextGlyph &g : probe.glyphs) {
        bx0 = std::min(bx0, g.x0); by0 = std::min(by0, g.y0);
        bx1 = std::max(bx1, g.x1); by1 = std::max(by1, g.y1);
    }
    return run(c, bx0, by0, bx1, by1, [&](dom::Canvas *t) {
        if (stroke) canvas2d::strokeText(t, str, x, y, maxWidth);
        else canvas2d::fillText(t, str, x, y, maxWidth);
    });
}

bool fillPath(dom::Canvas *c, bool evenOdd) {
    std::vector<std::vector<Pt>> polys;
    devicePolygons(c->state, polys);
    if (polys.empty()) return true;
    float bx0 = polys[0][0].x, bx1 = bx0, by0 = polys[0][0].y, by1 = by0;
    for (const auto &poly : polys)
        for (const Pt &p : poly) {
            bx0 = std::min(bx0, p.x); bx1 = std::max(bx1, p.x);
            by0 = std::min(by0, p.y); by1 = std::max(by1, p.y);
        }
    return run(c, bx0, by0, bx1, by1,
               [&](dom::Canvas *t) { canvas2d::fillPath(t, evenOdd); });
}

bool strokePath(dom::Canvas *c) {
    std::vector<float> tris;
    buildStrokeTriangles(c->state, tris);
    if (tris.size() < 2) return true;
    float bx0 = tris[0], bx1 = tris[0], by0 = tris[1], by1 = tris[1];
    for (size_t i = 0; i + 1 < tris.size(); i += 2) {
        bx0 = std::min(bx0, tris[i]); bx1 = std::max(bx1, tris[i]);
        by0 = std::min(by0, tris[i + 1]); by1 = std::max(by1, tris[i + 1]);
    }
    return run(c, bx0, by0, bx1, by1, [&](dom::Canvas *t) { canvas2d::strokePath(t); });
}

} // namespace effects
