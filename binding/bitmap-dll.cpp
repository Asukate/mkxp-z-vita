/*
** bitmap-dll.cpp
**
** Stand-ins for the Windows bitmap helper DLLs RGSS games call through
** Win32API (MiniFFI) with a Bitmap's object_id. Nothing can load a DLL on the
** Vita, and the generic answer (return 0, draw nothing) left whole screens
** black: Kodachi of Sex's title pictures are redrawn by bado_bmp's bilinear,
** Bible Violet's HN_Light darkness layer is cut by tktk_bitmap's InvertColor
** and BlendBlt. The pixel work is in util/bitmap-dll-ops.h.
**
**  tktk_bitmap (and its old name hn_rg_bitmap): Blur, ChangeTone, ClipMask,
**    InvertColor, Mosaic, GetPixelData, SetPixelData, BlendBlt, PngSaveA,
**    GetAddress (0: there is no address to give).
**  bado_bmp: bilinear, rotate.
**  TRGSSX (KGC Bitmap Extension; a bitmap is [object_id, width, height]
**    packed): BlendBlt, RopBlt, StretchBltR, SkewBltR, DrawPolygon,
**    FillPolygon, DrawRegularPolygon, FillRegularPolygon, DrawSpoke, the
**    interpolation/smoothing mode get/set pairs, SaveToBitmapA, DllGetVersion.
**
** Not done (the caller gets the generic zero): tktk ChangeSize (a Bitmap can't
** be resized in place), TRGSSX ClipBlt (GDI regions) and its text functions.
*/

#include "bitmap-dll.h"

#if defined(__vita__) || defined(__psp2__)

#include "binding-util.h"
#include "display/bitmap.h"
#include "util/bitmap-dll-ops.h"
#include "util/debugwriter.h"

#include <cstring>
#include <string>
#include <vector>

using namespace hardrpg::bitmapdll;

DECL_TYPE(Bitmap);

namespace {

VALUE idToRef(VALUE id) {
    VALUE objectSpace = rb_const_get(rb_cObject, rb_intern("ObjectSpace"));
    return rb_funcall(objectSpace, rb_intern("_id2ref"), 1, id);
}

/* The live Bitmap with this object_id, or null. */
Bitmap *bitmapFromId(VALUE id) {
    if (!RB_INTEGER_TYPE_P(id))
        return nullptr;
    int state = 0;
    VALUE object = rb_protect(idToRef, id, &state);
    if (state) {
        rb_set_errinfo(Qnil);
        return nullptr;
    }
    if (NIL_P(object) || !rb_typeddata_is_kind_of(object, &BitmapType))
        return nullptr;
    Bitmap *bitmap = getPrivateDataNoRaise<Bitmap>(object);
    return bitmap && !bitmap->isDisposed() ? bitmap : nullptr;
}

/* TRGSSX's bitmap info: [object_id, width, height].pack('l!3'). */
Bitmap *bitmapFromInfo(VALUE info) {
    if (!RB_TYPE_P(info, T_STRING) || RSTRING_LEN(info) < (long)sizeof(long))
        return nullptr;
    long id;
    memcpy(&id, RSTRING_PTR(info), sizeof id);
    return bitmapFromId(LONG2NUM(id));
}

long arg(VALUE args, long i) {
    VALUE v = rb_ary_entry(args, i);
    if (RB_FLOAT_TYPE_P(v))
        return (long)NUM2DBL(v);
    return RB_INTEGER_TYPE_P(v) ? (long)NUM2LL(v) : 0;
}

uint32_t argColor(VALUE args, long i) {
    VALUE v = rb_ary_entry(args, i);
    return RB_INTEGER_TYPE_P(v) ? (uint32_t)NUM2LL(v) : 0;
}

/* Source pixels, copied when the source is also the destination. */
struct Source {
    std::vector<uint8_t> scratch;
    Pixels px = {nullptr, 0, 0, 0};
    bool load(Bitmap *b, Bitmap *dest) {
        const uint8_t *pixels = nullptr;
        int pitch = 0;
        if (!b || !b->dllReadPixels(scratch, &pixels, &pitch))
            return false;
        if (b == dest && pixels != scratch.data()) {
            scratch.resize((size_t)pitch * b->height());
            memcpy(scratch.data(), pixels, scratch.size());
            pixels = scratch.data();
        }
        px = {const_cast<uint8_t *>(pixels), b->width(), b->height(), pitch};
        return true;
    }
};

/* Run op on the whole bitmap's pixels. */
template <class Op> bool edit(Bitmap *b, const IntRect &area, Op op) {
    if (!b)
        return false;
    const int w = b->width(), h = b->height();
    return b->dllEditPixels(area, [&](uint8_t *data, int pitch) { op(Pixels{data, w, h, pitch}); });
}
template <class Op> bool editAll(Bitmap *b, Op op) {
    return b && edit(b, IntRect(0, 0, b->width(), b->height()), op);
}

std::vector<Point> points(VALUE packed, long n) {
    std::vector<Point> pts;
    if (!RB_TYPE_P(packed, T_STRING) || n <= 0)
        return pts;
    n = std::min(n, RSTRING_LEN(packed) / (long)(2 * sizeof(long)));
    const char *data = RSTRING_PTR(packed);
    for (long i = 0; i < n; ++i) {
        long xy[2];
        memcpy(xy, data + i * sizeof xy, sizeof xy);
        pts.push_back({(double)xy[0], (double)xy[1]});
    }
    return pts;
}

VALUE ok(bool done) { return INT2FIX(done ? 0 : -1); }

bool tktkCall(const char *name, VALUE args, VALUE *result) {
    const long argc = RARRAY_LEN(args);
    auto is = [&](const char *n, long count) { return !strcmp(name, n) && argc == count; };
    if (is("InvertColor", 1)) {
        *result = ok(editAll(bitmapFromId(rb_ary_entry(args, 0)), [](const Pixels &p) { invert(p); }));
    } else if (is("Blur", 2)) {
        const int r = (int)arg(args, 1);
        *result = ok(editAll(bitmapFromId(rb_ary_entry(args, 0)), [&](const Pixels &p) { blur(p, r); }));
    } else if (is("ChangeTone", 5)) {
        const int r = (int)arg(args, 1), g = (int)arg(args, 2), b = (int)arg(args, 3);
        *result = ok(editAll(bitmapFromId(rb_ary_entry(args, 0)),
                             [&](const Pixels &p) { changeTone(p, r, g, b); }));
    } else if (is("Mosaic", 7)) {
        const int x = (int)arg(args, 1), y = (int)arg(args, 2), w = (int)arg(args, 3), h = (int)arg(args, 4);
        const int mw = (int)arg(args, 5), mh = (int)arg(args, 6);
        *result = ok(edit(bitmapFromId(rb_ary_entry(args, 0)), IntRect(x, y, w, h),
                          [&](const Pixels &p) { mosaic(p, x, y, w, h, mw, mh); }));
    } else if (is("ClipMask", 5)) {
        Bitmap *g = bitmapFromId(rb_ary_entry(args, 0));
        Source m;
        const int x = (int)arg(args, 2), y = (int)arg(args, 3), outer = (int)arg(args, 4);
        *result = ok(m.load(bitmapFromId(rb_ary_entry(args, 1)), g) &&
                     editAll(g, [&](const Pixels &p) { clipMask(p, m.px, x, y, outer); }));
    } else if (is("BlendBlt", 10)) {
        Bitmap *dst = bitmapFromId(rb_ary_entry(args, 0));
        Source src;
        const int x = (int)arg(args, 1), y = (int)arg(args, 2);
        const int sx = (int)arg(args, 4), sy = (int)arg(args, 5), sw = (int)arg(args, 6), sh = (int)arg(args, 7);
        const int mode = (int)arg(args, 8), opacity = (int)arg(args, 9);
        *result = ok(dst && src.load(bitmapFromId(rb_ary_entry(args, 3)), dst) &&
                     edit(dst, IntRect(x, y, sw, sh), [&](const Pixels &p) {
                         blendBlt(p, x, y, src.px, sx, sy, sw, sh, mode, opacity);
                     }));
    } else if (is("GetPixelData", 3)) {
        Bitmap *b = bitmapFromId(rb_ary_entry(args, 0));
        VALUE buffer = rb_ary_entry(args, 1);
        Source src;
        bool done = false;
        if (b && RB_TYPE_P(buffer, T_STRING) && src.load(b, nullptr) &&
            RSTRING_LEN(buffer) >= (long)b->width() * b->height() * 4) {
            rb_str_modify(buffer);
            toWindowsBGRA(src.px, reinterpret_cast<uint8_t *>(RSTRING_PTR(buffer)));
            done = true;
        }
        *result = ok(done);
    } else if (is("SetPixelData", 3)) {
        Bitmap *b = bitmapFromId(rb_ary_entry(args, 0));
        VALUE data = rb_ary_entry(args, 1);
        bool done = false;
        if (b && RB_TYPE_P(data, T_STRING) && RSTRING_LEN(data) >= (long)b->width() * b->height() * 4) {
            const uint8_t *in = reinterpret_cast<const uint8_t *>(RSTRING_PTR(data));
            done = editAll(b, [&](const Pixels &p) { fromWindowsBGRA(p, in); });
        }
        *result = ok(done);
    } else if (is("PngSaveA", 4)) {
        Bitmap *b = bitmapFromId(rb_ary_entry(args, 1));
        VALUE file = rb_ary_entry(args, 0);
        if (!b || !RB_TYPE_P(file, T_STRING)) {
            *result = INT2FIX(-1);
        } else {
            std::string path(RSTRING_PTR(file), strnlen(RSTRING_PTR(file), RSTRING_LEN(file)));
            b->saveToFile(path.c_str());
            *result = INT2FIX(0);
        }
    } else if (is("GetAddress", 1)) {
        *result = INT2FIX(0);
    } else {
        return false;
    }
    return true;
}

bool badoCall(const char *name, VALUE args, VALUE *result) {
    const long argc = RARRAY_LEN(args);
    if (!strcmp(name, "bilinear") && argc == 8) {
        /* bilinear(dst, src, dst_w, dst_h, sx, sy, sw, sh): the whole of dst
         * becomes the source rectangle, smoothly scaled. */
        Bitmap *dst = bitmapFromId(rb_ary_entry(args, 0));
        Bitmap *src = bitmapFromId(rb_ary_entry(args, 1));
        if (!dst || !src || dst == src) {
            *result = INT2FIX(0);
            return true;
        }
        dst->clear();
        dst->stretchBlt(IntRect(0, 0, dst->width(), dst->height()), *src,
                        IntRect((int)arg(args, 4), (int)arg(args, 5), (int)arg(args, 6), (int)arg(args, 7)),
                        255, true);
        *result = INT2FIX(1);
        return true;
    }
    if (!strcmp(name, "rotate") && argc == 11) {
        /* rotate(dst, src, w, h, sx, sy, sw, sh, degrees, zoom_x * 1000, zoom_y * 1000) */
        Bitmap *dst = bitmapFromId(rb_ary_entry(args, 0));
        Source src;
        const int sx = (int)arg(args, 4), sy = (int)arg(args, 5), sw = (int)arg(args, 6), sh = (int)arg(args, 7);
        const double deg = (double)arg(args, 8), zx = arg(args, 9) / 1000.0, zy = arg(args, 10) / 1000.0;
        const bool done = dst && src.load(bitmapFromId(rb_ary_entry(args, 1)), dst) &&
                          editAll(dst, [&](const Pixels &p) { rotateReplace(p, src.px, sx, sy, sw, sh, deg, zx, zy); });
        *result = INT2FIX(done ? 1 : 0);
        return true;
    }
    return false;
}

int interpolationMode = 0; /* IM_DEFAULT */
int smoothingMode = 0;     /* SM_DEFAULT */

bool trgssxCall(const char *name, VALUE args, VALUE *result) {
    const long argc = RARRAY_LEN(args);
    auto is = [&](const char *n, long count) { return !strcmp(name, n) && argc == count; };
    if (is("DllGetVersion", 0)) {
        *result = INT2FIX(110);
    } else if (is("GetInterpolationMode", 0)) {
        *result = INT2FIX(interpolationMode);
    } else if (is("SetInterpolationMode", 1)) {
        interpolationMode = (int)arg(args, 0);
        *result = Qnil;
    } else if (is("GetSmoothingMode", 0)) {
        *result = INT2FIX(smoothingMode);
    } else if (is("SetSmoothingMode", 1)) {
        smoothingMode = (int)arg(args, 0);
        *result = Qnil;
    } else if (is("BlendBlt", 9) || is("RopBlt", 9)) {
        /* (dest, dx, dy, dw, dh, src, sx, sy, blend | rop) */
        Bitmap *dst = bitmapFromInfo(rb_ary_entry(args, 0));
        Source src;
        const int x = (int)arg(args, 1), y = (int)arg(args, 2), w = (int)arg(args, 3), h = (int)arg(args, 4);
        const int sx = (int)arg(args, 6), sy = (int)arg(args, 7);
        const bool rop = name[0] == 'R';
        const uint32_t code = argColor(args, 8);
        *result = ok(dst && src.load(bitmapFromInfo(rb_ary_entry(args, 5)), dst) &&
                     edit(dst, IntRect(x, y, w, h), [&](const Pixels &p) {
                         if (rop)
                             ropBlt(p, x, y, w, h, src.px, sx, sy, code);
                         else
                             blendBlt(p, x, y, src.px, sx, sy, w, h, (int)code, 255);
                     }));
    } else if (is("StretchBltR", 11)) {
        Bitmap *dst = bitmapFromInfo(rb_ary_entry(args, 0));
        Bitmap *src = bitmapFromInfo(rb_ary_entry(args, 5));
        if (!dst || !src || dst == src) {
            *result = INT2FIX(-1);
        } else {
            dst->stretchBlt(IntRect((int)arg(args, 1), (int)arg(args, 2), (int)arg(args, 3), (int)arg(args, 4)),
                            *src, IntRect((int)arg(args, 6), (int)arg(args, 7), (int)arg(args, 8), (int)arg(args, 9)),
                            (int)arg(args, 10), true);
            *result = INT2FIX(0);
        }
    } else if (is("SkewBltR", 10)) {
        /* (dest, dx, dy, src, sx, sy, sw, sh, slope, opacity) */
        Bitmap *dst = bitmapFromInfo(rb_ary_entry(args, 0));
        Source src;
        const int x = (int)arg(args, 1), y = (int)arg(args, 2);
        const int sx = (int)arg(args, 4), sy = (int)arg(args, 5), sw = (int)arg(args, 6), sh = (int)arg(args, 7);
        const int slope = (int)arg(args, 8), opacity = (int)arg(args, 9);
        *result = ok(dst && src.load(bitmapFromInfo(rb_ary_entry(args, 3)), dst) &&
                     editAll(dst, [&](const Pixels &p) { skewBlt(p, x, y, src.px, sx, sy, sw, sh, slope, opacity); }));
    } else if (is("DrawPolygon", 5)) {
        const std::vector<Point> pts = points(rb_ary_entry(args, 1), arg(args, 2));
        const uint32_t color = argColor(args, 3);
        const int width = (int)arg(args, 4);
        *result = ok(editAll(bitmapFromInfo(rb_ary_entry(args, 0)),
                             [&](const Pixels &p) { drawPolygon(p, pts, color, width); }));
    } else if (is("FillPolygon", 6)) {
        const std::vector<Point> pts = points(rb_ary_entry(args, 1), arg(args, 2));
        const uint32_t c0 = argColor(args, 3), c1 = argColor(args, 4);
        *result = ok(editAll(bitmapFromInfo(rb_ary_entry(args, 0)),
                             [&](const Pixels &p) { fillPolygon(p, pts, c0, c1); }));
    } else if (is("DrawRegularPolygon", 7) || is("DrawSpoke", 7)) {
        const int x = (int)arg(args, 1), y = (int)arg(args, 2), r = (int)arg(args, 3), n = (int)arg(args, 4);
        const uint32_t color = argColor(args, 5);
        const int width = (int)arg(args, 6);
        const bool spoke = name[4] == 'S';
        *result = ok(editAll(bitmapFromInfo(rb_ary_entry(args, 0)), [&](const Pixels &p) {
            if (spoke)
                drawSpoke(p, x, y, r, n, color, width);
            else
                drawPolygon(p, regularPolygon(x, y, r, n), color, width);
        }));
    } else if (is("FillRegularPolygon", 8)) {
        const int x = (int)arg(args, 1), y = (int)arg(args, 2), r = (int)arg(args, 3), n = (int)arg(args, 4);
        const uint32_t c0 = argColor(args, 5), c1 = argColor(args, 6);
        *result = ok(editAll(bitmapFromInfo(rb_ary_entry(args, 0)),
                             [&](const Pixels &p) { fillPolygon(p, regularPolygon(x, y, r, n), c0, c1); }));
    } else if (is("SaveToBitmapA", 2)) {
        Bitmap *b = bitmapFromInfo(rb_ary_entry(args, 1));
        VALUE file = rb_ary_entry(args, 0);
        if (!b || !RB_TYPE_P(file, T_STRING)) {
            *result = INT2FIX(-1);
        } else {
            std::string path(RSTRING_PTR(file), strnlen(RSTRING_PTR(file), RSTRING_LEN(file)));
            b->saveToFile(path.c_str());
            *result = INT2FIX(0);
        }
    } else {
        return false;
    }
    return true;
}

} // namespace

int hardrpgBitmapDllKind(const std::string &base) {
    if (base == "tktk_bitmap" || base == "hn_rg_bitmap")
        return BitmapDllTktk;
    if (base == "bado_bmp")
        return BitmapDllBado;
    if (base == "trgssx")
        return BitmapDllTrgssx;
    return BitmapDllNone;
}

bool hardrpgBitmapDllCall(int kind, const char *name, VALUE args, VALUE *result) {
    bool handled = false;
    switch (kind) {
    case BitmapDllTktk: handled = tktkCall(name, args, result); break;
    case BitmapDllBado: handled = badoCall(name, args, result); break;
    case BitmapDllTrgssx: handled = trgssxCall(name, args, result); break;
    default: break;
    }
    static bool reported[4];
    if (kind > 0 && kind < 4 && !reported[kind]) {
        reported[kind] = true;
        Debug() << "Bitmap DLL stand-in in use:" << name << (handled ? "(handled)" : "(not handled)");
    }
    return handled;
}

#endif
