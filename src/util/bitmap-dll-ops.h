/*
** bitmap-dll-ops.h
**
** Pixel work of the Windows bitmap helper DLLs that RGSS games call through
** Win32API with a Bitmap's object_id (tktk_bitmap / hn_rg_bitmap, bado_bmp,
** TRGSSX). On Windows those DLLs write straight into the RGSS bitmap memory;
** on the Vita nothing can load them, so binding/bitmap-dll.cpp hands the
** pixels to these functions instead. Everything works on straight (not
** premultiplied) RGBA8 rows, the byte order Bitmap uses (ABGR8888).
**
** Header only and free of engine types so the host test (tests/bitmap-dll-ops.cpp)
** checks the same code the Vita runs.
*/

#ifndef HARDRPG_BITMAP_DLL_OPS_H
#define HARDRPG_BITMAP_DLL_OPS_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace hardrpg {
namespace bitmapdll {

struct Pixels {
    uint8_t *data;
    int w, h;
    int pitch; /* bytes per row */
    uint8_t *at(int x, int y) const { return data + (size_t)y * pitch + (size_t)x * 4; }
};

static inline uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }
static inline int div255(int v) { return (v + 128 + ((v + 128) >> 8)) >> 8; }

/* Clip a w x h copy from (sx, sy) in src to (dx, dy) in dst; false if nothing is left. */
static inline bool clipCopy(int &dx, int &dy, int &sx, int &sy, int &w, int &h,
                            int dw, int dh, int sw, int sh) {
    if (sx < 0) { dx -= sx; w += sx; sx = 0; }
    if (sy < 0) { dy -= sy; h += sy; sy = 0; }
    if (dx < 0) { sx -= dx; w += dx; dx = 0; }
    if (dy < 0) { sy -= dy; h += dy; dy = 0; }
    w = std::min(w, std::min(dw - dx, sw - sx));
    h = std::min(h, std::min(dh - dy, sh - sy));
    return w > 0 && h > 0;
}

/* Source-over with an extra opacity, as RGSS Bitmap#blt. */
static inline void over(uint8_t *d, const uint8_t *s, int opacity) {
    const int a = div255(s[3] * opacity);
    if (a == 0)
        return;
    if (a == 255 || d[3] == 0) {
        d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = (uint8_t)a;
        return;
    }
    const int da = div255(d[3] * (255 - a));
    const int oa = a + da;
    for (int i = 0; i < 3; ++i)
        d[i] = (uint8_t)((s[i] * a + d[i] * da + oa / 2) / oa);
    d[3] = (uint8_t)oa;
}

enum Blend { BlendNormal = 0, BlendAdd = 1, BlendSub = 2, BlendMul = 3, BlendDodge = 4 };

/* One channel of a colour blend (tktk_bitmap BlendBlt, TRGSSX BlendBlt). */
static inline int blendChannel(int mode, int d, int s) {
    switch (mode) {
    case BlendAdd: return std::min(255, d + s);
    case BlendSub: return std::max(0, d - s);
    case BlendMul: return div255(d * s);
    case BlendDodge: return s >= 255 ? 255 : std::min(255, d * 255 / (255 - s));
    default: return s;
    }
}

/* Blend a w x h block of src at (sx, sy) onto dst at (dx, dy). The source
 * alpha times opacity is how strongly each pixel applies; the destination
 * alpha only grows (a light cut into an opaque darkness layer stays opaque). */
static inline void blendBlt(const Pixels &dst, int dx, int dy, const Pixels &src,
                            int sx, int sy, int w, int h, int mode, int opacity) {
    opacity = std::max(0, std::min(255, opacity));
    if (!clipCopy(dx, dy, sx, sy, w, h, dst.w, dst.h, src.w, src.h) || opacity == 0)
        return;
    for (int y = 0; y < h; ++y) {
        uint8_t *d = dst.at(dx, dy + y);
        const uint8_t *s = src.at(sx, sy + y);
        for (int x = 0; x < w; ++x, d += 4, s += 4) {
            if (mode == BlendNormal) {
                over(d, s, opacity);
                continue;
            }
            const int a = div255(s[3] * opacity);
            if (a == 0)
                continue;
            for (int i = 0; i < 3; ++i)
                d[i] = (uint8_t)(d[i] + div255((blendChannel(mode, d[i], s[i]) - d[i]) * a));
            d[3] = (uint8_t)std::max<int>(d[3], a);
        }
    }
}

/* GDI raster operations on the colour channels (TRGSSX RopBlt). */
static inline void ropBlt(const Pixels &dst, int dx, int dy, int w, int h, const Pixels &src,
                          int sx, int sy, uint32_t rop) {
    if (!clipCopy(dx, dy, sx, sy, w, h, dst.w, dst.h, src.w, src.h))
        return;
    for (int y = 0; y < h; ++y) {
        uint8_t *d = dst.at(dx, dy + y);
        const uint8_t *s = src.at(sx, sy + y);
        for (int x = 0; x < w; ++x, d += 4, s += 4) {
            for (int i = 0; i < 3; ++i) {
                const uint8_t a = d[i], b = s[i];
                switch (rop) {
                case 0x00EE0086: d[i] = a | b; break;              /* SRCPAINT */
                case 0x008800C6: d[i] = a & b; break;              /* SRCAND */
                case 0x00660046: d[i] = a ^ b; break;              /* SRCINVERT */
                case 0x00440328: d[i] = (uint8_t)(b & ~a); break;  /* SRCERASE */
                case 0x00330008: d[i] = (uint8_t)~b; break;        /* NOTSRCCOPY */
                case 0x001100A6: d[i] = (uint8_t)~(a | b); break;  /* NOTSRCERASE */
                default: d[i] = b; break;                          /* SRCCOPY */
                }
            }
            if (rop == 0x00CC0020 || rop == 0x00330008)
                d[3] = s[3];
        }
    }
}

static inline void invert(const Pixels &p) {
    for (int y = 0; y < p.h; ++y) {
        uint8_t *d = p.at(0, y);
        for (int x = 0; x < p.w; ++x, d += 4) {
            d[0] = (uint8_t)~d[0]; d[1] = (uint8_t)~d[1]; d[2] = (uint8_t)~d[2];
        }
    }
}

/* Add to the colour channels (tktk_bitmap ChangeTone). */
static inline void changeTone(const Pixels &p, int r, int g, int b) {
    for (int y = 0; y < p.h; ++y) {
        uint8_t *d = p.at(0, y);
        for (int x = 0; x < p.w; ++x, d += 4) {
            d[0] = clamp8(d[0] + r); d[1] = clamp8(d[1] + g); d[2] = clamp8(d[2] + b);
        }
    }
}

/* Average each msw x msh block inside the rectangle (tktk_bitmap Mosaic). */
static inline void mosaic(const Pixels &p, int rx, int ry, int rw, int rh, int msw, int msh) {
    int x0 = std::max(0, rx), y0 = std::max(0, ry);
    int x1 = std::min(p.w, rx + rw), y1 = std::min(p.h, ry + rh);
    if (msw < 1 || msh < 1 || x0 >= x1 || y0 >= y1)
        return;
    for (int by = y0; by < y1; by += msh)
        for (int bx = x0; bx < x1; bx += msw) {
            const int ex = std::min(x1, bx + msw), ey = std::min(y1, by + msh);
            uint64_t sum[4] = {0, 0, 0, 0};
            uint64_t alpha = 0;
            for (int y = by; y < ey; ++y)
                for (int x = bx; x < ex; ++x) {
                    const uint8_t *s = p.at(x, y);
                    for (int i = 0; i < 3; ++i) sum[i] += (uint64_t)s[i] * s[3];
                    alpha += s[3];
                }
            const uint64_t n = (uint64_t)(ex - bx) * (ey - by);
            uint8_t c[4] = {0, 0, 0, (uint8_t)(alpha / n)};
            if (alpha)
                for (int i = 0; i < 3; ++i) c[i] = (uint8_t)(sum[i] / alpha);
            for (int y = by; y < ey; ++y)
                for (int x = bx; x < ex; ++x)
                    memcpy(p.at(x, y), c, 4);
        }
}

/* Box blur of radius r, horizontal then vertical, weighted by alpha
 * (tktk_bitmap Blur). */
static inline void blur(const Pixels &p, int r) {
    if (r < 1 || p.w <= 0 || p.h <= 0)
        return;
    std::vector<uint32_t> line(std::max(p.w, p.h) * 4);
    auto pass = [&](int count, int length, bool horizontal) {
        for (int k = 0; k < count; ++k) {
            for (int i = 0; i < length; ++i) {
                const uint8_t *s = horizontal ? p.at(i, k) : p.at(k, i);
                line[i * 4 + 0] = s[0] * s[3];
                line[i * 4 + 1] = s[1] * s[3];
                line[i * 4 + 2] = s[2] * s[3];
                line[i * 4 + 3] = s[3];
            }
            for (int i = 0; i < length; ++i) {
                uint64_t sum[4] = {0, 0, 0, 0};
                int n = 0;
                for (int j = std::max(0, i - r); j <= std::min(length - 1, i + r); ++j, ++n)
                    for (int c = 0; c < 4; ++c) sum[c] += line[j * 4 + c];
                uint8_t *d = horizontal ? p.at(i, k) : p.at(k, i);
                d[3] = (uint8_t)(sum[3] / n);
                for (int c = 0; c < 3; ++c)
                    d[c] = sum[3] ? (uint8_t)std::min<uint64_t>(255, sum[c] / sum[3]) : 0;
            }
        }
    };
    pass(p.h, p.w, true);
    pass(p.w, p.h, false);
}

/* Multiply g's alpha by the mask's alpha, the mask placed at (x, y) on g.
 * Pixels the mask does not cover keep their alpha when outer is non-zero and
 * become transparent otherwise (tktk_bitmap ClipMask). */
static inline void clipMask(const Pixels &g, const Pixels &m, int x, int y, int outer) {
    for (int yy = 0; yy < g.h; ++yy) {
        uint8_t *d = g.at(0, yy);
        for (int xx = 0; xx < g.w; ++xx, d += 4) {
            const int mx = xx - x, my = yy - y;
            if (mx < 0 || my < 0 || mx >= m.w || my >= m.h) {
                if (!outer) d[3] = 0;
                continue;
            }
            d[3] = (uint8_t)div255(d[3] * m.at(mx, my)[3]);
        }
    }
}

/* Keep a source rectangle inside the bitmap; false if empty. */
static inline bool clipSource(const Pixels &src, int &sx, int &sy, int &sw, int &sh) {
    const int x1 = std::min(src.w, sx + sw), y1 = std::min(src.h, sy + sh);
    sx = std::max(0, sx); sy = std::max(0, sy);
    sw = x1 - sx; sh = y1 - sy;
    return sw > 0 && sh > 0;
}

/* Bilinear sample at (fx, fy) in source pixel units, inside the rectangle
 * (sx, sy, sw, sh); colours weighted by alpha so transparent texels do not
 * darken their neighbours. */
static inline void sample(const Pixels &src, int sx, int sy, int sw, int sh,
                          float fx, float fy, uint8_t out[4]) {
    fx -= 0.5f; fy -= 0.5f;
    const int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
    const float tx = fx - x0, ty = fy - y0;
    float acc[4] = {0, 0, 0, 0};
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            /* Edge texels repeat, as GDI+ and texture clamping do. */
            const int x = std::max(0, std::min(sw - 1, x0 + i));
            const int y = std::max(0, std::min(sh - 1, y0 + j));
            const float wgt = (i ? tx : 1 - tx) * (j ? ty : 1 - ty);
            if (wgt <= 0)
                continue;
            const uint8_t *s = src.at(sx + x, sy + y);
            const float a = s[3] * wgt;
            acc[0] += s[0] * a; acc[1] += s[1] * a; acc[2] += s[2] * a; acc[3] += a;
        }
    out[3] = (uint8_t)std::min(255.0f, acc[3] + 0.5f);
    for (int i = 0; i < 3; ++i)
        out[i] = acc[3] > 0 ? (uint8_t)std::min(255.0f, acc[i] / acc[3] + 0.5f) : 0;
}

/* Scale the source rectangle to fill the whole destination, bilinear, replacing
 * its pixels (bado_bmp bilinear). */
static inline void stretchReplace(const Pixels &dst, const Pixels &src,
                                  int sx, int sy, int sw, int sh) {
    if (!clipSource(src, sx, sy, sw, sh) || dst.w <= 0 || dst.h <= 0)
        return;
    const float kx = (float)sw / dst.w, ky = (float)sh / dst.h;
    for (int y = 0; y < dst.h; ++y) {
        uint8_t *d = dst.at(0, y);
        for (int x = 0; x < dst.w; ++x, d += 4)
            sample(src, sx, sy, sw, sh, (x + 0.5f) * kx, (y + 0.5f) * ky, d);
    }
}

/* Draw the source rectangle rotated by deg (counter-clockwise, as Sprite#angle)
 * and zoomed, centred in dst, bilinear, replacing dst's pixels (bado_bmp rotate). */
static inline void rotateReplace(const Pixels &dst, const Pixels &src, int sx, int sy, int sw, int sh,
                                 double deg, double zx, double zy) {
    if (!clipSource(src, sx, sy, sw, sh) || zx == 0 || zy == 0)
        return;
    const double rad = deg * M_PI / 180.0;
    const double c = std::cos(rad), s = std::sin(rad);
    const double cx = dst.w / 2.0, cy = dst.h / 2.0;
    for (int y = 0; y < dst.h; ++y) {
        uint8_t *d = dst.at(0, y);
        for (int x = 0; x < dst.w; ++x, d += 4) {
            const double px = x + 0.5 - cx, py = y + 0.5 - cy;
            /* Inverse of a counter-clockwise turn on screen (y down). */
            const double ux = (px * c - py * s) / zx;
            const double uy = (px * s + py * c) / zy;
            const double fx = ux + sw / 2.0, fy = uy + sh / 2.0;
            if (fx < 0 || fy < 0 || fx > sw || fy > sh) {
                memset(d, 0, 4);
                continue;
            }
            sample(src, sx, sy, sw, sh, (float)fx, (float)fy, d);
        }
    }
}

/* Parallelogram copy: each row shifted sideways along the slope in degrees
 * (TRGSSX SkewBltR, same geometry as KGC's Ruby skew_blt). */
static inline void skewBlt(const Pixels &dst, int dx, int dy, const Pixels &src,
                           int sx, int sy, int sw, int sh, int slope, int opacity) {
    slope = std::max(-89, std::min(89, slope));
    const double off = sh / std::tan(M_PI * (90 - std::abs(slope)) / 180.0);
    const int x0 = slope >= 0 ? dx + (int)off : dx;
    const double diff = slope >= 0 ? -off / sh : off / sh;
    for (int i = 0; i < sh; ++i)
        blendBlt(dst, x0 + (int)std::lround(diff * i), dy + i, src, sx, sy + i, sw, 1,
                 BlendNormal, opacity);
}

/* ---- Polygons (TRGSSX) ---- */

struct Point { double x, y; };

static inline void argbToRgba(uint32_t argb, uint8_t out[4]) {
    out[0] = (uint8_t)(argb >> 16); out[1] = (uint8_t)(argb >> 8);
    out[2] = (uint8_t)argb; out[3] = (uint8_t)(argb >> 24);
}

/* Fill a polygon (even-odd, pixel centres). The colour runs from start at the
 * centre to end at the outline, measured against the farthest vertex. */
static inline void fillPolygon(const Pixels &p, const std::vector<Point> &pts,
                               uint32_t startArgb, uint32_t endArgb) {
    if (pts.size() < 3)
        return;
    uint8_t c0[4], c1[4];
    argbToRgba(startArgb, c0);
    argbToRgba(endArgb, c1);
    Point ctr = {0, 0};
    double top = pts[0].y, bottom = pts[0].y;
    for (const Point &q : pts) {
        ctr.x += q.x; ctr.y += q.y;
        top = std::min(top, q.y); bottom = std::max(bottom, q.y);
    }
    ctr.x /= pts.size(); ctr.y /= pts.size();
    double reach = 0;
    for (const Point &q : pts)
        reach = std::max(reach, std::hypot(q.x - ctr.x, q.y - ctr.y));
    const bool flat = memcmp(c0, c1, 4) == 0 || reach <= 0;
    std::vector<double> xs;
    for (int y = std::max(0, (int)std::floor(top)); y < std::min(p.h, (int)std::ceil(bottom) + 1); ++y) {
        const double fy = y + 0.5;
        xs.clear();
        for (size_t i = 0; i < pts.size(); ++i) {
            const Point &a = pts[i], &b = pts[(i + 1) % pts.size()];
            if ((a.y <= fy && b.y > fy) || (b.y <= fy && a.y > fy))
                xs.push_back(a.x + (fy - a.y) * (b.x - a.x) / (b.y - a.y));
        }
        std::sort(xs.begin(), xs.end());
        for (size_t i = 0; i + 1 < xs.size(); i += 2) {
            const int xa = std::max(0, (int)std::ceil(xs[i] - 0.5));
            const int xb = std::min(p.w - 1, (int)std::floor(xs[i + 1] - 0.5));
            for (int x = xa; x <= xb; ++x) {
                uint8_t c[4];
                if (flat) {
                    memcpy(c, c0, 4);
                } else {
                    const double t = std::min(1.0, std::hypot(x + 0.5 - ctr.x, fy - ctr.y) / reach);
                    for (int k = 0; k < 4; ++k)
                        c[k] = (uint8_t)std::lround(c0[k] + (c1[k] - c0[k]) * t);
                }
                over(p.at(x, y), c, 255);
            }
        }
    }
}

/* A line of the given pen width, as a filled quad with square-ish caps. */
static inline void drawLine(const Pixels &p, Point a, Point b, uint32_t argb, int width) {
    const double w = std::max(1, width) / 2.0;
    double dx = b.x - a.x, dy = b.y - a.y;
    const double len = std::hypot(dx, dy);
    if (len <= 0)
        return;
    dx /= len; dy /= len;
    const double ex = dx * w * 0.5, ey = dy * w * 0.5; /* small cap so corners meet */
    const double nx = -dy * w, ny = dx * w;
    std::vector<Point> quad = {{a.x - ex + nx, a.y - ey + ny}, {b.x + ex + nx, b.y + ey + ny},
                               {b.x + ex - nx, b.y + ey - ny}, {a.x - ex - nx, a.y - ey - ny}};
    fillPolygon(p, quad, argb, argb);
}

static inline void drawPolygon(const Pixels &p, const std::vector<Point> &pts, uint32_t argb, int width) {
    for (size_t i = 0; i < pts.size() && pts.size() >= 2; ++i)
        drawLine(p, pts[i], pts[(i + 1) % pts.size()], argb, width);
}

/* Vertices of a regular n-gon of radius r around (x, y), the first at the top. */
static inline std::vector<Point> regularPolygon(int x, int y, int r, int n) {
    std::vector<Point> pts;
    for (int i = 0; i < n && n >= 3; ++i) {
        const double a = -M_PI / 2 + 2 * M_PI * i / n;
        pts.push_back({x + r * std::cos(a), y + r * std::sin(a)});
    }
    return pts;
}

static inline void drawSpoke(const Pixels &p, int x, int y, int r, int n, uint32_t argb, int width) {
    for (const Point &q : regularPolygon(x, y, r, n))
        drawLine(p, {(double)x, (double)y}, q, argb, width);
}

/* tktk_bitmap Get/SetPixelData use the RGSS bitmap memory layout: BGRA, rows
 * bottom-up. Bitmaps saved inside Windows save files keep working. */
static inline void toWindowsBGRA(const Pixels &p, uint8_t *out) {
    for (int y = 0; y < p.h; ++y) {
        const uint8_t *s = p.at(0, p.h - 1 - y);
        for (int x = 0; x < p.w; ++x, s += 4, out += 4) {
            out[0] = s[2]; out[1] = s[1]; out[2] = s[0]; out[3] = s[3];
        }
    }
}

static inline void fromWindowsBGRA(const Pixels &p, const uint8_t *in) {
    for (int y = 0; y < p.h; ++y) {
        uint8_t *d = p.at(0, p.h - 1 - y);
        for (int x = 0; x < p.w; ++x, d += 4, in += 4) {
            d[0] = in[2]; d[1] = in[1]; d[2] = in[0]; d[3] = in[3];
        }
    }
}

} // namespace bitmapdll
} // namespace hardrpg

#endif
