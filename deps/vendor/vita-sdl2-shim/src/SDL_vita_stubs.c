/* HardRPG - SDL_image/TTF/sound stub implementations for Vita
 * Copyright (C) 2026 Asukate
 *
 * This file is part of HardRPG, free software under the GNU
 * General Public License v3. See LICENSES/GPL-3.0.txt at the repository root. */
/**
 * Stub implementations — bare C, no header dependencies
 */
#define _GNU_SOURCE 1
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>

#include "SDL_surface.h"
#include "SDL_error.h"
#include "SDL_ttf.h"
#include "SDL_image.h"
#include "SDL_rwops.h"
#include "SDL_video.h"
#include "SDL_pixels.h"
#include "SDL_mouse.h"
#include "SDL_stdinc.h"
#include "SDL_joystick.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include <png.h>

/* JPEG and BMP decode via stb_image, vendored above.
 * Only those decoders are compiled in to keep the stub small; PNG keeps
 * its libpng fast path. */
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
/* The Vita toolchain implements stb's TLS through libgcc emutls. On-device
 * JPEG decoding faults in pthread_mutex_unlock on its null emutls_mutex.
 * This shim uses no thread-local flip setters or stb failure-reason API;
 * decode buffers are per-call and the global flip setting stays at default.
 * Avoid that unsupported TLS path for every game using this Vita decoder. */
#ifdef __vita__
#define STBI_NO_THREAD_LOCALS
#endif
/* Large pixel buffers do not come from the C heap.
 *
 * A game that keeps creating and dropping bitmaps leaves the heap full of
 * small live blocks, and every large free region is soon split by them. To
 * the Moon ran out of room for a 3.7 MiB sprite sheet with 81 MiB free in
 * 4,400 pieces, then for a JPEG with 95 MiB free. Decoded images and large
 * bitmaps (128 KiB and more) therefore each get their own kernel memory
 * block: the kernel hands out pages, so there is nothing to fragment, and a
 * freed block goes straight back. The heap is left with small allocations.
 *
 * The blocks come from main memory that vitaGL is told to leave alone (see
 * the threshold in main.cpp), under a budget that keeps the rest for thread
 * stacks and the system. Past the budget, or if the kernel refuses, the heap
 * is used, and vitaGL's own pool after that. */
#ifdef __vita__
#include <psp2/kernel/sysmem.h>
#include <psp2/gxm.h>
#include <malloc.h>
#include <psp2/kernel/threadmgr.h>
#define VITA_BLOCK_MIN (128u * 1024u)
#define VITA_BLOCK_BUDGET (56u * 1024u * 1024u)
#define VITA_BLOCK_SLOTS 1024
extern void *vglMalloc(uint32_t size) __attribute__((weak));
extern void *vglForceAlloc(uint32_t size) __attribute__((weak));
extern void vglFree(void *addr) __attribute__((weak));
static struct {
    void *ptr;
    int uid; /* kernel block, -1 vitaGL pool, -2 mapped newlib heap */
    uint32_t size;
    int gpu_owned;
} vita_blocks[VITA_BLOCK_SLOTS];
static uint32_t vita_block_bytes;
static uint32_t vita_texture_count;
static unsigned vita_texture_slots[VITA_BLOCK_SLOTS];
static const void *vita_transfer_candidate; /* GL thread, scoped to one upload */
static int vita_allow_mapped_texture; /* GL thread, scoped to one upload */
static volatile int vita_block_lock;
/* Spins briefly, then sleeps: the Vita does not time-slice between priorities, so a pure spin
 * by a higher-priority thread (the game) never lets a lower one holding the lock (an image
 * loader, inside sceKernelAllocMemBlock) finish, and the game froze. */
static void vita_blocks_enter(void) {
    int spins = 0;
    while (__sync_lock_test_and_set(&vita_block_lock, 1)) {
        if (++spins >= 64) {
            sceKernelDelayThread(50);
            spins = 0;
        }
    }
}
/* Bytes in kernel pixel blocks, read without the lock (a hint for collections). */
uint32_t vitaPixelBlockBytes(void) { return *(volatile uint32_t *)&vita_block_bytes; }
static void vita_blocks_leave(void) { __sync_lock_release(&vita_block_lock); }
static int vita_block_register(void *ptr, int uid, uint32_t size) {
    int i;
    for (i = 0; i < VITA_BLOCK_SLOTS; ++i)
        if (!vita_blocks[i].ptr) {
            vita_blocks[i].ptr = ptr;
            vita_blocks[i].uid = uid;
            vita_blocks[i].size = size;
            vita_blocks[i].gpu_owned = 0;
            if (uid >= 0)
                vita_block_bytes += size;
            return i;
        }
    return -1;
}
static void vita_block_transfer(unsigned i) {
    vita_blocks[i].gpu_owned = 1;
    if (vita_blocks[i].uid >= 0)
        vita_block_bytes -= vita_blocks[i].size;
    vita_texture_slots[vita_texture_count] = i;
    __atomic_add_fetch(&vita_texture_count, 1, __ATOMIC_RELAXED);
}
/* Figures for the engine's memory snapshot: live blocks and their bytes. */
void vitaPixelBlockFigures(uint32_t *count, uint32_t *bytes) {
    int i;
    uint32_t n = 0;
    vita_blocks_enter();
    for (i = 0; i < VITA_BLOCK_SLOTS; ++i)
        if (vita_blocks[i].ptr && vita_blocks[i].uid >= 0 && !vita_blocks[i].gpu_owned)
            ++n;
    *count = n;
    *bytes = vita_block_bytes;
    vita_blocks_leave();
}
/* Pixel buffers that came from vitaGL's uncached pool: live count, bytes. */
void vitaPixelPoolFigures(uint32_t *count, uint32_t *bytes) {
    int i;
    uint32_t n = 0, total = 0;
    vita_blocks_enter();
    for (i = 0; i < VITA_BLOCK_SLOTS; ++i)
        if (vita_blocks[i].ptr && vita_blocks[i].uid == -1 && !vita_blocks[i].gpu_owned) {
            ++n;
            total += vita_blocks[i].size;
        }
    *count = n;
    *bytes = total;
    vita_blocks_leave();
}

/* Only a Bitmap file upload may offer its disposable decode buffer. Ordinary
 * glTexImage2D callers retain ownership, including clones and CPU surfaces. */
void vitaBeginPixelTransfer(const void *ptr) { vita_transfer_candidate = ptr; }
void vitaEndPixelTransfer(void) { vita_transfer_candidate = NULL; }
void vitaAllowMappedTexture(int allowed) { vita_allow_mapped_texture = allowed; }

/* Optional vitaGL hook. Linear RGBA uploads with matching row alignment can
 * keep the decoded buffer itself rather than allocate a second image.
 * Failure leaves ownership with SDL; success transfers it until deferred GPU
 * reclamation calls mkxp_free_texture_pixels. Cached USER_RW pages are mapped
 * in the same way as vitaGL's existing cached newlib heap. */
int mkxp_adopt_texture_pixels(const void *ptr, uint32_t bytes) {
    int i, adopted = 0;
    if (!ptr || ptr != vita_transfer_candidate || ((uintptr_t)ptr & 15u) ||
        bytes < VITA_BLOCK_MIN)
        return 0;
    vita_blocks_enter();
    for (i = 0; i < VITA_BLOCK_SLOTS; ++i)
        if (vita_blocks[i].ptr == ptr &&
            !vita_blocks[i].gpu_owned &&
            (vita_blocks[i].uid >= 0 ? ((bytes + 4095u) & ~4095u) == vita_blocks[i].size : bytes == vita_blocks[i].size)) {
            if (vita_blocks[i].uid < 0 ||
                sceGxmMapMemory(vita_blocks[i].ptr, vita_blocks[i].size,
                                SCE_GXM_MEMORY_ATTRIB_RW) >= 0) {
                vita_block_transfer(i);
                vita_transfer_candidate = NULL;
                adopted = 1;
            }
            break;
        }
    vita_blocks_leave();
    return adopted;
}

/* Used after vitaGL exhausts its pools. Reserve some general-purpose pages
 * for Ruby and IO, and release each mapped block with the texture. */
void *mkxp_alloc_texture_pixels(uint32_t bytes) {
    if (!vita_allow_mapped_texture || bytes < VITA_BLOCK_MIN || bytes >= 0x40000000u)
        return NULL;
    const uint32_t whole = (bytes + 4095u) & ~4095u;
    const uint32_t reserve = 12u * 1024u * 1024u;
    SceKernelFreeMemorySizeInfo info = {0};
    info.size = sizeof(info);
    vita_blocks_enter();
    void *base = NULL;
    if (sceKernelGetFreeMemorySize(&info) >= 0 && info.size_user > 0 &&
        (uint32_t)info.size_user >= whole + reserve) {
        int uid = sceKernelAllocMemBlock("hardrpg_texture", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, whole, NULL);
        if (uid >= 0) {
            if (sceKernelGetMemBlockBase(uid, &base) >= 0 && base &&
                sceGxmMapMemory(base, whole, SCE_GXM_MEMORY_ATTRIB_RW) >= 0) {
                const int slot = vita_block_register(base, uid, whole);
                if (slot >= 0) {
                    vita_block_transfer((unsigned)slot);
                    vita_blocks_leave();
                    return base;
                }
                sceGxmUnmapMemory(base);
            }
            sceKernelFreeMemBlock(uid);
        }
    }
    vita_blocks_leave();
    return NULL;
}

size_t mkxp_texture_pixels_size(const void *ptr) {
    unsigned i;
    size_t bytes = 0;
    if (!__atomic_load_n(&vita_texture_count, __ATOMIC_RELAXED) ||
        ((uintptr_t)ptr & 15u))
        return 0;
    vita_blocks_enter();
    for (i = 0; i < vita_texture_count; ++i)
        if (vita_blocks[vita_texture_slots[i]].ptr == ptr) {
            bytes = vita_blocks[vita_texture_slots[i]].size;
            break;
        }
    vita_blocks_leave();
    return bytes;
}

/* Called by vitaGL only after the GPU's usual deferred lifetime has ended. */
int mkxp_free_texture_pixels(void *ptr) {
    unsigned i;
    int uid = -3;
    if (!__atomic_load_n(&vita_texture_count, __ATOMIC_RELAXED) ||
        ((uintptr_t)ptr & 15u))
        return 0;
    vita_blocks_enter();
    for (i = 0; i < vita_texture_count; ++i)
        if (vita_blocks[vita_texture_slots[i]].ptr == ptr) {
            uid = vita_blocks[vita_texture_slots[i]].uid;
            vita_blocks[vita_texture_slots[i]].ptr = NULL;
            __atomic_sub_fetch(&vita_texture_count, 1, __ATOMIC_RELAXED);
            vita_texture_slots[i] = vita_texture_slots[vita_texture_count];
            break;
        }
    vita_blocks_leave();
    if (uid == -3)
        return 0;
    if (uid >= 0) {
        sceGxmUnmapMemory(ptr);
        sceKernelFreeMemBlock(uid);
    } else if (uid == -1)
        vglFree(ptr);
    else
        free(ptr);
    return 1;
}

void vitaPixelTextureFigures(uint32_t *count, uint32_t *bytes) {
    int i;
    uint32_t n = 0, total = 0;
    vita_blocks_enter();
    for (i = 0; i < VITA_BLOCK_SLOTS; ++i)
        if (vita_blocks[i].ptr && vita_blocks[i].gpu_owned) {
            ++n;
            total += vita_blocks[i].size;
        }
    *count = n;
    *bytes = total;
    vita_blocks_leave();
}
#endif

/* outside is set when the buffer must be released with vita_big_free. */
static void *vita_big_alloc(size_t size, int zero, int *outside, int reclaim_gpu) {
    void *ptr;
    if (outside)
        *outside = 0;
#ifdef __vita__
    if (size >= VITA_BLOCK_MIN && size < 0x40000000u) {
        const uint32_t whole = ((uint32_t)size + 4095u) & ~4095u;
        vita_blocks_enter();
        if (vita_block_bytes + whole <= VITA_BLOCK_BUDGET) {
            void *base = NULL;
            int uid = sceKernelAllocMemBlock("hardrpg_pixels", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, whole, NULL);
            if (uid >= 0 && sceKernelGetMemBlockBase(uid, &base) >= 0 && base &&
                vita_block_register(base, uid, whole) >= 0) {
                vita_blocks_leave();
                if (zero)
                    memset(base, 0, size);
                if (outside)
                    *outside = 1;
                return base;
            }
            if (uid >= 0)
                sceKernelFreeMemBlock(uid);
        }
        vita_blocks_leave();
    }
#endif
#ifdef __vita__
    /* The complete newlib heap is already mapped by vitaGL. Keep large
     * fallback pixel buffers texture-aligned and track their ownership too. */
    if (size >= 8u * 1024u * 1024u && size < 0x40000000u) {
        ptr = memalign(64, size);
        if (ptr) {
            int kept;
            vita_blocks_enter();
            kept = vita_block_register(ptr, -2, (uint32_t)size);
            vita_blocks_leave();
            if (kept < 0) {
                free(ptr);
                return NULL;
            }
            if (zero)
                memset(ptr, 0, size);
            if (outside)
                *outside = 1;
            return ptr;
        }
    } else
#endif
        ptr = zero ? calloc(1, size) : malloc(size);
#ifdef __vita__
    if (!ptr && size >= 64u * 1024u && size < 0x40000000u && vglMalloc && vglFree) {
        ptr = vglMalloc((uint32_t)size);
        /* Only the synchronous bitmap decoder may finish the GL scene and
         * collect storage that still sits in vitaGL's deferred free queue. */
        if (!ptr && reclaim_gpu && size >= 8u * 1024u * 1024u && vglForceAlloc)
            ptr = vglForceAlloc((uint32_t)size);
        if (ptr) {
            int kept;
            vita_blocks_enter();
            kept = vita_block_register(ptr, -1, (uint32_t)size);
            vita_blocks_leave();
            if (kept < 0) {
                vglFree(ptr);
                return NULL;
            }
            if (zero)
                memset(ptr, 0, size);
            if (outside)
                *outside = 1;
        }
    }
#endif
    (void)reclaim_gpu;
    return ptr;
}

static void vita_big_free(void *ptr) {
#ifdef __vita__
    int i, uid = 0, found = 0;
    if (!ptr)
        return;
    vita_blocks_enter();
    for (i = 0; i < VITA_BLOCK_SLOTS; ++i)
        if (vita_blocks[i].ptr == ptr) {
            /* SDL releases the surface shell after a successful handoff.
             * The block now belongs to the GPU's deferred free queue. */
            if (vita_blocks[i].gpu_owned) {
                vita_blocks_leave();
                return;
            }
            uid = vita_blocks[i].uid;
            if (uid >= 0)
                vita_block_bytes -= vita_blocks[i].size;
            vita_blocks[i].ptr = NULL;
            found = 1;
            break;
        }
    vita_blocks_leave();
    if (found) {
        if (uid >= 0)
            sceKernelFreeMemBlock(uid);
        else if (uid == -1)
            vglFree(ptr);
        else
            free(ptr);
        return;
    }
#endif
    free(ptr);
}

/* stb_image (JPEG) allocates its output and working buffers through these. */
static void *vita_stbi_malloc(size_t size) { return vita_big_alloc(size, 0, NULL, 0); }
static void *vita_stbi_realloc(void *old, size_t old_size, size_t size) {
    void *ptr = vita_big_alloc(size, 0, NULL, 0);
    if (ptr && old)
        memcpy(ptr, old, old_size < size ? old_size : size);
    if (ptr || !size)
        vita_big_free(old);
    return ptr;
}
#define STBI_MALLOC(size) vita_stbi_malloc(size)
#define STBI_REALLOC_SIZED(ptr, old_size, size) vita_stbi_realloc(ptr, old_size, size)
#define STBI_FREE(ptr) vita_big_free(ptr)

#define VITA_SURFACE_POOL_PIXELS 0x40000000u
#define VITA_SURFACE_CROPPED_IMAGE 0x20000000u

int SDL_VitaGetImageCrop(const SDL_Surface *surface, SDL_VitaImageCrop *crop) {
    if (!(surface->flags & VITA_SURFACE_CROPPED_IMAGE) || !surface->userdata)
        return 0;
    *crop = *(const SDL_VitaImageCrop *)surface->userdata;
    return 1;
}

#define VITA_SURFACE_BANDED_IMAGE 0x10000000u

const SDL_VitaImageBands *SDL_VitaGetImageBands(const SDL_Surface *surface) {
    if (!surface || !(surface->flags & VITA_SURFACE_BANDED_IMAGE) || !surface->userdata)
        return NULL;
    return (const SDL_VitaImageBands *)surface->userdata;
}

static void vita_free_band(SDL_VitaImageBand *band) {
    if (!band->pixels)
        return;
    if (band->fromPool)
        vita_big_free(band->pixels);
    else
        free(band->pixels);
    band->pixels = NULL;
}

void SDL_VitaReleaseImageBand(SDL_Surface *surface, int index) {
    SDL_VitaImageBands *bands;
    if (!surface || !(surface->flags & VITA_SURFACE_BANDED_IMAGE) || !surface->userdata)
        return;
    bands = (SDL_VitaImageBands *)surface->userdata;
    if (index >= 0 && index < bands->count)
        vita_free_band(&bands->band[index]);
}

static void vita_free_bands(SDL_VitaImageBands *bands) {
    int i;
    if (!bands)
        return;
    for (i = 0; i < bands->count; ++i)
        vita_free_band(&bands->band[i]);
    free(bands);
}
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

struct ifaddrs;

/* SDL2_ttf stubs */
struct TTF_Font {
    /* Keep FT_Face first: mkxp-z intentionally obtains it from TTF_Font. */
    FT_Face face;
    unsigned char *data;
    size_t data_size;
    int point_size;
    int style;
    int outline;
    int kerning;
    int hinting;
};

static FT_Library vita_ft_library;
static int vita_ft_ready;
static char vita_ttf_error[256];

static int vita_ttf_init_library(void) {
    if (vita_ft_ready)
        return 0;
    if (FT_Init_FreeType(&vita_ft_library)) {
        snprintf(vita_ttf_error, sizeof(vita_ttf_error), "FreeType init failed");
        return -1;
    }
    vita_ft_ready = 1;
    return 0;
}

static void vita_ttf_set_error(const char *message) {
    snprintf(vita_ttf_error, sizeof(vita_ttf_error), "%s", message ? message : "");
}

static uint32_t vita_read_utf8(const char **text) {
    const unsigned char *p = (const unsigned char *)*text;
    uint32_t codepoint;
    if (!*p)
        return 0;
    if (p[0] < 0x80) {
        *text += 1;
        return p[0];
    }
    if ((p[0] & 0xe0) == 0xc0 && p[1]) {
        codepoint = ((uint32_t)(p[0] & 0x1f) << 6) | (p[1] & 0x3f);
        *text += 2;
        return codepoint;
    }
    if ((p[0] & 0xf0) == 0xe0 && p[1] && p[2]) {
        codepoint = ((uint32_t)(p[0] & 0x0f) << 12) |
                    ((uint32_t)(p[1] & 0x3f) << 6) | (p[2] & 0x3f);
        *text += 3;
        return codepoint;
    }
    if ((p[0] & 0xf8) == 0xf0 && p[1] && p[2] && p[3]) {
        codepoint = ((uint32_t)(p[0] & 0x07) << 18) |
                    ((uint32_t)(p[1] & 0x3f) << 12) |
                    ((uint32_t)(p[2] & 0x3f) << 6) | (p[3] & 0x3f);
        *text += 4;
        return codepoint;
    }
    *text += 1;
    return 0xfffd;
}

static int vita_utf8_metrics(TTF_Font *font, const char *text, int *width, int *height) {
    const char *p = text ? text : "";
    int pen = 0;
    int max_top = 0;
    int max_bottom = 0;
    while (*p) {
        uint32_t codepoint = vita_read_utf8(&p);
        FT_UInt glyph = FT_Get_Char_Index(font->face, codepoint);
        if (FT_Load_Glyph(font->face, glyph, FT_LOAD_DEFAULT))
            continue;
        pen += (int)(font->face->glyph->advance.x >> 6);
        if (font->face->glyph->metrics.horiBearingY >> 6 > max_top)
            max_top = (int)(font->face->glyph->metrics.horiBearingY >> 6);
        {
            int bottom = (int)((font->face->glyph->metrics.height -
                                font->face->glyph->metrics.horiBearingY) >> 6);
            if (bottom > max_bottom)
                max_bottom = bottom;
        }
    }
    if (width)
        *width = pen;
    if (height)
        *height = max_top + max_bottom;
    return 0;
}

static void *vita_alloc_pixels(size_t rows, size_t pitch, int *from_pool, int reclaim_gpu) {
    *from_pool = 0;
    if (pitch && rows > 0x7fffffffu / pitch)
        return NULL;
    return vita_big_alloc(rows * pitch, 1, from_pool, reclaim_gpu);
}

static SDL_Surface *vita_make_surface(int width, int height, int reclaim_gpu) {
    SDL_PixelFormat *format;
    SDL_Surface *surface;
    if (width < 1)
        width = 1;
    if (height < 1)
        height = 1;
    format = SDL_AllocFormat(SDL_PIXELFORMAT_ABGR8888);
    if (!format)
        return NULL;
    surface = (SDL_Surface *)calloc(1, sizeof(*surface));
    if (!surface) {
        SDL_FreeFormat(format);
        return NULL;
    }
    surface->format = format;
    surface->w = width;
    surface->h = height;
    surface->pitch = width * 4;
    {
        int from_pool;
        surface->pixels = vita_alloc_pixels((size_t)height, (size_t)surface->pitch, &from_pool, reclaim_gpu);
        if (from_pool)
            surface->flags |= VITA_SURFACE_POOL_PIXELS;
    }
    if (!surface->pixels) {
        SDL_FreeSurface(surface);
        return NULL;
    }
    surface->clip_rect.x = 0;
    surface->clip_rect.y = 0;
    surface->clip_rect.w = (int16_t)width;
    surface->clip_rect.h = (int16_t)height;
    return surface;
}

static void vita_blend_glyph(SDL_Surface *surface, FT_Bitmap *bitmap,
                             int x, int y, SDL_Color color) {
    int row;
    for (row = 0; row < (int)bitmap->rows; ++row) {
        int col;
        for (col = 0; col < (int)bitmap->width; ++col) {
            int dx = x + col;
            int dy = y + row;
            unsigned char coverage;
            uint8_t *pixel;
            if (dx < 0 || dy < 0 || dx >= surface->w || dy >= surface->h)
                continue;
            coverage = bitmap->buffer[row * bitmap->pitch + col];
            if (!coverage)
                continue;
            pixel = (uint8_t *)surface->pixels + dy * surface->pitch + dx * 4;
            pixel[0] = color.r;
            pixel[1] = color.g;
            pixel[2] = color.b;
            pixel[3] = (uint8_t)(((unsigned int)coverage * color.a) / 255u);
        }
    }
}

static SDL_Surface *vita_render_utf8(TTF_Font *font, const char *text, SDL_Color color) {
    int width = 0;
    int height = 0;
    int baseline;
    int pen = 0;
    const char *p;
    SDL_Surface *surface;
    if (!font || !font->face) {
        vita_ttf_set_error("invalid font");
        return NULL;
    }
    vita_utf8_metrics(font, text, &width, &height);
    baseline = (int)(font->face->size->metrics.ascender >> 6);
    height = height > baseline ? height : (int)(font->face->size->metrics.height >> 6);
    surface = vita_make_surface(width + font->outline * 2 + 2,
                                height + font->outline * 2 + 2, 0);
    if (!surface)
        return NULL;
    p = text ? text : "";
    while (*p) {
        uint32_t codepoint = vita_read_utf8(&p);
        FT_UInt glyph = FT_Get_Char_Index(font->face, codepoint);
        if (FT_Load_Glyph(font->face, glyph, FT_LOAD_RENDER))
            continue;
        vita_blend_glyph(surface, &font->face->glyph->bitmap,
                         pen + font->face->glyph->bitmap_left + font->outline,
                         baseline - font->face->glyph->bitmap_top + font->outline,
                         color);
        pen += (int)(font->face->glyph->advance.x >> 6);
    }
    return surface;
}

/* mkxp-z supplies the canonical FreeType-backed SDL_ttf ABI in
 * src/vita_stubs.cpp.  Keep the local helpers above for the PNG/surface
 * implementation, but do not export a second set of TTF symbols: the link
 * uses --allow-multiple-definition and otherwise mixes open/render paths. */
#if 0
TTF_Font *TTF_OpenFont(const char *f, int p) {
    SDL_RWops *ops = SDL_RWFromFile(f, "rb");
    if (!ops)
        return NULL;
    return TTF_OpenFontRW(ops, 1, p);
}

TTF_Font *TTF_OpenFontRW(SDL_RWops *s, int freesrc, int p) {
    Sint64 size;
    size_t read_size;
    TTF_Font *font;
    FT_Face face = NULL;
    if (vita_ttf_init_library() != 0 || !s) {
        if (freesrc && s) SDL_RWclose(s);
        return NULL;
    }
    size = SDL_RWsize(s);
    if (size <= 0 || size > (Sint64)SIZE_MAX) {
        vita_ttf_set_error("invalid font stream size");
        if (freesrc) SDL_RWclose(s);
        return NULL;
    }
    read_size = (size_t)size;
    font = (TTF_Font *)calloc(1, sizeof(*font));
    if (!font) {
        if (freesrc) SDL_RWclose(s);
        return NULL;
    }
    font->data = (unsigned char *)malloc(read_size);
    font->data_size = read_size;
    if (!font->data || SDL_RWseek(s, 0, RW_SEEK_SET) < 0 ||
        SDL_RWread(s, font->data, 1, read_size) != read_size ||
        FT_New_Memory_Face(vita_ft_library, font->data, (FT_Long)read_size, 0, &face)) {
        vita_ttf_set_error("unable to read font");
        if (freesrc) SDL_RWclose(s);
        free(font->data);
        free(font);
        return NULL;
    }
    if (freesrc)
        SDL_RWclose(s);
    font->face = face;
    font->point_size = p > 0 ? p : 16;
    font->kerning = 1;
    if (FT_Set_Pixel_Sizes(font->face, 0, (unsigned int)font->point_size)) {
        TTF_CloseFont(font);
        vita_ttf_set_error("unable to set font size");
        return NULL;
    }
    return font;
}
int TTF_GetFontStyle(TTF_Font *f) { return f ? f->style : 0; }
void TTF_SetFontStyle(TTF_Font *f, int s) { if (f) f->style = s; }
int TTF_FontHeight(TTF_Font *f) { return f && f->face ? (int)(f->face->size->metrics.height >> 6) : 0; }
void TTF_CloseFont(TTF_Font *f) {
    if (!f) return;
    if (f->face) FT_Done_Face(f->face);
    free(f->data);
    free(f);
}
int TTF_Init(void) { return vita_ttf_init_library(); }
void TTF_Quit(void) {
    if (vita_ft_ready) {
        FT_Done_FreeType(vita_ft_library);
        vita_ft_ready = 0;
    }
}
int TTF_SizeUTF8(TTF_Font *f, const char *t, int *w, int *h) {
    if (!f || !f->face) return -1;
    return vita_utf8_metrics(f, t, w, h);
}
void TTF_SetFontKerning(TTF_Font *f, int a) { if (f) f->kerning = a; }
int TTF_GetFontOutline(TTF_Font *f) { return f ? f->outline : 0; }
void TTF_SetFontOutline(TTF_Font *f, int o) { if (f) f->outline = o; }
const char *TTF_FontFaceFamilyName(TTF_Font *f) {
    return f && f->face && f->face->family_name ? f->face->family_name : "Vita Sans";
}
const char *TTF_FontFaceStyleName(TTF_Font *f) {
    return f && f->face && f->face->style_name ? f->face->style_name : "Regular";
}
int TTF_SetFontSize(TTF_Font *f, int p) {
    if (!f || !f->face || FT_Set_Pixel_Sizes(f->face, 0, p > 0 ? (unsigned int)p : 1))
        return -1;
    f->point_size = p;
    return 0;
}
void TTF_SetFontHinting(TTF_Font *f, int h) { if (f) f->hinting = h; }
int TTF_GlyphMetrics(TTF_Font *f, Uint16 ch, int *mnx, int *mxx, int *mny, int *mxy, int *adv) {
    if (!f || !f->face || FT_Load_Char(f->face, ch, FT_LOAD_DEFAULT)) return -1;
    if (mnx) *mnx = (int)(f->face->glyph->metrics.horiBearingX >> 6);
    if (mxx) *mxx = (int)((f->face->glyph->metrics.horiBearingX + f->face->glyph->metrics.width) >> 6);
    if (mny) *mny = (int)((f->face->glyph->metrics.horiBearingY - f->face->glyph->metrics.height) >> 6);
    if (mxy) *mxy = (int)(f->face->glyph->metrics.horiBearingY >> 6);
    if (adv) *adv = (int)(f->face->glyph->advance.x >> 6);
    return 0;
}
int TTF_MeasureUTF8(TTF_Font *f, const char *t, int mw, int *ext, int *cnt) {
    int width = 0;
    int count = 0;
    const char *p = t ? t : "";
    if (!f || !f->face) return -1;
    while (*p) {
        const char *before = p;
        uint32_t codepoint = vita_read_utf8(&p);
        FT_UInt glyph = FT_Get_Char_Index(f->face, codepoint);
        if (FT_Load_Glyph(f->face, glyph, FT_LOAD_DEFAULT)) continue;
        width += (int)(f->face->glyph->advance.x >> 6);
        if (mw > 0 && width > mw) { p = before; break; }
        ++count;
    }
    if (ext) *ext = width;
    if (cnt) *cnt = count;
    return 0;
}
SDL_Surface *TTF_RenderUTF8_Blended(TTF_Font *f, const char *t, SDL_Color c) {
    return vita_render_utf8(f, t, c);
}
SDL_Surface *TTF_RenderUTF8_Solid(TTF_Font *f, const char *t, SDL_Color c) {
    return vita_render_utf8(f, t, c);
}
#endif

/* mkxp-z links its real SDL_sound/OpenAL compatibility implementation.  Keep
 * these historical no-op definitions available only for explicitly isolated
 * SDL probes; exporting them from libSDL2 silently overrides real game audio
 * because SDL appears earlier in the static link group. */
#ifdef SDL_VITA_ENABLE_AUDIO_STUBS

/* Sound_Sample forward declaration (used by Sound_Seek) */
struct Sound_Sample;
typedef struct Sound_Sample Sound_Sample;

/* Sound_AudioInfo struct needed by mkxp-z */
typedef struct {
    Uint16 format;
    Uint8 channels;
    Uint8 rate;
} Sound_AudioInfo;

/* SDL_sound stubs */
int Sound_Init(void) { return 1; }
void Sound_Quit(void) {}
const char *Sound_GetError(void) { return ""; }
Sound_Sample *Sound_NewSample(void *rw, const char *ext, Sound_AudioInfo *desired, Uint32 bufferSize) { (void)rw;(void)ext;(void)desired;(void)bufferSize; return (Sound_Sample*)1; }
void Sound_FreeSample(Sound_Sample *sample) { (void)sample; }
Uint32 Sound_Decode(Sound_Sample *sample) { (void)sample; return 0; }
Uint32 Sound_DecodeAll(Sound_Sample *sample) { (void)sample; return 0; }
void Sound_Rewind(Sound_Sample *sample) { (void)sample; }
int Sound_Seek(Sound_Sample *sample, Uint32 ms) { (void)sample;(void)ms; return 0; }

/* OpenAL stubs */
typedef void ALCdevice;
typedef void ALCcontext;
typedef int ALCenum;
typedef int ALCsizei;
typedef int ALCint;
typedef unsigned int ALCuint;
typedef char ALCchar;
#define ALC_TRUE 1
#define ALC_FALSE 0
#define ALC_NO_ERROR 0
ALCdevice *alcOpenDevice(const char *d) { (void)d; return (ALCdevice*)1; }
int alcCloseDevice(ALCdevice *d) { (void)d; return 1; }
ALCcontext *alcCreateContext(ALCdevice *d, const ALCint *a) { (void)d;(void)a; return (ALCcontext*)1; }
int alcMakeContextCurrent(ALCcontext *c) { (void)c; return 1; }
void alcDestroyContext(ALCcontext *c) { (void)c; }
ALCcontext *alcGetCurrentContext(void) { return (ALCcontext*)1; }
ALCdevice *alcGetContextsDevice(ALCcontext *c) { (void)c; return (ALCdevice*)1; }
ALCenum alcGetError(ALCdevice *d) { (void)d; return 0; }
const ALCchar *alcGetString(ALCdevice *d, ALCenum p) { (void)d;(void)p; return ""; }
void alcGetIntegerv(ALCdevice *d, ALCenum p, ALCsizei s, ALCint *v) { (void)d;(void)p;(void)s; if(v)*v=0; }
int alcIsExtensionPresent(ALCdevice *d, const ALCchar *e) { (void)d;(void)e; return 0; }
void *alcGetProcAddress(ALCdevice *d, const ALCchar *f) { (void)d;(void)f; return (void*)1; }

typedef unsigned int ALuint;
typedef int ALenum;
typedef int ALint;
typedef float ALfloat;
typedef int ALsizei;
typedef void ALvoid;
typedef char ALchar;
#define AL_NO_ERROR 0
ALenum alGetError(void) { return 0; }
void alGenBuffers(ALsizei n, ALuint *b) { static ALuint c=1; for(ALsizei i=0;i<n;i++) b[i]=c++; }
void alDeleteBuffers(ALsizei n, const ALuint *b) { (void)n;(void)b; }
void alBufferData(ALuint b, ALenum f, const ALvoid *d, ALsizei s, ALsizei fr) { (void)b;(void)f;(void)d;(void)s;(void)fr; }
void alGenSources(ALsizei n, ALuint *s) { static ALuint c=1; for(ALsizei i=0;i<n;i++) s[i]=c++; }
void alDeleteSources(ALsizei n, const ALuint *s) { (void)n;(void)s; }
void alSourcei(ALuint s, ALenum p, ALint v) { (void)s;(void)p;(void)v; }
void alSourcef(ALuint s, ALenum p, ALfloat v) { (void)s;(void)p;(void)v; }
void alSourcePlay(ALuint s) { (void)s; }
void alSourceStop(ALuint s) { (void)s; }
void alSourcePause(ALuint s) { (void)s; }
void alGetSourcei(ALuint s, ALenum p, ALint *v) { (void)s;(void)p; if(v)*v=0; }
void alGetSourcef(ALuint s, ALenum p, ALfloat *v) { (void)s;(void)p; if(v)*v=0.0f; }
void alSourceQueueBuffers(ALuint s, ALsizei n, const ALuint *b) { (void)s;(void)n;(void)b; }
void alSourceUnqueueBuffers(ALuint s, ALsizei n, ALuint *b) { (void)s;(void)n;(void)b; }
const ALchar *alGetString(ALenum p) { (void)p; return ""; }
void alGetIntegerv(ALenum p, ALint *v) { (void)p; if(v)*v=0; }
void alListenerf(ALenum p, ALfloat v) { (void)p;(void)v; }
void alDistanceModel(ALenum m) { (void)m; }

#endif /* SDL_VITA_ENABLE_AUDIO_STUBS */

static char vita_img_error[256];

static void vita_img_set_error(const char *message) {
    snprintf(vita_img_error, sizeof(vita_img_error), "%s", message ? message : "");
    SDL_SetError("%s", vita_img_error);
}

typedef struct VitaPNGReader {
    SDL_RWops *source;
    size_t size;
    size_t position;
    volatile int failed;
} VitaPNGReader;

static void vita_png_read(png_structp png_ptr, png_bytep out, png_size_t length) {
    VitaPNGReader *reader = (VitaPNGReader *)png_get_io_ptr(png_ptr);
    if (!reader || reader->position > reader->size ||
        length > reader->size - reader->position ||
        SDL_RWread(reader->source, out, 1, length) != length) {
        if (reader) reader->failed = 1;
        png_error(png_ptr, "incomplete image stream read");
        return;
    }
    reader->position += length;
}

static unsigned char *vita_read_rw(SDL_RWops *src, size_t *size_out, int freesrc) {
    Sint64 size;
    unsigned char *data;
    size_t read_size;
    if (!src) {
        vita_img_set_error("image stream is null");
        return NULL;
    }
    size = SDL_RWsize(src);
    if (size <= 0 || (uint64_t)size > SIZE_MAX) {
        vita_img_set_error("invalid image stream size");
        if (freesrc) SDL_RWclose(src);
        return NULL;
    }
    read_size = (size_t)size;
    data = (unsigned char *)malloc(read_size);
    if (!data) {
        vita_img_set_error("out of memory reading image");
    } else if (SDL_RWseek(src, 0, RW_SEEK_SET) < 0) {
        vita_img_set_error("unable to seek image stream");
        free(data);
        data = NULL;
    } else if (SDL_RWread(src, data, 1, read_size) != read_size) {
        vita_img_set_error("incomplete image stream read");
        free(data);
        data = NULL;
    }
    if (freesrc) SDL_RWclose(src);
    if (size_out) *size_out = data ? read_size : 0;
    return data;
}

extern void vitaImageFailure(const char *, unsigned, unsigned, size_t) __attribute__((weak));
static void vita_image_failure(const char *stage, unsigned width, unsigned height, size_t size) {
    if (vitaImageFailure) vitaImageFailure(stage, width, height, size);
}

/* Scan normalized rows with the bitmap's exact RGBA and padding rules.
 * Full storage already failed, so try any smaller padded rectangle. */
static int vita_png_scan_crop(png_structp png, unsigned width, unsigned height,
                              unsigned char *row, SDL_VitaImageCrop *crop) {
    unsigned x, y;
    int left = width, top = height, right = 0, bottom = 0;
    Uint32 background = 0;
    for (y = 0; y < height; ++y) {
        png_read_row(png, row, NULL);
        if (!y) {
            memcpy(&background, row, 4);
            if (background >> 24)
                return 0;
        }
        for (x = 0; x < width; ++x) {
            Uint32 pixel;
            memcpy(&pixel, row + x * 4u, 4);
            if (pixel != background) {
                if ((int)x < left) left = x;
                if ((int)x + 1 > right) right = x + 1;
                if ((int)y < top) top = y;
                bottom = y + 1;
            }
        }
        if (!left && !top && right == (int)width && bottom == (int)height)
            return 0;
    }
    if (!right)
        left = top = 0, right = bottom = 1;
    else {
        left = left > 4 ? left - 4 : 0;
        top = top > 4 ? top - 4 : 0;
        right = right + 4 < (int)width ? right + 4 : (int)width;
        bottom = bottom + 4 < (int)height ? bottom + 4 : (int)height;
    }
    if (right - left == (int)width && bottom - top == (int)height)
        return 0;
    crop->x = left; crop->y = top;
    crop->width = right - left; crop->height = bottom - top;
    crop->logicalWidth = width; crop->logicalHeight = height;
    crop->background = background;
    return 1;
}

#define VITA_BAND_ROWS 128

/* Bands built so far, freed if libpng bails out mid-image. */
static SDL_VitaImageBands *vita_bands_pending;


/* Keeps the columns of a staged band that differ from a transparent
 * background (4 texels of it kept around them, as for a crop), or all of them
 * for an opaque one. Returns 0 when the band shows nothing. */
static int vita_band_extent(const unsigned char *rows, unsigned width, int count,
                            Uint32 background, int *left, int *right) {
    int r;
    unsigned x;
    if (background >> 24) {
        *left = 0;
        *right = (int)width;
        return 1;
    }
    *left = (int)width;
    *right = 0;
    for (r = 0; r < count; ++r) {
        const unsigned char *row = rows + (size_t)r * width * 4u;
        for (x = 0; x < width; ++x) {
            Uint32 pixel;
            memcpy(&pixel, row + x * 4u, 4);
            if (pixel != background) {
                if ((int)x < *left) *left = x;
                if ((int)x + 1 > *right) *right = x + 1;
            }
        }
    }
    if (*right <= *left)
        return 0;
    *left = *left > 4 ? *left - 4 : 0;
    *right = *right + 4 < (int)width ? *right + 4 : (int)width;
    return 1;
}

/* One pass over the rows: each band (its rows plus one above and below) is
 * staged at full width, trimmed, and copied into an allocation of its own. */
static SDL_Surface *vita_png_decode_bands(png_structp png, unsigned width, unsigned height,
                                          unsigned char *staging) {
    const int count = (int)((height + VITA_BAND_ROWS - 1) / VITA_BAND_ROWS);
    const size_t rowbytes = (size_t)width * 4u;
    SDL_VitaImageBands *bands;
    SDL_Surface *surface;
    Uint32 background = 0;
    int k, staged = 0, stagedTop = 0;
    bands = (SDL_VitaImageBands *)calloc(1, sizeof(*bands) + sizeof(SDL_VitaImageBand) * count);
    if (!bands)
        return NULL;
    bands->logicalWidth = (int)width;
    bands->logicalHeight = (int)height;
    vita_bands_pending = bands;
    for (k = 0; k < count; ++k) {
        const int ownTop = k * VITA_BAND_ROWS;
        const int ownBottom = ownTop + VITA_BAND_ROWS < (int)height ? ownTop + VITA_BAND_ROWS : (int)height;
        const int top = ownTop > 0 ? ownTop - 1 : 0;
        const int bottom = ownBottom < (int)height ? ownBottom + 1 : (int)height;
        int left, right;
        /* Keep the rows this band shares with the previous one. */
        if (staged && stagedTop < top) {
            const int drop = top - stagedTop;
            memmove(staging, staging + (size_t)drop * rowbytes, (size_t)(staged - drop) * rowbytes);
            staged -= drop;
            stagedTop = top;
        }
        while (stagedTop + staged < bottom) {
            png_read_row(png, staging + (size_t)staged * rowbytes, NULL);
            if (!k && !staged)
                memcpy(&background, staging, 4);
            ++staged;
        }
        if (vita_band_extent(staging, width, bottom - top, background, &left, &right)) {
            SDL_VitaImageBand *band = &bands->band[bands->count];
            int r;
            band->x = left;
            band->y = top;
            band->width = right - left;
            band->height = bottom - top;
            band->ownTop = ownTop;
            band->ownBottom = ownBottom;
            band->pixels = vita_alloc_pixels((size_t)band->height, (size_t)band->width * 4u,
                                             &band->fromPool, 1);
            if (!band->pixels) {
                vita_bands_pending = NULL;
                vita_free_bands(bands);
                return NULL;
            }
            ++bands->count;
            for (r = 0; r < band->height; ++r)
                memcpy((unsigned char *)band->pixels + (size_t)r * band->width * 4u,
                       staging + (size_t)r * rowbytes + (size_t)left * 4u, (size_t)band->width * 4u);
        }
    }
    vita_bands_pending = NULL;
    bands->background = background;
    if (!bands->count) {
        /* Nothing differs from the background: one 1x1 band of it. */
        SDL_VitaImageBand *band = &bands->band[0];
        band->width = band->height = 1;
        band->pixels = malloc(4);
        if (!band->pixels) {
            vita_free_bands(bands);
            return NULL;
        }
        memcpy(band->pixels, &background, 4);
        bands->count = 1;
    }
    surface = vita_make_surface(1, 1, 0);
    if (!surface) {
        vita_free_bands(bands);
        return NULL;
    }
    surface->userdata = bands;
    surface->flags |= VITA_SURFACE_BANDED_IMAGE;
    return surface;
}

static SDL_Surface *vita_png_decode(SDL_RWops *source, size_t size,
                                    int allow_sparse, const SDL_VitaImageCrop *requested,
                                    int banded) {
    png_structp png = NULL;
    png_infop info = NULL;
    /* These values change after setjmp and must survive a libpng longjmp. */
    png_bytep *volatile rows = NULL;
    png_bytep volatile scratch = NULL;
    SDL_Surface *volatile surface = NULL;
    VitaPNGReader reader = {source, size, 0, 0};
    png_uint_32 width, height, rowbytes;
    int bit_depth, color_type, interlace;
    unsigned int row;
    const Sint64 origin = SDL_RWseek(source, 0, RW_SEEK_CUR);

    png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    info = png ? png_create_info_struct(png) : NULL;
    if (!png || !info) {
        vita_img_set_error("libpng initialization failed");
        if (png) png_destroy_read_struct(&png, &info, NULL);
        return NULL;
    }
    if (setjmp(png_jmpbuf(png))) {
        vita_img_set_error(reader.failed ? "incomplete image stream read" : "PNG decode failed");
        free(rows); free(scratch);
        vita_free_bands(vita_bands_pending);
        vita_bands_pending = NULL;
        if (surface) SDL_FreeSurface(surface);
        png_destroy_read_struct(&png, &info, NULL);
        return NULL;
    }
    png_set_read_fn(png, &reader, vita_png_read);
    png_read_info(png, info);
    png_get_IHDR(png, info, &width, &height, &bit_depth, &color_type, &interlace, NULL, NULL);
    if (bit_depth == 16) png_set_strip_16(png);
    if (color_type == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (color_type == PNG_COLOR_TYPE_RGB || color_type == PNG_COLOR_TYPE_GRAY ||
        color_type == PNG_COLOR_TYPE_PALETTE)
        png_set_filler(png, 0xff, PNG_FILLER_AFTER);
    if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA)
        png_set_gray_to_rgb(png);
    png_read_update_info(png, info);
    rowbytes = png_get_rowbytes(png, info);
    if (requested && (requested->logicalWidth != (int)width || requested->logicalHeight != (int)height ||
                      interlace != PNG_INTERLACE_NONE)) {
        vita_img_set_error("PNG layout changed during sparse retry");
        png_destroy_read_struct(&png, &info, NULL);
        return NULL;
    }
    if (rowbytes != (size_t)width * 4u) {
        vita_img_set_error("invalid PNG dimensions");
        png_destroy_read_struct(&png, &info, NULL);
        return NULL;
    }
    if (banded) {
        SDL_Surface *result;
        if (interlace != PNG_INTERLACE_NONE) {
            vita_img_set_error("out of memory allocating PNG pixels");
            png_destroy_read_struct(&png, &info, NULL);
            return NULL;
        }
        scratch = (png_bytep)malloc((size_t)rowbytes * (VITA_BAND_ROWS + 2));
        if (!scratch) {
            vita_img_set_error("out of memory allocating PNG bands");
            png_destroy_read_struct(&png, &info, NULL);
            return NULL;
        }
        result = vita_png_decode_bands(png, width, height, scratch);
        free(scratch); scratch = NULL;
        if (result)
            png_read_end(png, NULL);
        else
            vita_img_set_error("out of memory allocating PNG bands");
        png_destroy_read_struct(&png, &info, NULL);
        return result;
    }
    surface = vita_make_surface(requested ? requested->width : (int)width,
                                requested ? requested->height : (int)height,
                                allow_sparse || requested);
    if (!surface && !requested && allow_sparse && width <= 4096 && height <= 4096 &&
        (size_t)width * height >= 1024u * 1024u && interlace == PNG_INTERLACE_NONE && origin >= 0) {
        SDL_VitaImageCrop crop;
        int found = 0;
        scratch = (png_bytep)malloc(rowbytes);
        if (scratch) {
            found = vita_png_scan_crop(png, width, height, scratch, &crop);
            if (found) png_read_end(png, NULL);
        }
        free(scratch); scratch = NULL;
        png_destroy_read_struct(&png, &info, NULL);
        if (found && SDL_RWseek(source, origin, RW_SEEK_SET) == origin) {
            SDL_Surface *cropped = vita_png_decode(source, size, 0, &crop, 0);
            if (cropped)
                return cropped;
        }
        /* Neither fits in one piece: bands of small separate allocations. */
        if (SDL_RWseek(source, origin, RW_SEEK_SET) == origin) {
            SDL_Surface *bandedSurface = vita_png_decode(source, size, 0, NULL, 1);
            if (bandedSurface)
                return bandedSurface;
        }
        vita_image_failure("PNG surface/pixels", width, height, size);
        vita_img_set_error("out of memory allocating PNG pixels");
        return NULL;
    }
    if (!surface) {
        vita_image_failure("PNG surface/pixels", width, height, size);
        vita_img_set_error("out of memory allocating PNG pixels");
        png_destroy_read_struct(&png, &info, NULL);
        return NULL;
    }
    if (requested) {
        SDL_VitaImageCrop *metadata = (SDL_VitaImageCrop *)malloc(sizeof(*metadata));
        if (!metadata) {
            vita_img_set_error("out of memory allocating PNG crop metadata");
            SDL_FreeSurface(surface); png_destroy_read_struct(&png, &info, NULL);
            return NULL;
        }
        *metadata = *requested;
        surface->userdata = metadata;
        surface->flags |= VITA_SURFACE_CROPPED_IMAGE;
        scratch = (png_bytep)malloc(rowbytes);
        if (!scratch) {
            vita_img_set_error("out of memory allocating PNG row");
            SDL_FreeSurface(surface); png_destroy_read_struct(&png, &info, NULL);
            return NULL;
        }
        for (row = 0; row < height; ++row) {
            png_read_row(png, scratch, NULL);
            if ((int)row >= requested->y && (int)row < requested->y + requested->height)
                memcpy((unsigned char *)surface->pixels + (row - requested->y) * surface->pitch,
                       scratch + requested->x * 4u, requested->width * 4u);
        }
    } else {
        rows = (png_bytep *)calloc(height, sizeof(*rows));
        if (!rows) {
            vita_image_failure("PNG row pointers", width, height, size);
            vita_img_set_error("out of memory allocating PNG rows");
            SDL_FreeSurface(surface); png_destroy_read_struct(&png, &info, NULL);
            return NULL;
        }
        for (row = 0; row < height; ++row)
            rows[row] = (png_bytep)((unsigned char *)surface->pixels + row * surface->pitch);
        png_read_image(png, rows);
    }
    png_read_end(png, NULL);
    free(rows); free(scratch);
    png_destroy_read_struct(&png, &info, NULL);
    return surface;
}

/* SDL_image — PNGs decode through libpng; JPEGs and BMPs through stb_image.
 * The old stub PNG-decoded everything, so any game asset stored as JPEG
 * (e.g. To the Moon's panoramas) failed with "not a PNG". Dispatch on
 * magic bytes; the `type` hint is ignored because archive lookups often
 * carry no reliable extension, and games ship misnamed files: Person of
 * Courage (issue 27) keeps 24-bit BMPs named Actor1.png in its archive,
 * which Windows RGSS loads by content. */
static int vita_is_jpeg(const unsigned char *data, size_t size) {
    return size >= 3 && data[0] == 0xff && data[1] == 0xd8 && data[2] == 0xff;
}

static int vita_is_bmp(const unsigned char *data, size_t size) {
    return size >= 18 && data[0] == 'B' && data[1] == 'M';
}

static SDL_Surface *vita_stb_decode(const unsigned char *data, size_t size, const char *format) {
    SDL_Surface *surface = NULL;
    unsigned char *pixels = NULL;
    int width = 0, height = 0, channels = 0;
    int y;

    pixels = stbi_load_from_memory(data, (int)size, &width, &height, &channels, 4);
    if (!pixels || width <= 0 || height <= 0) {
        vita_img_set_error(!strcmp(format, "BMP") ? "BMP decode failed" : "JPEG decode failed");
        if (pixels) stbi_image_free(pixels);
        return NULL;
    }
    surface = vita_make_surface(width, height, 0);
    if (!surface) {
        vita_img_set_error(!strcmp(format, "BMP") ? "invalid BMP dimensions" : "invalid JPEG dimensions");
        stbi_image_free(pixels);
        return NULL;
    }
    /* stb delivers R,G,B,A bytes. ABGR8888 on little-endian ARM is the same
     * byte order in memory (and what the PNG path writes), so copy as is. */
    for (y = 0; y < height; ++y)
        memcpy((unsigned char *)surface->pixels + y * surface->pitch,
               pixels + (size_t)y * (size_t)width * 4u, (size_t)width * 4u);
    stbi_image_free(pixels);
    return surface;
}


int IMG_Init(int flags) { return flags & (IMG_INIT_PNG | IMG_INIT_JPG); }
void IMG_Quit(void) {}
SDL_Surface *IMG_Load(const char *file) {
    SDL_RWops *src = SDL_RWFromFile(file, "rb");
    return src ? IMG_LoadTyped_RW(src, 1, "PNG") : NULL;
}
SDL_Surface *IMG_Load_RW(SDL_RWops *src, int freesrc) { return IMG_LoadTyped_RW(src, freesrc, "PNG"); }
SDL_Surface *IMG_LoadTyped_RW(SDL_RWops *src, int freesrc, const char *type) {
    unsigned char *data;
    unsigned char signature[8];
    Sint64 length;
    size_t size;
    SDL_Surface *surface;
    (void)type;
    if (!src) {
        vita_img_set_error("image stream is null");
        return NULL;
    }
    length = SDL_RWsize(src);
    if (length > 0 && (uint64_t)length <= SIZE_MAX) {
        if (SDL_RWseek(src, 0, RW_SEEK_SET) < 0) {
            vita_img_set_error("unable to seek image stream");
            if (freesrc) SDL_RWclose(src);
            return NULL;
        }
        if (SDL_RWread(src, signature, 1, sizeof(signature)) == sizeof(signature) &&
            png_sig_cmp(signature, 0, sizeof(signature)) == 0) {
            if (SDL_RWseek(src, 0, RW_SEEK_SET) < 0) {
                vita_img_set_error("unable to seek image stream");
                if (freesrc) SDL_RWclose(src);
                return NULL;
            }
            /* Read PNG chunks directly from the archive/file. Pocket Mirror's
             * corridor PNG is 16 MB on disk: retaining a full compressed copy
             * alongside the output pixels needlessly consumes scarce C heap. */
            surface = vita_png_decode(src, (size_t)length, type && !strcmp(type, "VITA_BITMAP"), NULL, 0);
            if (freesrc) SDL_RWclose(src);
            return surface;
        }
    }
    data = vita_read_rw(src, &size, freesrc);
    if (!data) {
        return NULL;
    }
    if (vita_is_jpeg(data, size))
        surface = vita_stb_decode(data, size, "JPEG");
    else if (vita_is_bmp(data, size))
        surface = vita_stb_decode(data, size, "BMP");
    else {
        vita_img_set_error("not a PNG, JPEG or BMP");
        surface = NULL;
    }
    free(data);
    return surface;
}
int IMG_isGIF(SDL_RWops *s) {
    unsigned char signature[6];
    if (!s) return 0;
    const Sint64 position = SDL_RWseek(s, 0, RW_SEEK_CUR);
    if (position < 0) return 0;
    const size_t count = SDL_RWread(s, signature, 1, sizeof(signature));
    if (SDL_RWseek(s, position, RW_SEEK_SET) < 0) return 0;
    return count == sizeof(signature) &&
        (!memcmp(signature, "GIF87a", sizeof(signature)) || !memcmp(signature, "GIF89a", sizeof(signature)));
}
int IMG_SaveJPG(SDL_Surface *s, const char *f, int q) { (void)s;(void)f;(void)q; return -1; }
int IMG_SavePNG(SDL_Surface *s, const char *f) { (void)s;(void)f; return -1; }
const char *IMG_GetError(void) { return vita_img_error; }

/* SDL_mouse stubs (signatures match SDL_mouse.h) */
SDL_Cursor *SDL_CreateCursor(const Uint8 *d, const Uint8 *m, int w, int h, int hx, int hy) { (void)d;(void)m;(void)w;(void)h;(void)hx;(void)hy; return (SDL_Cursor*)1; }
void SDL_FreeCursor(SDL_Cursor *c) { (void)c; }
void SDL_SetCursor(SDL_Cursor *c) { (void)c; }
SDL_Cursor *SDL_GetCursor(void) { return (SDL_Cursor*)0; }
int SDL_ShowCursor(int t) { (void)t; return 0; }
void SDL_WarpMouseInWindow(SDL_Window *w, int x, int y) { (void)w;(void)x;(void)y; }
int SDL_GetMouseState(int *x, int *y) { if(x)*x=0; if(y)*y=0; return 0; }
int SDL_GetRelativeMouseState(int *x, int *y) { if(x)*x=0; if(y)*y=0; return 0; }
void SDL_SetRelativeMouseMode(SDL_bool e) { (void)e; }

/* Preserve the preference path expected by RGSS save-path handling.
 * Changing this return value requires game-loading and save compatibility tests. */
char *SDL_GetBasePath(void) { return strdup("app0:/"); }
char *SDL_GetPrefPath(const char *o, const char *a) { (void)o; (void)a; return strdup("ux0:/data/"); }

/* SDL_loadso stubs */
void *SDL_LoadObject(const char *sofile) { (void)sofile; return (void*)1; }
void *SDL_LoadFunction(void *handle, const char *name) { (void)handle;(void)name; return (void*)1; }
void SDL_UnloadObject(void *handle) { (void)handle; }

/* SDL_clipboard stubs */
int SDL_SetClipboardText(const char *text) { (void)text; return 0; }
const char *SDL_GetClipboardText(void) { return ""; }
int SDL_HasClipboardText(void) { return 0; }

/* ifaddrs stubs */
int getifaddrs(struct ifaddrs **ifap) { (void)ifap; errno=ENOTSUP; return -1; }
void freeifaddrs(struct ifaddrs *ifa) { (void)ifa; }

/* SDL_atomic stubs */
int SDL_AtomicTryLock(void *l) { (void)l; return 1; }
void SDL_AtomicLock(void *l) { (void)l; }
void SDL_AtomicUnlock(void *l) { (void)l; }

/* SDL_surface — small software-surface implementation used by mkxp-z's
 * font/image conversion path.  VitaGL owns the final GPU surfaces; these
 * objects only need correct pixels, formats, and alpha-aware blits. */
static unsigned int vita_mask_shift(Uint32 mask) {
    unsigned int shift = 0;
    if (!mask) return 0;
    while ((mask & 1u) == 0) {
        mask >>= 1;
        ++shift;
    }
    return shift;
}

static unsigned int vita_mask_bits(Uint32 mask) {
    unsigned int bits = 0;
    while (mask) {
        bits += mask & 1u;
        mask >>= 1;
    }
    return bits;
}

static Uint32 vita_pack_channel(Uint8 value, Uint32 mask) {
    unsigned int bits;
    unsigned int max_value;
    unsigned int scaled;
    if (!mask) return 0;
    bits = vita_mask_bits(mask);
    max_value = bits >= 8 ? 255u : ((1u << bits) - 1u);
    scaled = ((unsigned int)value * max_value + 127u) / 255u;
    return (scaled << vita_mask_shift(mask)) & mask;
}

static Uint8 vita_unpack_channel(Uint32 pixel, Uint32 mask, Uint8 fallback) {
    unsigned int bits;
    unsigned int value;
    unsigned int max_value;
    if (!mask) return fallback;
    bits = vita_mask_bits(mask);
    max_value = bits >= 8 ? 255u : ((1u << bits) - 1u);
    value = (pixel & mask) >> vita_mask_shift(mask);
    return (Uint8)((value * 255u + max_value / 2u) / max_value);
}

static SDL_PixelFormat *vita_alloc_format_masks(Uint32 format,
                                                  int bpp,
                                                  Uint32 rmask,
                                                  Uint32 gmask,
                                                  Uint32 bmask,
                                                  Uint32 amask) {
    SDL_PixelFormat *result = (SDL_PixelFormat *)calloc(1, sizeof(*result));
    if (!result) return NULL;
    if (format == SDL_PIXELFORMAT_UNKNOWN) {
        const Uint32 known[] = {SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_ABGR8888,
            SDL_PIXELFORMAT_RGBA8888, SDL_PIXELFORMAT_BGRA8888,
            SDL_PIXELFORMAT_RGB888, SDL_PIXELFORMAT_BGR888,
            SDL_PIXELFORMAT_RGB565, SDL_PIXELFORMAT_BGR565};
        unsigned int i;
        for (i = 0; i < sizeof(known)/sizeof(known[0]); ++i) {
            int depth;
            Uint32 r, g, b, a;
            if (SDL_PixelFormatEnumToMasks(known[i], &depth, &r, &g, &b, &a) == 0 &&
                depth == bpp && r == rmask && g == gmask && b == bmask && a == amask) {
                format = known[i];
                break;
            }
        }
    }
    result->format = format;
    result->BitsPerPixel = (Uint8)bpp;
    result->BytesPerPixel = (Uint8)((bpp + 7) / 8);
    result->Rmask = rmask;
    result->Gmask = gmask;
    result->Bmask = bmask;
    result->Amask = amask;
    result->Rshift = (Uint8)vita_mask_shift(rmask);
    result->Gshift = (Uint8)vita_mask_shift(gmask);
    result->Bshift = (Uint8)vita_mask_shift(bmask);
    result->Ashift = (Uint8)vita_mask_shift(amask);
    result->Rloss = (Uint8)(8 - (vita_mask_bits(rmask) > 8 ? 8 : vita_mask_bits(rmask)));
    result->Gloss = (Uint8)(8 - (vita_mask_bits(gmask) > 8 ? 8 : vita_mask_bits(gmask)));
    result->Bloss = (Uint8)(8 - (vita_mask_bits(bmask) > 8 ? 8 : vita_mask_bits(bmask)));
    result->Aloss = (Uint8)(8 - (vita_mask_bits(amask) > 8 ? 8 : vita_mask_bits(amask)));
    result->refcount = 1;
    return result;
}

int SDL_PixelFormatEnumToMasks(Uint32 fmt, int *bpp, Uint32 *r, Uint32 *g,
                               Uint32 *b, Uint32 *a) {
    int depth = 0;
    Uint32 rmask = 0, gmask = 0, bmask = 0, amask = 0;
    switch (fmt) {
    case SDL_PIXELFORMAT_RGB565:
        depth = 16; rmask = 0xf800; gmask = 0x07e0; bmask = 0x001f; break;
    case SDL_PIXELFORMAT_BGR565:
        depth = 16; rmask = 0x001f; gmask = 0x07e0; bmask = 0xf800; break;
    case SDL_PIXELFORMAT_ARGB8888:
        depth = 32; rmask = 0x00ff0000; gmask = 0x0000ff00; bmask = 0x000000ff; amask = 0xff000000; break;
    case SDL_PIXELFORMAT_RGBA8888:
        depth = 32; rmask = 0xff000000; gmask = 0x00ff0000; bmask = 0x0000ff00; amask = 0x000000ff; break;
    case SDL_PIXELFORMAT_ABGR8888:
        depth = 32; rmask = 0x000000ff; gmask = 0x0000ff00; bmask = 0x00ff0000; amask = 0xff000000; break;
    case SDL_PIXELFORMAT_BGRA8888:
        depth = 32; rmask = 0x00ff0000; gmask = 0x0000ff00; bmask = 0xff000000; amask = 0x000000ff; break;
    case SDL_PIXELFORMAT_RGB888:
        depth = 32; rmask = 0x00ff0000; gmask = 0x0000ff00; bmask = 0x000000ff; break;
    case SDL_PIXELFORMAT_BGR888:
        depth = 32; rmask = 0x000000ff; gmask = 0x0000ff00; bmask = 0x00ff0000; break;
    case SDL_PIXELFORMAT_XRGB8888:
        depth = 32; rmask = 0x00ff0000; gmask = 0x0000ff00; bmask = 0x000000ff; break;
    case SDL_PIXELFORMAT_XBGR8888:
        depth = 32; rmask = 0x000000ff; gmask = 0x0000ff00; bmask = 0x00ff0000; break;
    default:
        return -1;
    }
    if (bpp) *bpp = depth;
    if (r) *r = rmask;
    if (g) *g = gmask;
    if (b) *b = bmask;
    if (a) *a = amask;
    return 0;
}

SDL_PixelFormat *SDL_AllocFormat(Uint32 fmt) {
    int bpp;
    Uint32 r, g, b, a;
    if (SDL_PixelFormatEnumToMasks(fmt, &bpp, &r, &g, &b, &a) != 0) {
        SDL_SetError("unsupported pixel format: %u", (unsigned int)fmt);
        return NULL;
    }
    return vita_alloc_format_masks(fmt, bpp, r, g, b, a);
}

void SDL_FreeFormat(SDL_PixelFormat *format) {
    if (!format) return;
    if (format->palette) {
        free(format->palette->colors);
        free(format->palette);
    }
    free(format);
}

SDL_Surface *SDL_CreateRGBSurface(Uint32 flags, int width, int height, int depth,
                                  Uint32 rmask, Uint32 gmask, Uint32 bmask,
                                  Uint32 amask) {
    SDL_Surface *surface;
    int bytes;
    if (width <= 0 || height <= 0 || depth <= 0 || depth > 32) {
        SDL_SetError("invalid surface dimensions or depth: %dx%d/%d", width, height, depth);
        return NULL;
    }
    bytes = (depth + 7) / 8;
    if (bytes != 2 && bytes != 4) {
        SDL_SetError("unsupported surface depth: %d", depth);
        return NULL;
    }
    surface = (SDL_Surface *)calloc(1, sizeof(*surface));
    if (!surface) {
        SDL_SetError("surface allocation failed");
        return NULL;
    }
    surface->format = vita_alloc_format_masks(SDL_PIXELFORMAT_UNKNOWN, depth,
                                               rmask, gmask, bmask, amask);
    if (!surface->format) {
        SDL_SetError("surface format allocation failed");
        free(surface);
        return NULL;
    }
    surface->w = width;
    surface->h = height;
    surface->pitch = width * bytes;
    int from_pool;
    surface->pixels = vita_alloc_pixels((size_t)height, (size_t)surface->pitch, &from_pool, 0);
    if (!surface->pixels) {
        SDL_SetError("surface pixel allocation failed: %dx%d", width, height);
        SDL_FreeSurface(surface);
        return NULL;
    }
    surface->clip_rect.x = 0;
    surface->clip_rect.y = 0;
    surface->clip_rect.w = width;
    surface->clip_rect.h = height;
    surface->flags = (flags & ~VITA_SURFACE_POOL_PIXELS) | (from_pool ? VITA_SURFACE_POOL_PIXELS : 0);
    return surface;
}

void SDL_FreeSurface(SDL_Surface *surface) {
    if (!surface) return;
    if (surface->flags & VITA_SURFACE_CROPPED_IMAGE)
        free(surface->userdata);
    else if (surface->flags & VITA_SURFACE_BANDED_IMAGE)
        vita_free_bands((SDL_VitaImageBands *)surface->userdata);
    if (surface->flags & VITA_SURFACE_POOL_PIXELS)
        vita_big_free(surface->pixels);
    else if (!(surface->flags & SDL_PREALLOC))
        free(surface->pixels);
    SDL_FreeFormat(surface->format);
    free(surface);
}

static Uint32 vita_read_pixel(const SDL_Surface *surface, int x, int y) {
    const Uint8 *row = (const Uint8 *)surface->pixels + y * surface->pitch;
    if (surface->format->BytesPerPixel == 2) {
        Uint16 value;
        memcpy(&value, row + x * 2, sizeof(value));
        return value;
    }
    {
        Uint32 value = 0;
        memcpy(&value, row + x * surface->format->BytesPerPixel,
               surface->format->BytesPerPixel);
        return value;
    }
}

static void vita_write_pixel(SDL_Surface *surface, int x, int y, Uint32 value) {
    Uint8 *row = (Uint8 *)surface->pixels + y * surface->pitch;
    if (surface->format->BytesPerPixel == 2) {
        Uint16 packed = (Uint16)value;
        memcpy(row + x * 2, &packed, sizeof(packed));
        return;
    }
    memcpy(row + x * surface->format->BytesPerPixel, &value,
           surface->format->BytesPerPixel);
}

static void vita_unpack_rgba(const SDL_Surface *surface, Uint32 pixel,
                             Uint8 *r, Uint8 *g, Uint8 *b, Uint8 *a) {
    *r = vita_unpack_channel(pixel, surface->format->Rmask, 0);
    *g = vita_unpack_channel(pixel, surface->format->Gmask, 0);
    *b = vita_unpack_channel(pixel, surface->format->Bmask, 0);
    *a = vita_unpack_channel(pixel, surface->format->Amask, 255);
}

static Uint32 vita_pack_rgba(const SDL_PixelFormat *format,
                             Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    return vita_pack_channel(r, format->Rmask) |
           vita_pack_channel(g, format->Gmask) |
           vita_pack_channel(b, format->Bmask) |
           vita_pack_channel(a, format->Amask);
}

static void vita_normalize_rect(const SDL_Surface *surface, const SDL_Rect *input,
                                SDL_Rect *output) {
    if (input) *output = *input;
    else {
        output->x = 0; output->y = 0; output->w = surface->w; output->h = surface->h;
    }
    if (output->x < 0) { output->w += output->x; output->x = 0; }
    if (output->y < 0) { output->h += output->y; output->y = 0; }
    if (output->x + output->w > surface->w) output->w = surface->w - output->x;
    if (output->y + output->h > surface->h) output->h = surface->h - output->y;
    if (output->w < 0) output->w = 0;
    if (output->h < 0) output->h = 0;
}

static int vita_blit_internal(SDL_Surface *src, const SDL_Rect *srcrect,
                              SDL_Surface *dst, SDL_Rect *dstrect, int scaled) {
    SDL_Rect source, target, clip;
    int x, y;
    if (!src || !dst || !src->format || !dst->format || !src->pixels || !dst->pixels)
        return -1;
    vita_normalize_rect(src, srcrect, &source);
    if (dstrect) {
        target = *dstrect;
        if (!scaled) { target.w = source.w; target.h = source.h; }
    } else {
        target.x = 0; target.y = 0; target.w = source.w; target.h = source.h;
    }
    if (target.w <= 0 || target.h <= 0) return 0;
    clip = dst->clip_rect;
    if (clip.x < 0) clip.x = 0;
    if (clip.y < 0) clip.y = 0;
    if (clip.x + clip.w > dst->w) clip.w = dst->w - clip.x;
    if (clip.y + clip.h > dst->h) clip.h = dst->h - clip.y;
    for (y = 0; y < target.h; ++y) {
        int dy = target.y + y;
        int sy = source.y + (scaled ? (y * source.h) / target.h : y);
        if (dy < clip.y || dy >= clip.y + clip.h || sy < 0 || sy >= src->h) continue;
        for (x = 0; x < target.w; ++x) {
            int dx = target.x + x;
            int sx = source.x + (scaled ? (x * source.w) / target.w : x);
            Uint8 sr, sg, sb, sa, dr, dg, db, da;
            Uint32 source_pixel, dest_pixel;
            if (dx < clip.x || dx >= clip.x + clip.w || sx < 0 || sx >= src->w) continue;
            source_pixel = vita_read_pixel(src, sx, sy);
            dest_pixel = vita_read_pixel(dst, dx, dy);
            vita_unpack_rgba(src, source_pixel, &sr, &sg, &sb, &sa);
            if (!src->format->Amask || sa == 255) {
                vita_write_pixel(dst, dx, dy, vita_pack_rgba(dst->format, sr, sg, sb, sa));
                continue;
            }
            if (sa == 0) continue;
            vita_unpack_rgba(dst, dest_pixel, &dr, &dg, &db, &da);
            {
                unsigned int inverse = 255u - sa;
                unsigned int out_a = sa + ((unsigned int)da * inverse + 127u) / 255u;
                unsigned int out_r = ((unsigned int)sr * sa + (unsigned int)dr * da * inverse / 255u);
                unsigned int out_g = ((unsigned int)sg * sa + (unsigned int)dg * da * inverse / 255u);
                unsigned int out_b = ((unsigned int)sb * sa + (unsigned int)db * da * inverse / 255u);
                if (out_a) {
                    out_r = (out_r + out_a / 2u) / out_a;
                    out_g = (out_g + out_a / 2u) / out_a;
                    out_b = (out_b + out_a / 2u) / out_a;
                }
                vita_write_pixel(dst, dx, dy,
                                 vita_pack_rgba(dst->format, (Uint8)out_r,
                                                 (Uint8)out_g, (Uint8)out_b,
                                                 (Uint8)out_a));
            }
        }
    }
    if (dstrect) {
        dstrect->w = target.w;
        dstrect->h = target.h;
    }
    return 0;
}

int SDL_UpperBlit(SDL_Surface *src, const SDL_Rect *srcrect,
                  SDL_Surface *dst, SDL_Rect *dstrect) {
    return vita_blit_internal(src, srcrect, dst, dstrect, 0);
}
int SDL_BlitSurface(SDL_Surface *src, const SDL_Rect *srcrect,
                    SDL_Surface *dst, SDL_Rect *dstrect) {
    return SDL_UpperBlit(src, srcrect, dst, dstrect);
}
void SDL_LockSurface(SDL_Surface *surface) { if (surface) surface->locked++; }
void SDL_UnlockSurface(SDL_Surface *surface) { if (surface && surface->locked) surface->locked--; }
int SDL_MUSTLOCK(SDL_Surface *surface) { (void)surface; return 0; }

int SDL_FillRect(SDL_Surface *dst, const SDL_Rect *rect, Uint32 color) {
    SDL_Rect area;
    int x, y;
    if (!dst || !dst->pixels) return -1;
    vita_normalize_rect(dst, rect, &area);
    for (y = area.y; y < area.y + area.h; ++y)
        for (x = area.x; x < area.x + area.w; ++x)
            vita_write_pixel(dst, x, y, color);
    return 0;
}
int SDL_FillRects(SDL_Surface *dst, const SDL_Rect *rects, int count, Uint32 color) {
    int i;
    if (!rects || count < 0) return -1;
    for (i = 0; i < count; ++i) if (SDL_FillRect(dst, &rects[i], color) != 0) return -1;
    return 0;
}
Uint32 SDL_MapRGB(const SDL_PixelFormat *format, Uint8 r, Uint8 g, Uint8 b) {
    return format ? vita_pack_rgba(format, r, g, b, 255) : 0;
}
void SDL_GetRGB(Uint32 pixel, const SDL_PixelFormat *format,
                Uint8 *r, Uint8 *g, Uint8 *b) {
    if (!format) return;
    if (r) *r = vita_unpack_channel(pixel, format->Rmask, 0);
    if (g) *g = vita_unpack_channel(pixel, format->Gmask, 0);
    if (b) *b = vita_unpack_channel(pixel, format->Bmask, 0);
}
int SDL_SetSurfaceAlphaMod(SDL_Surface *surface, Uint8 alpha) { (void)surface; (void)alpha; return 0; }
int SDL_GetSurfaceAlphaMod(SDL_Surface *surface, Uint8 *alpha) { (void)surface; if (alpha) *alpha = 255; return 0; }
int SDL_SetSurfaceBlendMode(SDL_Surface *surface, int blend_mode) { (void)surface; (void)blend_mode; return 0; }
int SDL_GetSurfaceBlendMode(SDL_Surface *surface, int *blend_mode) { (void)surface; if (blend_mode) *blend_mode = SDL_BLENDMODE_NONE; return 0; }
int SDL_BlitScaled(SDL_Surface *src, const SDL_Rect *srcrect,
                   SDL_Surface *dst, SDL_Rect *dstrect) {
    return vita_blit_internal(src, srcrect, dst, dstrect, 1);
}
int SDL_SoftStretchLinear(SDL_Surface *src, const SDL_Rect *srcrect,
                          SDL_Surface *dst, SDL_Rect *dstrect) {
    return SDL_BlitScaled(src, srcrect, dst, dstrect);
}
int SDL_LowerBlit(SDL_Surface *src, SDL_Rect *srcrect,
                  SDL_Surface *dst, SDL_Rect *dstrect) {
    return SDL_UpperBlit(src, srcrect, dst, dstrect);
}
int SDL_LowerBlitScaled(SDL_Surface *src, SDL_Rect *srcrect,
                        SDL_Surface *dst, SDL_Rect *dstrect) {
    return SDL_BlitScaled(src, srcrect, dst, dstrect);
}
int SDL_SaveBMP(SDL_Surface *surface, const char *file) { (void)surface; (void)file; return -1; }
SDL_Surface *SDL_ConvertSurfaceFormat(SDL_Surface *surface, Uint32 fmt, Uint32 flags) {
    int bpp;
    Uint32 r, g, b, a;
    SDL_Surface *converted;
    (void)flags;
    if (!surface) {
        SDL_SetError("surface conversion source is null");
        return NULL;
    }
    if (SDL_PixelFormatEnumToMasks(fmt, &bpp, &r, &g, &b, &a) != 0) {
        SDL_SetError("surface conversion format unsupported: %u", (unsigned int)fmt);
        return NULL;
    }
    converted = SDL_CreateRGBSurface(0, surface->w, surface->h, bpp, r, g, b, a);
    if (!converted) return NULL;
    /* Conversion preserves straight RGBA, including RGB under zero alpha.
     * It is not a blended blit onto an empty destination. */
    converted->format->format = fmt;
    for (int y = 0; y < surface->h; ++y) {
        if (surface->format->BitsPerPixel == bpp &&
            surface->format->Rmask == r && surface->format->Gmask == g &&
            surface->format->Bmask == b && surface->format->Amask == a) {
            memcpy((Uint8 *)converted->pixels + y * converted->pitch,
                   (const Uint8 *)surface->pixels + y * surface->pitch,
                   (size_t)surface->w * converted->format->BytesPerPixel);
        } else {
            for (int x = 0; x < surface->w; ++x) {
                Uint8 red, green, blue, alpha;
                vita_unpack_rgba(surface, vita_read_pixel(surface, x, y),
                                 &red, &green, &blue, &alpha);
                vita_write_pixel(converted, x, y,
                    vita_pack_rgba(converted->format, red, green, blue, alpha));
            }
        }
    }
    return converted;
}
int SDL_ShowSimpleMessageBox(unsigned int f, const char *t, const char *m, void *w) { (void)f;(void)t;(void)m;(void)w; return 0; }

/* Vita display model: exactly one display, 960x544, 60 Hz.
 * All display-mode queries agree on these values; format uses this
 * shim's own SDL_PIXELFORMAT_XRGB8888 define for internal consistency. */
#define VITA_SHIM_DISPLAY_W 960
#define VITA_SHIM_DISPLAY_H 544
#define VITA_SHIM_DISPLAY_HZ 60
static void vita_shim_fill_display_mode(SDL_DisplayMode *m) {
    if (!m) return;
    m->format = SDL_PIXELFORMAT_XRGB8888;
    m->w = VITA_SHIM_DISPLAY_W;
    m->h = VITA_SHIM_DISPLAY_H;
    m->refresh_rate = VITA_SHIM_DISPLAY_HZ;
    m->driverdata = (void*)0;
}
void SDL_SetWindowPosition(SDL_Window *w, int x, int y) { (void)w;(void)x;(void)y; }
int SDL_GetWindowDisplayIndex(SDL_Window *w) { (void)w; return 0; }
int SDL_GetNumVideoDisplays(void) { return 1; }
int SDL_GetDisplayBounds(int i, SDL_Rect *r) {
    if (i != 0 || !r) return -1;
    r->x = 0; r->y = 0; r->w = VITA_SHIM_DISPLAY_W; r->h = VITA_SHIM_DISPLAY_H;
    return 0;
}
int SDL_GetDisplayMode(int i, int mi, SDL_DisplayMode *m) {
    if (i != 0 || mi != 0 || !m) return -1;
    vita_shim_fill_display_mode(m);
    return 0;
}
int SDL_GetDesktopDisplayMode(int i, SDL_DisplayMode *m) {
    if (i != 0 || !m) return -1;
    vita_shim_fill_display_mode(m);
    return 0;
}
int SDL_GetCurrentDisplayMode(int i, SDL_DisplayMode *m) {
    if (i != 0 || !m) return -1;
    vita_shim_fill_display_mode(m);
    return 0;
}
int SDL_GetWindowDisplayMode(SDL_Window *w, SDL_DisplayMode *m) {
    (void)w;
    if (!m) return -1;
    vita_shim_fill_display_mode(m);
    return 0;
}
void SDL_GL_GetDrawableSize(SDL_Window *w, int *x, int *y) { (void)w; if(x)*x=960; if(y)*y=544; }
/* SDL_events stubs */
void SDL_StartTextInput(void) {}
void SDL_StopTextInput(void) {}
void SDL_SetTextInputRect(const struct SDL_Rect *r) { (void)r; }
int SDL_IsTextInputActive(void) { return 0; }

/* SDL_rect stubs */
SDL_bool SDL_PointInRect(const SDL_Point *p, const SDL_Rect *r) { (void)p;(void)r; return SDL_TRUE; }

/* SDL_joystick stubs */
#define SDL_JOYSTICK_POWER_UNKNOWN (-1)
int SDL_JoystickCurrentPowerLevel(SDL_Joystick *joy) { (void)joy; return SDL_JOYSTICK_POWER_UNKNOWN; }

/* SDL_gamecontroller stubs */
int SDL_GameControllerAddMappingsFromRW(void *rw, int f) { (void)rw;(void)f; return 0; }
int SDL_GameControllerAddMapping(const char *m) { (void)m; return 0; }

/* SDL_timer stubs */
int SDL_RemoveTimer(int id) { (void)id; return 1; }
int SDL_AddTimer(unsigned int interval, void *cb, void *p) { (void)interval;(void)cb;(void)p; return 1; }

/* SDL_log stubs */
void SDL_Log(const char *fmt, ...) { (void)fmt; }
void SDL_LogError(int cat, const char *fmt, ...) { (void)cat;(void)fmt; }

/* TTF functions needed later */
void (*TTF_OpenFont_ptr)(void) = NULL;
