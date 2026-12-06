// Native APNG frame player for PixiApngAndGif (RPG Maker MZ ApngPicture).
//
// The plugin decodes every frame of an APNG up front in JS (UPNG: inflate,
// unfilter, RGBA expand, blend) and keeps one full-size texture per frame.
// On the Vita that is tens of MB per picture and a second or more per load,
// and the lazy JS composer that replaced it still spent ~250 ms in JS per
// frame change. Here a canvas owns the compressed frames; showing frame k
// inflates and composites only the frames since the last one shown, in C++,
// with the same dispose/blend rules and arithmetic as UPNG, then hands the
// straight RGBA image to putImageData (the same path a JS put takes).
//
// Supported: 8-bit (and 1/2/4-bit palette/gray) non-interlaced PNGs. Anything
// else returns false from load and the JS composer handles it.

#include "apng_player.h"
#include "canvas2d.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <memory>
#include <unordered_map>
#include <vector>
#include <zlib.h>
#include <chrono>

namespace apng {
namespace {

struct Frame {
    uint32_t x = 0, y = 0, w = 0, h = 0;
    uint8_t dispose = 0, blend = 0;
    int delayMs = 0;
    std::vector<uint8_t> z;   // concatenated IDAT/fdAT payloads (zlib stream)
};

struct Doc {
    uint32_t W = 0, H = 0;
    uint8_t depth = 8, ctype = 6;
    uint8_t plte[256 * 3] = {};
    uint8_t trnsPal[256];
    int trnsPalN = 0;
    int trnsR = -1, trnsG = -1, trnsB = -1;   // color type 2 key
    int trnsGray = -1;                        // color type 0 key
    std::vector<Frame> frames;
    std::vector<uint8_t> comp;    // displayed image, straight RGBA
    std::vector<uint8_t> saved;   // image before the last dispose=2 frame
    bool anyRevert = false;
    int cur = -1, shown = -1;
    std::vector<uint8_t> sub;     // scratch: changed region for a partial put
    bool interlace = false;
    std::vector<uint8_t> raw, px; // scratch: unfiltered rows, frame RGBA
    std::vector<uint8_t> zbuf, pass;
};

std::unordered_map<const dom::Canvas *, std::unique_ptr<Doc>> g_docs;
Timings g_t;

double nowMs() {
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

int channels(uint8_t ctype) {
    switch (ctype) {
    case 0: return 1; case 2: return 3; case 3: return 1; case 4: return 2; case 6: return 4;
    }
    return 0;
}

// Adam7 passes: x0, y0, dx, dy.
const uint32_t kAdam[7][4] = {
    {0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};

uint8_t paeth(int a, int b, int c) {
    const int p = a + b - c;
    const int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc) return (uint8_t)a;
    return (uint8_t)(pb <= pc ? b : c);
}

// Undo the per-row filters of one (sub)image: in holds h rows of 1+bpl bytes.
bool unfilter(const uint8_t *in, uint8_t *out, uint32_t h, size_t bpl, int bpp) {
    const size_t stride = bpl + 1;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *s = in + y * stride;
        const uint8_t ft = s[0];
        s++;
        uint8_t *o = out + y * bpl;
        const uint8_t *up = y ? o - bpl : nullptr;
        switch (ft) {
        case 0: memcpy(o, s, bpl); break;
        case 1:
            for (size_t i = 0; i < bpl; i++) o[i] = (uint8_t)(s[i] + (i >= (size_t)bpp ? o[i - bpp] : 0));
            break;
        case 2:
            if (up) for (size_t i = 0; i < bpl; i++) o[i] = (uint8_t)(s[i] + up[i]);
            else memcpy(o, s, bpl);
            break;
        case 3:
            for (size_t i = 0; i < bpl; i++) {
                const int a = i >= (size_t)bpp ? o[i - bpp] : 0;
                const int b = up ? up[i] : 0;
                o[i] = (uint8_t)(s[i] + ((a + b) >> 1));
            }
            break;
        case 4:
            for (size_t i = 0; i < bpl; i++) {
                const int a = i >= (size_t)bpp ? o[i - bpp] : 0;
                const int b = up ? up[i] : 0;
                const int c = (up && i >= (size_t)bpp) ? up[i - bpp] : 0;
                o[i] = (uint8_t)(s[i] + paeth(a, b, c));
            }
            break;
        default: return false;
        }
    }
    return true;
}

// Inflate one frame into d.raw (bpl*h bytes, rows unfiltered, Adam7 passes
// scattered back into place).
bool unpack(Doc &d, const Frame &f, size_t bpl, int bpp, int bitsPx) {
    size_t need = (bpl + 1) * f.h;
    if (d.interlace) {
        need = 0;
        for (int p = 0; p < 7; p++) {
            const uint32_t pw = (f.w + kAdam[p][2] - 1 - kAdam[p][0]) / kAdam[p][2];
            const uint32_t ph = (f.h + kAdam[p][3] - 1 - kAdam[p][1]) / kAdam[p][3];
            if (f.w <= kAdam[p][0] || f.h <= kAdam[p][1] || !pw || !ph) continue;
            need += (((size_t)pw * bitsPx + 7) / 8 + 1) * ph;
        }
    }
    std::vector<uint8_t> &in = d.zbuf;
    in.assign(need, 0);
    z_stream zs{};
    if (inflateInit(&zs) != Z_OK) return false;
    zs.next_in = const_cast<uint8_t *>(f.z.data());
    zs.avail_in = (uInt)f.z.size();
    zs.next_out = in.data();
    zs.avail_out = (uInt)in.size();
    const double ti = nowMs();
    inflate(&zs, Z_FINISH);
    g_t.inflate += nowMs() - ti;
    const size_t got = in.size() - zs.avail_out;
    inflateEnd(&zs);
    if (got == 0) return false;   // a short stream leaves the rest zero, as UPNG does
    d.raw.assign(bpl * f.h, 0);
    if (!d.interlace) return unfilter(in.data(), d.raw.data(), f.h, bpl, bpp);
    size_t off = 0;
    for (int p = 0; p < 7; p++) {
        if (f.w <= kAdam[p][0] || f.h <= kAdam[p][1]) continue;
        const uint32_t pw = (f.w + kAdam[p][2] - 1 - kAdam[p][0]) / kAdam[p][2];
        const uint32_t ph = (f.h + kAdam[p][3] - 1 - kAdam[p][1]) / kAdam[p][3];
        if (!pw || !ph) continue;
        const size_t pbpl = ((size_t)pw * bitsPx + 7) / 8;
        d.pass.resize(pbpl * ph);
        if (!unfilter(in.data() + off, d.pass.data(), ph, pbpl, bpp)) return false;
        off += (pbpl + 1) * ph;
        for (uint32_t y = 0; y < ph; y++) {
            const uint8_t *src = d.pass.data() + y * pbpl;
            uint8_t *dst = d.raw.data() + (size_t)(kAdam[p][1] + y * kAdam[p][3]) * bpl;
            for (uint32_t x = 0; x < pw; x++) {
                const uint32_t dx = kAdam[p][0] + x * kAdam[p][2];
                if (bitsPx >= 8) {
                    const int B = bitsPx / 8;
                    memcpy(dst + (size_t)dx * B, src + (size_t)x * B, B);
                } else {
                    const uint32_t sb = x * bitsPx, db = dx * bitsPx;
                    const int mask = (1 << bitsPx) - 1;
                    const int v = (src[sb >> 3] >> (8 - bitsPx - (sb & 7))) & mask;
                    dst[db >> 3] |= (uint8_t)(v << (8 - bitsPx - (db & 7)));
                }
            }
        }
    }
    return true;
}

// Expand d.raw to straight RGBA in d.px (UPNG toRGBA8.decodeImage rules).
void expand(Doc &d, uint32_t w, uint32_t h, size_t bpl) {
    const size_t n = (size_t)w * h;
    d.px.resize(n * 4);
    uint8_t *l = d.px.data();
    const uint8_t *t = d.raw.data();
    const int dep = d.depth;
    if (d.ctype == 6) {
        for (uint32_t y = 0; y < h; y++) memcpy(l + (size_t)y * w * 4, t + y * bpl, (size_t)w * 4);
    } else if (d.ctype == 2) {
        for (uint32_t y = 0; y < h; y++) {
            const uint8_t *r = t + y * bpl;
            uint8_t *o = l + (size_t)y * w * 4;
            for (uint32_t x = 0; x < w; x++, r += 3, o += 4) {
                o[0] = r[0]; o[1] = r[1]; o[2] = r[2];
                o[3] = (d.trnsR >= 0 && r[0] == d.trnsR && r[1] == d.trnsG && r[2] == d.trnsB) ? 0 : 255;
            }
        }
    } else if (d.ctype == 3 && dep == 8) {
        // One packed RGBA uint32_t table entry per palette index.
        uint32_t lut[256];
        for (int v = 0; v < 256; v++) {
            uint8_t rgba[4];
            rgba[0] = d.plte[v * 3];
            rgba[1] = d.plte[v * 3 + 1];
            rgba[2] = d.plte[v * 3 + 2];
            rgba[3] = v < d.trnsPalN ? d.trnsPal[v] : 255;
            memcpy(&lut[v], rgba, 4);
        }
        for (uint32_t y = 0; y < h; y++) {
            const uint8_t *r = t + y * bpl;
            uint32_t *o32 = (uint32_t *)(l + (size_t)y * w * 4);
            for (uint32_t x = 0; x < w; x++) o32[x] = lut[r[x]];
        }
    } else if (d.ctype == 3 || d.ctype == 0) {
        const int mask = (1 << dep) - 1;
        const int scale = d.ctype == 0 ? (dep == 1 ? 255 : dep == 2 ? 85 : dep == 4 ? 17 : 1) : 1;
        for (uint32_t y = 0; y < h; y++) {
            const uint8_t *r = t + y * bpl;
            uint8_t *o = l + (size_t)y * w * 4;
            for (uint32_t x = 0; x < w; x++, o += 4) {
                int v;
                if (dep == 8) v = r[x];
                else {
                    const uint32_t bit = x * dep;
                    v = (r[bit >> 3] >> (8 - dep - (bit & 7))) & mask;
                }
                if (d.ctype == 3) {
                    o[0] = d.plte[v * 3]; o[1] = d.plte[v * 3 + 1]; o[2] = d.plte[v * 3 + 2];
                    o[3] = v < d.trnsPalN ? d.trnsPal[v] : 255;
                } else {
                    const int g = v * scale;
                    o[0] = o[1] = o[2] = (uint8_t)g;
                    o[3] = (d.trnsGray >= 0 && g == d.trnsGray * scale) ? 0 : 255;
                }
            }
        }
    } else if (d.ctype == 4) {
        for (uint32_t y = 0; y < h; y++) {
            const uint8_t *r = t + y * bpl;
            uint8_t *o = l + (size_t)y * w * 4;
            for (uint32_t x = 0; x < w; x++, r += 2, o += 4) {
                o[0] = o[1] = o[2] = r[0];
                o[3] = r[1];
            }
        }
    }
}

// UPNG _copyTile with blend 0 (source) or 1 (over), same float math and
// truncation as its Uint8Array stores.
void copyTile(const uint8_t *src, uint32_t sw, uint32_t sh, uint8_t *dst,
              uint32_t dw, uint32_t dh, uint32_t ox, uint32_t oy, int blend) {
    const uint32_t f = sw < dw ? sw : dw, hh = sh < dh ? sh : dh;
    for (uint32_t y = 0; y < hh; y++) {
        if (oy + y >= dh) break;
        const uint8_t *s = src + (size_t)y * sw * 4;
        uint8_t *a = dst + ((size_t)(oy + y) * dw + ox) * 4;
        uint32_t cols = f;
        if (ox + cols > dw) cols = dw - ox;
        if (blend == 0) { memcpy(a, s, (size_t)cols * 4); continue; }
        for (uint32_t c = 0; c < cols; c++, s += 4, a += 4) {
            const uint8_t sa = s[3];
            if (sa == 0) continue;
            if (sa == 255 || a[3] == 0) { memcpy(a, s, 4); continue; }
            const double p = sa * (1.0 / 255), v = s[0] * p, g = s[1] * p, b = s[2] * p;
            const double w = a[3] * (1.0 / 255), m = a[0] * w, yy = a[1] * w, k = a[2] * w;
            const double x = 1 - p, z = p + w * x, E = z == 0 ? 0 : 1 / z;
            a[3] = (uint8_t)(255 * z);
            a[0] = (uint8_t)((v + m * x) * E);
            a[1] = (uint8_t)((g + yy * x) * E);
            a[2] = (uint8_t)((b + k * x) * E);
        }
    }
}

bool step(Doc &d, int o) {
    const size_t N = (size_t)d.W * d.H * 4;
    if (o == 0) memset(d.comp.data(), 0, N);
    else {
        const Frame &pf = d.frames[o - 1];
        if (pf.dispose == 1) {
            for (uint32_t y = 0; y < pf.h && pf.y + y < d.H; y++) {
                uint32_t cols = pf.w;
                if (pf.x + cols > d.W) cols = d.W - pf.x;
                memset(d.comp.data() + ((size_t)(pf.y + y) * d.W + pf.x) * 4, 0, (size_t)cols * 4);
            }
        } else if (pf.dispose == 2) {
            if (!d.saved.empty()) memcpy(d.comp.data(), d.saved.data(), N);
            else memset(d.comp.data(), 0, N);
        }
    }
    const Frame &f = d.frames[o];
    const int bitsPx = channels(d.ctype) * d.depth;
    const size_t bpl = ((size_t)f.w * bitsPx + 7) / 8;
    const int bpp = (bitsPx + 7) / 8;
    double t = nowMs();
    if (!unpack(d, f, bpl, bpp, bitsPx)) return false;
    double t2 = nowMs(); g_t.unpack += t2 - t; t = t2;
    expand(d, f.w, f.h, bpl);
    t2 = nowMs(); g_t.expand += t2 - t; t = t2;
    copyTile(d.px.data(), f.w, f.h, d.comp.data(), d.W, d.H, f.x, f.y, o == 0 ? 0 : f.blend);
    g_t.blend += nowMs() - t;
    g_t.steps++;
    d.cur = o;
    if (d.anyRevert && f.dispose != 2) {
        if (d.saved.size() != N) d.saved.resize(N);
        memcpy(d.saved.data(), d.comp.data(), N);
    }
    return true;
}

} // namespace

bool load(dom::Canvas *c, const uint8_t *a, size_t len, Info *info) {
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (!c || !a || len < 8 || memcmp(a, sig, 8) != 0) return false;
    auto d = std::make_unique<Doc>();
    bool haveIHDR = false, haveACTL = false, interlace = false;
    size_t n = 8;
    while (n + 8 <= len) {
        const uint32_t clen = be32(a + n);
        const uint8_t *type = a + n + 4;
        const size_t body = n + 8;
        if (body + clen > len) break;
        const uint8_t *p = a + body;
        if (!memcmp(type, "IHDR", 4) && clen >= 13) {
            d->W = be32(p); d->H = be32(p + 4);
            d->depth = p[8]; d->ctype = p[9];
            interlace = p[12] != 0;
            haveIHDR = true;
        } else if (!memcmp(type, "PLTE", 4)) {
            memcpy(d->plte, p, clen < sizeof d->plte ? clen : sizeof d->plte);
        } else if (!memcmp(type, "tRNS", 4)) {
            if (d->ctype == 3) {
                d->trnsPalN = (int)(clen < 256 ? clen : 256);
                memcpy(d->trnsPal, p, d->trnsPalN);
            } else if (d->ctype == 0 && clen >= 2) {
                d->trnsGray = be16(p);
            } else if (d->ctype == 2 && clen >= 6) {
                d->trnsR = be16(p); d->trnsG = be16(p + 2); d->trnsB = be16(p + 4);
            }
        } else if (!memcmp(type, "acTL", 4)) {
            haveACTL = true;
        } else if (!memcmp(type, "fcTL", 4) && clen >= 26) {
            Frame f;
            f.w = be32(p + 4); f.h = be32(p + 8); f.x = be32(p + 12); f.y = be32(p + 16);
            const uint16_t num = be16(p + 20), den0 = be16(p + 22);
            const double den = den0 == 0 ? 100 : den0;
            const double v = 1000.0 * (num / den);
            f.delayMs = (int)(v + 0.5);   // Math.round for non-negative values
            f.dispose = p[24]; f.blend = p[25];
            d->frames.push_back(std::move(f));
        } else if (!memcmp(type, "IDAT", 4)) {
            // IDAT is a frame only when an fcTL came before it.
            if (!d->frames.empty()) d->frames.back().z.insert(d->frames.back().z.end(), p, p + clen);
        } else if (!memcmp(type, "fdAT", 4) && clen >= 4) {
            if (!d->frames.empty()) d->frames.back().z.insert(d->frames.back().z.end(), p + 4, p + clen);
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        n = body + clen + 4;   // skip CRC
    }
    if (!haveIHDR || !haveACTL || d->frames.size() < 2) return false;
    d->interlace = interlace;
    if (d->depth != 8 && !((d->ctype == 3 || d->ctype == 0) && (d->depth == 1 || d->depth == 2 || d->depth == 4)))
        return false;
    if (!channels(d->ctype) || d->W == 0 || d->H == 0 || d->W > 4096 || d->H > 4096) return false;
    for (const Frame &f : d->frames) {
        if (f.z.empty() || f.w == 0 || f.h == 0 || f.x + f.w > d->W || f.y + f.h > d->H) return false;
        if (f.dispose == 2) d->anyRevert = true;
    }
    d->comp.assign((size_t)d->W * d->H * 4, 0);
    if (info) {
        info->width = (int)d->W;
        info->height = (int)d->H;
        info->delays.clear();
        for (const Frame &f : d->frames) info->delays.push_back(f.delayMs);
    }
    g_docs[c] = std::move(d);
    return true;
}

const Timings &lastTimings() { return g_t; }

bool show(dom::Canvas *c, int k, dom::Canvas *target) {
    g_t = Timings();
    auto it = g_docs.find(c);
    if (it == g_docs.end()) return false;
    Doc &d = *it->second;
    if (k < 0 || k >= (int)d.frames.size()) return false;
    if (k == d.shown && !target) return true;
    // comp holds frame cur as displayed (its dispose op runs at the next step).
    // The region that differs from what this canvas shows: the frames drawn
    // now and the areas their predecessors' dispose ops cleared or restored.
    bool full = target || d.shown < 0 || d.shown != d.cur || k < d.cur;
    if (k < d.cur) d.cur = -1;
    uint32_t rx0 = d.W, ry0 = d.H, rx1 = 0, ry1 = 0;
    auto grow = [&](const Frame &f) {
        rx0 = std::min(rx0, f.x); ry0 = std::min(ry0, f.y);
        rx1 = std::max(rx1, f.x + f.w); ry1 = std::max(ry1, f.y + f.h);
    };
    for (int o = d.cur + 1; o <= k; o++) {
        if (o == 0) full = true;
        else if (d.frames[o - 1].dispose != 0) grow(d.frames[o - 1]);
        grow(d.frames[o]);
        if (!step(d, o)) return false;
    }
    const double t = nowMs();
    if (!full && rx1 > rx0 && ry1 > ry0 && (uint64_t)(rx1 - rx0) * (ry1 - ry0) * 10 < (uint64_t)d.W * d.H * 8) {
        const uint32_t w = rx1 - rx0, h = ry1 - ry0;
        d.sub.resize((size_t)w * h * 4);
        for (uint32_t y = 0; y < h; y++)
            memcpy(d.sub.data() + (size_t)y * w * 4, d.comp.data() + ((size_t)(ry0 + y) * d.W + rx0) * 4, (size_t)w * 4);
        canvas2d::putImageData(c, d.sub.data(), (int)rx0, (int)ry0, (int)w, (int)h);
        g_t.partial = 1;
    } else {
        canvas2d::putImageData(target ? target : c, d.comp.data(), 0, 0, (int)d.W, (int)d.H);
    }
    g_t.put += nowMs() - t;
    // With a target the doc's own canvas keeps what it showed before.
    if (!target) d.shown = k;
    else d.shown = -1;
    return true;
}

void forget(const dom::Canvas *c) {
    if (!g_docs.empty()) g_docs.erase(c);
}

} // namespace apng
