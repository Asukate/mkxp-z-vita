#pragma once

#include <algorithm>
#include <cstdint>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace hardrpg {
// Windows Media Video decodes to planar 4:2:0. BT.601 studio range, 6 bits
// of fractional precision. Saturate the blue sum before narrowing on NEON.
inline void wmvRgba(uint8_t *rgba, const uint8_t *y, const uint8_t *u, const uint8_t *v, int width)
{
    int x = 0;
#ifdef __ARM_NEON
    const auto center = [](uint8x8_t plane, int offset) {
        return vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(plane)), vdupq_n_s16(offset));
    };
    for (; x + 16 <= width; x += 16) {
        int16x8_t cb = center(vld1_u8(u+x/2), 128);
        int16x8_t cr = center(vld1_u8(v+x/2), 128);
        int16x8_t r = vmulq_n_s16(cr, 102);
        int16x8_t g = vmlaq_n_s16(vmulq_n_s16(cb, -25), cr, -52);
        int16x8_t b = vmulq_n_s16(cb, 129);
        uint8x8x2_t luma = vld2_u8(y+x);
        uint8x8x2_t red, green, blue;
        for (int i=0; i<2; ++i) {
            int16x8_t l = vmulq_n_s16(center(luma.val[i],16),75);
            red.val[i]   = vqrshrun_n_s16(vaddq_s16(l, r), 6);
            green.val[i] = vqrshrun_n_s16(vaddq_s16(l, g), 6);
            blue.val[i]  = vqrshrun_n_s16(vqaddq_s16(l, b), 6);
        }
        const auto interleave = [](uint8x8x2_t p) {
            auto z = vzip_u8(p.val[0], p.val[1]);
            return vcombine_u8(z.val[0], z.val[1]);
        };
        uint8x16x4_t out = {{interleave(red), interleave(green), interleave(blue), vdupq_n_u8(255)}};
        vst4q_u8(rgba+4*x, out);
    }
#endif
    const auto clip = [](int c) { return std::min(255, std::max(0, (c+32) >> 6)); };
    for (; x < width; ++x) {
        int l = (y[x]-16)*75, cb = u[x/2]-128, cr = v[x/2]-128;
        rgba[x*4]   = clip(l+102*cr);
        rgba[x*4+1] = clip(l-25*cb-52*cr);
        rgba[x*4+2] = clip(l+129*cb);
        rgba[x*4+3] = 255;
    }
}
}
