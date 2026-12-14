#include "frame_profile.h"
/*
 * vita_stubs.cpp - Stub implementations for missing Vita SDK symbols
 *
 * The VitaSDK ports of SDL2, pixman, SDL_sound, OpenAL, etc.
 * are incomplete or missing certain symbols. This file provides
 * the minimum implementations needed to link mkxp-z for Vita.
 *
 * TWO KINDS OF STUBS:
 * 1. Functions MISSING from libraries (SDL_Atomic*, SDL_MapRGBA, Sound_*, etc.)
 * 2. Functions PRESENT in libraries but with wrong C++ linkage — we
 *    provide extern "C" wrappers to bridge the gap.
 */

/* strnlen — POSIX 2008, needs _GNU_SOURCE on Vita */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>
#include <list>
#include <new>
#include <pwd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>
#include <errno.h>
#include <SDL2/SDL_ttf.h>
#include <SDL2/SDL_error.h>
#include <SDL2/SDL_timer.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_STROKER_H
#include FT_TRUETYPE_TABLES_H
#include FT_TRUETYPE_TAGS_H
#include FT_ADVANCES_H
#include FT_BITMAP_H
#include FT_SIZES_H
#include "vita_diagnostic.h"
#include <malloc.h>
#include <psp2/kernel/sysmem.h>
#include "vita_startup_timer.h"
#include "asset_prefetch.h"

/*
 * _newlib_heap_size_user sets the newlib heap: Ruby, game data and every
 * small allocation. Pixel buffers of 128 KiB and more (decoded images, large
 * CPU-composed bitmaps) are kernel memory blocks of their own, taken from the
 * main memory vitaGL is told to leave free (the SDL shim's vita_big_alloc and
 * the threshold in main.cpp), so the heap no longer has to hold them.
 * 112 MiB: Hylics, the largest measured, uses about 80.
 */
unsigned int _newlib_heap_size_user = 112u * 1024u * 1024u;

/* =================================================================
 * Startup timer. Every build keeps the clock (Graphics.startup_elapsed_ms);
 * only diagnostic builds write the marks to ux0:/data/hardrpg and the
 * console, so a release build leaves no log behind.
 * ================================================================= */
namespace {
#ifdef MKXPZ_VITA_DIAGNOSTICS
constexpr const char *kStartupTimingPath =
    "ux0:/data/hardrpg/startup-timing.log";
#endif
uint64_t vita_startup_zero_us = 0;
FILE *vita_startup_file = NULL;
volatile int vita_startup_lock = 0;

void vita_startup_lock_file()
{
    while (__sync_lock_test_and_set(&vita_startup_lock, 1))
        ;
}

void vita_startup_unlock_file()
{
    __sync_lock_release(&vita_startup_lock);
}
}

extern "C" void vitaStartupTimerInit(void)
{
    vita_startup_zero_us = sceKernelGetSystemTimeWide();
#ifdef MKXPZ_VITA_DIAGNOSTICS
    mkdir("ux0:/data", 0777);
    mkdir("ux0:/data/hardrpg", 0777);
    vita_startup_file = std::fopen(kStartupTimingPath, "w");
    if (vita_startup_file)
        std::setvbuf(vita_startup_file, NULL, _IOFBF, 8192);
#endif
    vitaStartupTimerMark("process_entry");
}

extern "C" uint64_t vitaStartupTimerElapsedUs(void)
{
    const uint64_t now = sceKernelGetSystemTimeWide();
    return vita_startup_zero_us && now >= vita_startup_zero_us
        ? now - vita_startup_zero_us : 0;
}

#ifdef HARDRPG_LAUNCHER_BENCH
#include <psp2/kernel/processmgr.h>
/* Launcher bench builds keep the marks in memory (process time) for its report. */
namespace {
struct BenchMark { const char *phase; uint64_t us; };
BenchMark bench_marks[48];
volatile int bench_mark_count = 0;
}
extern "C" int vitaStartupTimerBenchMarks(const char **phases, uint64_t *us, int max)
{
    int n = std::min(int(bench_mark_count), max);
    for (int i = 0; i < n; ++i) {
        phases[i] = bench_marks[i].phase;
        us[i] = bench_marks[i].us;
    }
    return n;
}
#endif

extern "C" void vitaStartupTimerMark(const char *phase)
{
#ifdef HARDRPG_LAUNCHER_BENCH
    {
        int i = __sync_fetch_and_add(&bench_mark_count, 1);
        if (i < 48)
            bench_marks[i] = BenchMark{phase, uint64_t(sceKernelGetProcessTimeWide())};
    }
#endif
#ifndef MKXPZ_VITA_DIAGNOSTICS
    (void)phase;
#else
    const uint64_t elapsed_us = vitaStartupTimerElapsedUs();
    vita_startup_lock_file();
    if (vita_startup_file)
    {
        std::fprintf(vita_startup_file, "%llu.%03llu ms %s\n",
                     static_cast<unsigned long long>(elapsed_us / 1000),
                     static_cast<unsigned long long>(elapsed_us % 1000),
                     phase ? phase : "<null>");
        /* No flush per mark: a write to the memory card can take 150-350 ms
         * when the card is busy, and a boot makes about fifty marks. The file
         * is flushed at the milestones below and when it is closed. */
        if (phase && (!std::strcmp(phase, "script_execute_begin") ||
                      !std::strncmp(phase, "launcher_", 9) ||
                      !std::strcmp(phase, "first_game_present") ||
                      !std::strncmp(phase, "shutdown_re", 11)))
            std::fflush(vita_startup_file);
    }
    sceClibPrintf("[MKXPZ-STARTUP] %llu.%03llu ms %s\n",
                  static_cast<unsigned long long>(elapsed_us / 1000),
                  static_cast<unsigned long long>(elapsed_us % 1000),
                  phase ? phase : "<null>");
    vita_startup_unlock_file();
#endif
}

extern "C" void vitaStartupTimerKeep(void)
{
    vita_startup_lock_file();
    if (vita_startup_file)
    {
        std::fclose(vita_startup_file);
        vita_startup_file = NULL;
#ifdef MKXPZ_VITA_DIAGNOSTICS
        std::remove("ux0:/data/hardrpg/startup-timing.prev.log");
        std::rename(kStartupTimingPath, "ux0:/data/hardrpg/startup-timing.prev.log");
#endif
    }
    vita_startup_unlock_file();
}

extern "C" void vitaStartupTimerShutdown(void)
{
    vitaStartupTimerMark("process_shutdown");
    vita_startup_lock_file();
    if (vita_startup_file)
    {
        std::fclose(vita_startup_file);
        vita_startup_file = NULL;
    }
    vita_startup_unlock_file();
}

/* =================================================================
 * SDL2 atomic operations — declared in SDL_atomic.h but NOT
 * compiled into the Vita's libSDL2.a. Use GCC builtins for ARM.
 * ================================================================= */
typedef struct { int value; } SDL_atomic_t;

extern "C" {
int SDL_AtomicGet(SDL_atomic_t *a);
void SDL_AtomicSet(SDL_atomic_t *a, int v);
int SDL_AtomicAdd(SDL_atomic_t *a, int v);
}

int SDL_AtomicGet(SDL_atomic_t *a)
{
    return __sync_fetch_and_add(&a->value, 0);
}

void SDL_AtomicSet(SDL_atomic_t *a, int v)
{
    __sync_lock_test_and_set(&a->value, v);
}

int SDL_AtomicAdd(SDL_atomic_t *a, int v)
{
    return __sync_fetch_and_add(&a->value, v);
}

/* =================================================================
 * SDL_MapRGBA — missing from Vita's SDL2 pixel format handling
 * ================================================================= */
extern "C" {
unsigned int SDL_MapRGBA(const SDL_PixelFormat *format,
                         unsigned char r, unsigned char g,
                         unsigned char b, unsigned char a);
}

unsigned int SDL_MapRGBA(const SDL_PixelFormat *format,
                         unsigned char r, unsigned char g,
                         unsigned char b, unsigned char a)
{
    auto pack = [](unsigned char value, unsigned int mask) -> unsigned int {
        if (!mask)
            return 0;
        unsigned int shift = 0;
        unsigned int bits = 0;
        unsigned int maximum;
        while ((mask & 1u) == 0) {
            mask >>= 1;
            ++shift;
        }
        while (mask) {
            bits += mask & 1u;
            mask >>= 1;
        }
        maximum = bits >= 8 ? 255u : ((1u << bits) - 1u);
        return ((((unsigned int)value * maximum + 127u) / 255u) << shift);
    };
    if (!format)
        return 0;
    switch (format->format) {
    case SDL_PIXELFORMAT_ARGB8888:
    case SDL_PIXELFORMAT_ABGR8888:
    case SDL_PIXELFORMAT_RGBA8888:
    case SDL_PIXELFORMAT_BGRA8888:
        return (static_cast<unsigned int>(r) << format->Rshift) |
               (static_cast<unsigned int>(g) << format->Gshift) |
               (static_cast<unsigned int>(b) << format->Bshift) |
               (static_cast<unsigned int>(a) << format->Ashift);
    default:
        break;
    }
    return pack(r, format->Rmask) |
           pack(g, format->Gmask) |
           pack(b, format->Bmask) |
           pack(a, format->Amask);
}

/* =================================================================
 * SDL_GetDisplayMode — missing SDL2 video function
 * ================================================================= */
extern "C" {
int SDL_GetDisplayMode(int displayIndex, int modeIndex, void *mode);
}
int SDL_GetDisplayMode(int displayIndex, int modeIndex, void *mode)
{
    (void)displayIndex;
    (void)modeIndex;
    (void)mode;
    return 0;
}

/* =================================================================
 * SDL_JoystickCurrentPowerLevel — missing from Vita's SDL2
 * ================================================================= */
extern "C" {
int SDL_JoystickCurrentPowerLevel(void *joystick);
}
int SDL_JoystickCurrentPowerLevel(void *joystick)
{
    (void)joystick;
    return -1;
}

/* =================================================================
 * SDL_GetWindowDisplayMode — might be needed
 * ================================================================= */
extern "C" {
int SDL_GetWindowDisplayMode(void *window, void *mode);
}
int SDL_GetWindowDisplayMode(void *window, void *mode)
{
    (void)window;
    (void)mode;
    return 0;
}

/* =================================================================
 * SDL_ttf compatibility layer
 *
 * The Vita SDK's SDL_ttf archive only contains placeholder functions.  mkxp-z
 * also consumes the FreeType face stored at the beginning of TTF_Font, so a
 * sentinel handle is not safe.  Keep the SDL_ttf ABI that mkxp-z uses, but
 * load fonts through the FreeType library already linked for the port.
 * ================================================================= */
struct TTF_Font
{
    /* Keep this first: mkxp-z's font code intentionally obtains the face by
     * reading the first word of SDL_ttf's opaque handle. */
    FT_Face face;
    FT_Library library;
    unsigned char *data;
    size_t data_size;
    int ptsize;
    int style;
    int outline;
    int hinting;
    int kerning;
    /* Windows (GDI) advance widths, set by vitaTtfUseWindowsAdvances. */
    bool win_advances;
    double win_scale;                  /* pixels per font unit */
    std::vector<unsigned char> win_hdmx; /* hdmx widths at this ppem, or empty */
    FT_Fixed win_wide_units;           /* monospaced: wider glyphs are full-width, or 0 */
    FT_Pos win_wide_px;                /* their width, 2 x the average character width */
    /* Per-codepoint Windows widths for a Liberation stand-in (vitaTtfUseTableAdvances). */
    const uint8_t *win_cp_widths;
    const uint16_t *win_cps;
    int win_ncps;
    /* Characters this face lacks (kana, kanji...) come from the bundled
     * CJK font at the same pixel size; created on first need. */
    TTF_Font *fallback;
    FT_Size fallback_size;
};

static FT_Library vita_ttf_library = NULL;

/* FreeType does not copy the buffer passed to FT_New_Memory_Face: it must stay
 * alive for the face's entire lifetime.  RPG Maker asks SDL_ttf for the same
 * font at many sizes (and once more for outlined text).  Keeping a private
 * copy in every TTF_Font consumed tens of MiB and left vitaGL unable to create
 * the first New Game render targets.  Retain one immutable backing buffer per
 * distinct font for the process lifetime while still creating an independent
 * FT_Face for each size/style handle.
 *
 * SDL_RWops does not expose the PHYSFS path here, so identify a source using
 * its size plus hashes of its first and last 4 KiB.  The complete bytes are
 * still read on the first miss; repeated opens only touch those two small
 * samples. */
struct VitaTtfBlob
{
    size_t size;
    uint64_t fingerprint;
    unsigned char *data;
};

static std::vector<VitaTtfBlob> vita_ttf_blobs;

static uint64_t vita_ttf_hash_bytes(uint64_t hash,
                                    const unsigned char *data,
                                    size_t size)
{
    const uint64_t fnv_prime = UINT64_C(1099511628211);
    for (size_t i = 0; i < size; ++i)
    {
        hash ^= data[i];
        hash *= fnv_prime;
    }
    return hash;
}

static bool vita_ttf_fingerprint(SDL_RWops *src, size_t size,
                                 uint64_t *fingerprint)
{
    const size_t sample_size = std::min<size_t>(size, 4096);
    unsigned char sample[4096];
    uint64_t hash = UINT64_C(14695981039346656037);
    hash = vita_ttf_hash_bytes(hash,
                              reinterpret_cast<const unsigned char *>(&size),
                              sizeof(size));

    if (SDL_RWseek(src, 0, RW_SEEK_SET) < 0 ||
        SDL_RWread(src, sample, 1, sample_size) != sample_size)
        return false;
    hash = vita_ttf_hash_bytes(hash, sample, sample_size);

    if (size > sample_size)
    {
        const Sint64 tail = static_cast<Sint64>(size - sample_size);
        if (SDL_RWseek(src, tail, RW_SEEK_SET) < 0 ||
            SDL_RWread(src, sample, 1, sample_size) != sample_size)
            return false;
        hash = vita_ttf_hash_bytes(hash, sample, sample_size);
    }

    *fingerprint = hash;
    return SDL_RWseek(src, 0, RW_SEEK_SET) >= 0;
}

static unsigned char *vita_ttf_find_blob(size_t size, uint64_t fingerprint)
{
    for (const VitaTtfBlob &blob : vita_ttf_blobs)
        if (blob.size == size && blob.fingerprint == fingerprint)
            return blob.data;
    return NULL;
}

static bool vita_ttf_ensure_library()
{
    return vita_ttf_library || FT_Init_FreeType(&vita_ttf_library) == 0;
}

static std::vector<uint32_t> vita_ttf_decode_utf8(const char *text)
{
    std::vector<uint32_t> codepoints;
    if (!text)
        return codepoints;

    const unsigned char *cursor = reinterpret_cast<const unsigned char *>(text);
    while (*cursor)
    {
        uint32_t codepoint = *cursor++;
        if (codepoint < 0x80)
        {
            codepoints.push_back(codepoint);
            continue;
        }

        int continuation = 0;
        if ((codepoint & 0xE0) == 0xC0) { codepoint &= 0x1F; continuation = 1; }
        else if ((codepoint & 0xF0) == 0xE0) { codepoint &= 0x0F; continuation = 2; }
        else if ((codepoint & 0xF8) == 0xF0) { codepoint &= 0x07; continuation = 3; }
        else { codepoints.push_back(0xFFFD); continue; }

        bool valid = true;
        for (int i = 0; i < continuation; ++i)
        {
            if ((cursor[0] & 0xC0) != 0x80)
            {
                valid = false;
                break;
            }
            codepoint = (codepoint << 6) | (*cursor++ & 0x3F);
        }
        codepoints.push_back(valid ? codepoint : 0xFFFD);
        if (!valid)
            while ((*cursor & 0xC0) == 0x80)
                ++cursor;
    }
    return codepoints;
}

static void vita_ttf_close_fallback(TTF_Font *font);

static int vita_ttf_set_size(TTF_Font *font, int ptsize)
{
    if (!font || !font->face || ptsize <= 0)
        return -1;
    /* The fallback follows the new size when next needed. */
    vita_ttf_close_fallback(font);
    if (FT_Set_Pixel_Sizes(font->face, 0, static_cast<FT_UInt>(ptsize)) != 0)
        return -1;
    font->ptsize = ptsize;
    font->win_advances = false;
    font->win_hdmx.clear();
    font->win_cp_widths = NULL;
    return 0;
}

/* A Liberation stand-in at a ppem the Windows width table covers: take the widths
 * Windows gives the real font (Arial, Times New Roman) for those codepoints. */
void vitaTtfUseTableAdvances(TTF_Font *font, const uint8_t *widths,
                             const uint16_t *codepoints, int count)
{
    if (!font)
        return;
    font->win_cp_widths = widths;
    font->win_cps = codepoints;
    font->win_ncps = count;
}

/* Advance widths the way Windows GDI gives them to RGSS (measured on Windows 11
 * against 11 game fonts, sizes 8-48: 441 of 451 strings within 1 px, against
 * 184 with FreeType's own advances):
 *  - the font's hdmx widths at this ppem, when it has them;
 *  - monospaced (panose) and CFF fonts: design advance scaled by the integer ppem;
 *  - other fonts: design advance scaled by the exact size the game asked for,
 *    cellHeight / (winAscent + winDescent). That is why Hello Charlotte's
 *    Coder's Crux 14 is 9 px a letter on Windows, not the 10 px of ppem 25.
 * Each advance is rounded to whole pixels, and GDI does not kern.
 * In a monospaced font a full-width glyph (Japanese, Chinese) is exactly twice
 * the average character width, round(xAvgCharWidth * scale) * 2: VL Gothic 24
 * draws kana 18 px wide on Windows, not 19 (VL Gothic and UmePlus, sizes 8-48:
 * 246 of 246 widths).
 * cellHeight 0 (the size came from a VDMX table) scales by the integer ppem. */
void vitaTtfUseWindowsAdvances(TTF_Font *font, double cellHeight)
{
    if (!font || !font->face || !font->face->size || !FT_IS_SCALABLE(font->face))
        return;
    FT_Face face = font->face;
    const unsigned int ppem = face->size->metrics.x_ppem;
    const TT_OS2 *os2 = static_cast<TT_OS2 *>(FT_Get_Sfnt_Table(face, FT_SFNT_OS2));
    const TT_HoriHeader *hhea =
        static_cast<TT_HoriHeader *>(FT_Get_Sfnt_Table(face, FT_SFNT_HHEA));
    FT_ULong cffLen = 0;
    const bool cff = FT_Load_Sfnt_Table(face, TTAG_CFF, 0, NULL, &cffLen) == 0 ||
                     FT_Load_Sfnt_Table(face, TTAG_CFF2, 0, NULL, &cffLen) == 0;
    const bool mono = os2 && os2->version != 0xFFFF && os2->panose[3] == 9;

    int units = 0;
    if (os2 && os2->version != 0xFFFF)
        units = os2->usWinAscent + std::abs(static_cast<FT_Short>(os2->usWinDescent));
    if (units == 0 && hhea)
        units = hhea->Ascender - hhea->Descender;

    if (cellHeight > 0 && units > 0 && !mono && !cff)
        font->win_scale = cellHeight / units;
    else
        font->win_scale = static_cast<double>(ppem) / face->units_per_EM;

    font->win_wide_units = 0;
    if (mono && os2->xAvgCharWidth > 0)
    {
        const double avgScale = (cellHeight > 0 && units > 0)
            ? cellHeight / units : static_cast<double>(ppem) / face->units_per_EM;
        font->win_wide_units = os2->xAvgCharWidth + os2->xAvgCharWidth / 2;
        font->win_wide_px = static_cast<FT_Pos>(os2->xAvgCharWidth * avgScale + 0.5) * 2;
    }

    font->win_hdmx.clear();
    FT_ULong len = 0;
    if (FT_Load_Sfnt_Table(face, TTAG_hdmx, 0, NULL, &len) == 0 && len >= 8)
    {
        std::vector<unsigned char> t(len);
        if (FT_Load_Sfnt_Table(face, TTAG_hdmx, 0, t.data(), &len) == 0)
        {
            const int records = static_cast<int16_t>((t[2] << 8) | t[3]);
            const uint32_t recSize = (uint32_t(t[4]) << 24) | (t[5] << 16) | (t[6] << 8) | t[7];
            const FT_Long glyphs = face->num_glyphs;
            for (int r = 0; r < records && recSize >= 2u + glyphs; ++r)
            {
                const size_t off = 8 + static_cast<size_t>(r) * recSize;
                if (off + 2 + glyphs > len)
                    break;
                if (t[off] == ppem)
                {
                    font->win_hdmx.assign(t.begin() + off + 2, t.begin() + off + 2 + glyphs);
                    break;
                }
            }
        }
    }
    font->win_advances = true;
    vitaDiagLog("TTF", "win_advances font=%p ppem=%u cell=%.2f units=%d mono=%d cff=%d hdmx=%d scale=%.5f",
                (void *)font, ppem, cellHeight, units, mono ? 1 : 0, cff ? 1 : 0,
                font->win_hdmx.empty() ? 0 : 1, font->win_scale);
}

/* Advance of one glyph in 26.6 under the Windows rule, or -1 if not in use. */
static FT_Pos vita_ttf_win_advance(TTF_Font *font, FT_UInt glyph, uint32_t codepoint)
{
    /* The table holds the regular face's widths; bold and italic keep FreeType's. */
    if (font->win_cp_widths && font->style == TTF_STYLE_NORMAL)
    {
        const uint16_t *end = font->win_cps + font->win_ncps;
        const uint16_t *it = std::lower_bound(font->win_cps, end, codepoint);
        if (it != end && *it == codepoint && font->win_cp_widths[it - font->win_cps])
            return static_cast<FT_Pos>(font->win_cp_widths[it - font->win_cps]) << 6;
    }
    if (!font->win_advances)
        return -1;
    if (glyph < font->win_hdmx.size())
        return static_cast<FT_Pos>(font->win_hdmx[glyph]) << 6;
    FT_Fixed design = 0;
    if (FT_Get_Advance(font->face, glyph, FT_LOAD_NO_SCALE, &design) != 0)
        return -1;
    if (font->win_wide_units && design > font->win_wide_units)
        return font->win_wide_px << 6;
    return static_cast<FT_Pos>(design * font->win_scale + 0.5) << 6;
}

/* SDL_ttf-parity text layout.
 *
 * Surfaces are sized by INK BOUNDS (min/max over rasterized glyph boxes),
 * not by summed advances. Display fonts (Bangers, Luckiest Guy) draw ink
 * past the advance edge; advance-sized surfaces clipped 2-4 px off every
 * per-character draw. Pen evolution matches the measurement so Yanfly-style
 * per-character placement lands exactly where the surface expects it.
 *
 * Outline (TTF_SetFontOutline) renders through the FreeType stroker with
 * round caps/joins, the same construction real SDL_ttf uses. The stroked
 * raster already contains the outline expansion, so bounds need no analytic
 * growth on top. */

struct VitaTtfPlacedGlyph
{
    FT_UInt index;
    int pos_x;
    int left;
    int top;
    unsigned int width;
    unsigned int rows;
    int pitch;
    std::vector<unsigned char> coverage;
};

struct VitaTtfLayout
{
    std::vector<VitaTtfPlacedGlyph> glyphs;
    int min_x;
    int max_x;
    int min_y;
    int max_y;
    int pen_end;
    bool has_ink;
};

// Cache FreeType results, never composed text or GPU textures. Color, position
// and kerning remain per draw. Bound both storage and entry count across faces.
struct VitaTtfGlyphKey
{
    TTF_Font *font;
    FT_UInt index;
    unsigned int x_ppem, y_ppem;
    int style, hinting, outline;
    bool rasterize;
    bool operator==(const VitaTtfGlyphKey &other) const {
        return font == other.font && index == other.index &&
            x_ppem == other.x_ppem && y_ppem == other.y_ppem &&
            style == other.style && hinting == other.hinting &&
            outline == other.outline && rasterize == other.rasterize;
    }
};
struct VitaTtfCachedGlyph
{
    VitaTtfGlyphKey key;
    int left, top, pitch, m_left, m_top;
    unsigned int width, rows, m_width, m_rows;
    FT_Pos advance;
    std::vector<unsigned char> coverage;
};
static std::list<VitaTtfCachedGlyph> vita_ttf_glyphs;
static size_t vita_ttf_glyph_bytes = 0;
static constexpr size_t VitaTtfGlyphEntries = 256;
static constexpr size_t VitaTtfGlyphBytes = 512 * 1024;

static void vita_ttf_forget_glyphs(TTF_Font *font)
{
    for (auto it = vita_ttf_glyphs.begin(); it != vita_ttf_glyphs.end();) {
        if (it->key.font == font) {
            vita_ttf_glyph_bytes -= it->coverage.size();
            it = vita_ttf_glyphs.erase(it);
        } else ++it;
    }
}
static const VitaTtfCachedGlyph *vita_ttf_find_glyph(const VitaTtfGlyphKey &key)
{
    for (auto it = vita_ttf_glyphs.begin(); it != vita_ttf_glyphs.end(); ++it) {
        if (it->key == key) {
            vita_ttf_glyphs.splice(vita_ttf_glyphs.begin(), vita_ttf_glyphs, it);
            return &vita_ttf_glyphs.front();
        }
    }
    return nullptr;
}
static void vita_ttf_remember_glyph(const VitaTtfCachedGlyph &glyph)
{
    if (glyph.coverage.size() > VitaTtfGlyphBytes) return;
    while (!vita_ttf_glyphs.empty() &&
           (vita_ttf_glyphs.size() >= VitaTtfGlyphEntries ||
            vita_ttf_glyph_bytes + glyph.coverage.size() > VitaTtfGlyphBytes)) {
        vita_ttf_glyph_bytes -= vita_ttf_glyphs.back().coverage.size();
        vita_ttf_glyphs.pop_back();
    }
    try {
        vita_ttf_glyphs.push_front(glyph);
        vita_ttf_glyph_bytes += glyph.coverage.size();
    } catch (const std::bad_alloc &) { /* Caching is optional. */ }
}

/* RGSS draws text antialiased through GDI, which ignores a font's embedded
 * bitmap strikes: MS Gothic at 12-22 px comes out smooth on Windows, not as
 * its 1-bit strike (checked with RPG Maker VX Ace in Windows 11, issue 41).
 * Draw the outlines too; only a font that has no outlines uses its strikes. */
static FT_Int32 vita_ttf_load_flags(FT_Face face)
{
    return FT_IS_SCALABLE(face) ? FT_LOAD_NO_BITMAP : FT_LOAD_DEFAULT;
}

/* Glyph pixels as one coverage byte per pixel. Outline glyphs render to
 * 8-bit gray; bitmap glyphs come as FreeType stores them, usually 1 bit per
 * pixel. Reading those rows as bytes drew striped garbage and read past the
 * end of the glyph (issue 41). */
static void vita_ttf_copy_coverage(const FT_Bitmap &bitmap,
                                   std::vector<unsigned char> &coverage)
{
    const unsigned int width = bitmap.width;
    const unsigned int rows = bitmap.rows;
    coverage.clear();
    if (!width || !rows || !bitmap.buffer)
        return;
    coverage.assign(static_cast<size_t>(rows) * width, 0);
    const int pitch = std::abs(bitmap.pitch);
    switch (bitmap.pixel_mode)
    {
    case FT_PIXEL_MODE_GRAY:
    {
        const unsigned int grays = bitmap.num_grays > 1 ? bitmap.num_grays - 1 : 255;
        for (unsigned int y = 0; y < rows; ++y)
        {
            const unsigned char *row = bitmap.buffer + y * pitch;
            for (unsigned int x = 0; x < width; ++x)
                coverage[y * width + x] = grays == 255 ? row[x] :
                    static_cast<unsigned char>(std::min(255U, row[x] * 255U / grays));
        }
        return;
    }
    case FT_PIXEL_MODE_MONO:
        for (unsigned int y = 0; y < rows; ++y)
        {
            const unsigned char *row = bitmap.buffer + y * pitch;
            for (unsigned int x = 0; x < width; ++x)
                coverage[y * width + x] =
                    (row[x >> 3] & (0x80 >> (x & 7))) ? 255 : 0;
        }
        return;
    case FT_PIXEL_MODE_BGRA:
        /* Color strike (emoji): text is drawn in one color, keep the alpha. */
        for (unsigned int y = 0; y < rows; ++y)
        {
            const unsigned char *row = bitmap.buffer + y * pitch;
            for (unsigned int x = 0; x < width; ++x)
                coverage[y * width + x] = row[x * 4 + 3];
        }
        return;
    default:
    {
        /* GRAY2 / GRAY4 and anything else FreeType can convert. */
        FT_Bitmap converted;
        FT_Bitmap_Init(&converted);
        if (FT_Bitmap_Convert(vita_ttf_library, &bitmap, &converted, 1) == 0 &&
            converted.pixel_mode == FT_PIXEL_MODE_GRAY)
            vita_ttf_copy_coverage(converted, coverage);
        else
            coverage.clear();
        FT_Bitmap_Done(vita_ttf_library, &converted);
        return;
    }
    }
}

/* Glyph fallback. Windows draws characters a font lacks with a linked font
 * (Japanese in Arial, or in the default face when a game names a font that
 * is not installed, comes out in a Japanese font, not as boxes). HardRPG's
 * default faces are Latin-only, so a Japanese game whose font is missing drew
 * every kana and kanji as a box. Missing characters now come from the CJK
 * font every package already carries for the launcher (WenQuanYi Micro Hei,
 * app0:font-cjk.ttf). One face is opened from the file on first need and
 * shared; each requesting font gets its own FT_Size at its pixel size. */
static FT_Face vita_ttf_fallback_face = NULL;
static bool vita_ttf_fallback_tried = false;

static const char *vita_ttf_fallback_path()
{
    const char *env = getenv("HARDRPG_CJK_FALLBACK_FONT");
    return env ? env : "app0:font-cjk.ttf";
}

static TTF_Font *vita_ttf_fallback_for(TTF_Font *font)
{
    if (font->fallback)
        return font->fallback;
    if (!vita_ttf_fallback_tried)
    {
        vita_ttf_fallback_tried = true;
        if (FT_New_Face(vita_ttf_library, vita_ttf_fallback_path(), 0,
                        &vita_ttf_fallback_face) != 0)
            vita_ttf_fallback_face = NULL;
        vitaDiagLog("TTF", "glyph_fallback_open path=%s face=%p",
                    vita_ttf_fallback_path(), (void *)vita_ttf_fallback_face);
    }
    if (!vita_ttf_fallback_face || !font->face || !font->face->size)
        return NULL;
    FT_Size size = NULL;
    if (FT_New_Size(vita_ttf_fallback_face, &size) != 0)
        return NULL;
    FT_Activate_Size(size);
    const FT_UInt ppem = font->face->size->metrics.y_ppem;
    if (FT_Set_Pixel_Sizes(vita_ttf_fallback_face, 0, ppem ? ppem : 1) != 0)
    {
        FT_Done_Size(size);
        return NULL;
    }
    TTF_Font *fb = new (std::nothrow) TTF_Font();
    if (!fb)
    {
        FT_Done_Size(size);
        return NULL;
    }
    fb->face = vita_ttf_fallback_face;
    fb->library = vita_ttf_library;
    fb->ptsize = font->ptsize;
    fb->kerning = 0;
    font->fallback = fb;
    font->fallback_size = size;
    return fb;
}

/* The face to draw `codepoint` with: the font's own, or the fallback when
 * the font has no glyph for it. */
static TTF_Font *vita_ttf_glyph_source(TTF_Font *font, uint32_t codepoint,
                                       FT_UInt *glyph)
{
    *glyph = FT_Get_Char_Index(font->face, codepoint);
    if (*glyph || codepoint < 0x80)
        return font;
    TTF_Font *fb = vita_ttf_fallback_for(font);
    if (!fb)
        return font;
    const FT_UInt fbGlyph = FT_Get_Char_Index(fb->face, codepoint);
    if (!fbGlyph)
        return font;
    FT_Activate_Size(font->fallback_size);
    fb->style = font->style;
    fb->hinting = font->hinting;
    fb->outline = font->outline;
    *glyph = fbGlyph;
    return fb;
}

static void vita_ttf_close_fallback(TTF_Font *font)
{
    if (!font->fallback)
        return;
    vita_ttf_forget_glyphs(font->fallback);
    delete font->fallback;
    font->fallback = NULL;
    FT_Done_Size(font->fallback_size);
    font->fallback_size = NULL;
}

static bool vita_ttf_layout(TTF_Font *font,
                            const std::vector<uint32_t> &codepoints,
                            bool rasterize, VitaTtfLayout *layout)
{
    if (!font || !font->face || !layout)
        return false;

    layout->glyphs.clear();
    layout->min_x = 0;
    layout->max_x = 0;
    layout->min_y = 0;
    layout->max_y = 0;
    layout->pen_end = 0;
    layout->has_ink = false;

    if (codepoints.empty())
        return true;

    const int outline = font->outline > 0 ? font->outline : 0;
    const int ascender = font->face->size
        ? static_cast<int>(font->face->size->metrics.ascender >> 6)
        : font->ptsize;

    FT_Pos pen = 0;
    FT_UInt previous = 0;
    TTF_Font *previous_src = NULL;
    bool first_box = true;

    for (uint32_t codepoint : codepoints)
    {
        FT_UInt glyph = 0;
        TTF_Font *src = vita_ttf_glyph_source(font, codepoint, &glyph);
        if (font->kerning && !font->win_advances && previous && glyph &&
            src == font && previous_src == font)
        {
            FT_Vector kerning = {};
            if (FT_Get_Kerning(font->face, previous, glyph,
                               FT_KERNING_DEFAULT, &kerning) == 0)
                pen += kerning.x;
        }
        const int pos_x = static_cast<int>((pen + 32) & ~static_cast<FT_Pos>(63)) >> 6;

        int left = 0;
        int top = 0;
        unsigned int width = 0;
        unsigned int rows = 0;
        int pitch = 0;
        /* Unstroked measure box: bounds always derive from this, even when
         * the output pixels come from the stroker. */
        int m_left = 0;
        int m_top = 0;
        unsigned int m_width = 0;
        unsigned int m_rows = 0;
        std::vector<unsigned char> coverage;

        const VitaTtfGlyphKey key{src, glyph,
            src->face->size ? src->face->size->metrics.x_ppem : 0U,
            src->face->size ? src->face->size->metrics.y_ppem : 0U,
            font->style, font->hinting, outline, rasterize};
        const VitaTtfCachedGlyph *cached = vita_ttf_find_glyph(key);
        FT_Pos advance = 0;
        bool loaded = cached != nullptr;
        bool cacheable = !rasterize;
        if (cached) {
            left = cached->left; top = cached->top;
            width = cached->width; rows = cached->rows; pitch = cached->pitch;
            m_left = cached->m_left; m_top = cached->m_top;
            m_width = cached->m_width; m_rows = cached->m_rows;
            advance = cached->advance;
            coverage = cached->coverage;
        } else if (FT_Load_Glyph(src->face, glyph,
                                 vita_ttf_load_flags(src->face)) == 0) {
            loaded = true;
            advance = src->face->glyph->advance.x;
            if (rasterize)
            {
                /* Measure from the UNSTROKED raster; the surface then grows
                 * by `outline` per side (real SDL_ttf geometry), so the
                 * outline fringe sits one row inside the edge instead of on
                 * it, where the blend/source-crop trims eat it. Sizing from
                 * the stroked raster cut the bottom outline row. */
                const bool want_stroke =
                    outline > 0 &&
                    src->face->glyph->format == FT_GLYPH_FORMAT_OUTLINE;
                FT_Glyph outline_copy = NULL;
                if (want_stroke)
                {
                    if (FT_Get_Glyph(src->face->glyph, &outline_copy) != 0)
                        outline_copy = NULL;
                }

                bool have_bitmap = false;
                FT_Bitmap *bitmap = NULL;
                if (FT_Render_Glyph(src->face->glyph,
                                    FT_RENDER_MODE_NORMAL) == 0)
                {
                    bitmap = &src->face->glyph->bitmap;
                    left = src->face->glyph->bitmap_left;
                    top = src->face->glyph->bitmap_top;
                    have_bitmap = true;
                    cacheable = !want_stroke;
                }

                if (have_bitmap && bitmap)
                {
                    width = bitmap->width;
                    rows = bitmap->rows;
                    pitch = std::abs(bitmap->pitch);
                    m_left = left;
                    m_top = top;
                    m_width = width;
                    m_rows = rows;
                    vita_ttf_copy_coverage(*bitmap, coverage);
                }

                if (outline_copy)
                {
                    FT_Stroker stroker = NULL;
                    bool stroked = false;
                    if (FT_Stroker_New(vita_ttf_library, &stroker) == 0)
                    {
                        FT_Stroker_Set(stroker,
                                       static_cast<FT_Fixed>(outline * 64),
                                       FT_STROKER_LINECAP_ROUND,
                                       FT_STROKER_LINEJOIN_ROUND, 0);
                        if (FT_Glyph_Stroke(&outline_copy, stroker, 1) == 0 &&
                            FT_Glyph_To_Bitmap(&outline_copy,
                                               FT_RENDER_MODE_NORMAL,
                                               0, 1) == 0)
                        {
                            FT_BitmapGlyph bitmap_glyph =
                                reinterpret_cast<FT_BitmapGlyph>(outline_copy);
                            left = bitmap_glyph->left;
                            top = bitmap_glyph->top;
                            width = bitmap_glyph->bitmap.width;
                            rows = bitmap_glyph->bitmap.rows;
                            pitch = std::abs(bitmap_glyph->bitmap.pitch);
                            vita_ttf_copy_coverage(bitmap_glyph->bitmap,
                                                   coverage);
                            stroked = true;
                        }
                        FT_Stroker_Done(stroker);
                    }
                    FT_Done_Glyph(outline_copy);
                    cacheable = have_bitmap && stroked;
                }
            }
            else
            {
                const FT_Glyph_Metrics &metrics =
                    src->face->glyph->metrics;
                left = static_cast<int>(metrics.horiBearingX >> 6);
                top = static_cast<int>(metrics.horiBearingY >> 6);
                width = static_cast<unsigned int>(
                    std::max<FT_Pos>(metrics.width >> 6, 0));
                rows = static_cast<unsigned int>(
                    std::max<FT_Pos>(metrics.height >> 6, 0));
                m_left = left;
                m_top = top;
                m_width = width;
                m_rows = rows;
            }

            if (cacheable) {
                try {
                    vita_ttf_remember_glyph(VitaTtfCachedGlyph{key,
                        left, top, pitch, m_left, m_top, width, rows, m_width, m_rows,
                        advance, coverage});
                } catch (const std::bad_alloc &) { /* Keep the rendered result. */ }
            }
        }
        if (loaded) {
            const FT_Pos win_advance = src == font
                ? vita_ttf_win_advance(font, glyph, codepoint) : -1;
            if (win_advance >= 0)
                advance = win_advance;
            if (m_width && m_rows)
            {
                const int box_left = pos_x + m_left;
                const int box_top = ascender - m_top;
                const int box_right = box_left + static_cast<int>(m_width);
                const int box_bottom = box_top + static_cast<int>(m_rows);
                if (first_box)
                {
                    layout->min_x = box_left;
                    layout->max_x = box_right;
                    layout->min_y = box_top;
                    layout->max_y = box_bottom;
                    first_box = false;
                }
                else
                {
                    layout->min_x = std::min(layout->min_x, box_left);
                    layout->max_x = std::max(layout->max_x, box_right);
                    layout->min_y = std::min(layout->min_y, box_top);
                    layout->max_y = std::max(layout->max_y, box_bottom);
                }
                layout->has_ink = true;
            }

            pen += advance;
            previous = glyph;
            previous_src = src;
        }

        if (rasterize)
        {
            VitaTtfPlacedGlyph placed;
            placed.index = glyph;
            placed.pos_x = pos_x;
            placed.left = left;
            placed.top = top;
            placed.width = width;
            placed.rows = rows;
            placed.pitch = pitch;
            placed.coverage.swap(coverage);
            layout->glyphs.push_back(placed);
        }
    }

    layout->pen_end = static_cast<int>(pen >> 6);

    /* Trailing whitespace carries no ink but still advances the pen
     * (single-space strings must measure non-zero, as real SDL_ttf). */
    if (layout->has_ink)
        layout->max_x = std::max(layout->max_x, layout->pen_end);

    return true;
}

static int vita_ttf_font_height(TTF_Font *font)
{
    if (!font || !font->face || !font->face->size)
        return 0;
    // SDL_ttf's canvas uses the scaled ascender-to-descender span, rounded
    // up, rather than FreeType's line-spacing metric or each string's ink.
    // Some fonts store the descender as a positive distance (the Pokemon
    // fan-game fonts "Power Green" and friends: +512 of 2048 units). Windows
    // reads their OS/2 table and is unaffected; ascender - descender halves
    // the height and RGSS games that size text by text_size cut its bottom.
    const FT_Short descender = font->face->descender > 0
        ? static_cast<FT_Short>(-font->face->descender) : font->face->descender;
    const FT_Pos span = FT_MulFix(font->face->ascender - descender,
                                  font->face->size->metrics.y_scale);
    return std::max(static_cast<int>((span + 63) >> 6), 1);
}

static int vita_ttf_text_width(TTF_Font *font,
                               const std::vector<uint32_t> &codepoints)
{
    FrameProfile::Scope profile(FrameProfile::TtfMeasure);
    if (!font || !font->face)
        return 0;

    VitaTtfLayout layout;
    if (!vita_ttf_layout(font, codepoints, false, &layout))
        return 0;
    const int grow = std::max(font->outline, 0);
    if (!layout.has_ink)
        return std::max(layout.pen_end, 0) + 2 * grow;
    return std::max(layout.max_x - std::min(layout.min_x, 0), 0) + 2 * grow;
}

/* H7 raster sub-split. Gated by app0:/text-profile.on like TEXTTIME. */
struct TtfSplitTotals {
    uint64_t count;
    double ms[4];
};
static TtfSplitTotals ttfSplitTotals = {};

static SDL_Surface *vita_ttf_render(TTF_Font *font, const char *text,
                                     SDL_Color color)
{
    FrameProfile::Scope profile(FrameProfile::TtfRaster);
    if (!font || !font->face || !text) {
        vitaDiagLog("TTF", "render_invalid font=%p face=%p text=%p",
                    (void *)font, font ? (void *)font->face : nullptr,
                    (const void *)text);
        return NULL;
    }

    const bool ttfSplitEnabled = vitaDiagTextProfileEnabled();
    const double ttfSplitFreq = ttfSplitEnabled
        ? static_cast<double>(SDL_GetPerformanceFrequency()) : 1.0;
    const Uint64 ttfT0 = ttfSplitEnabled ? SDL_GetPerformanceCounter() : 0;
    double ttfElapsed[4] = {};

    const std::vector<uint32_t> codepoints = vita_ttf_decode_utf8(text);
    VitaTtfLayout layout;
    if (!vita_ttf_layout(font, codepoints, true, &layout))
        return NULL;
    int width;
    int height;
    int xstart = 0;
    int ystart = 0;
    int ascender = font->face->size
        ? static_cast<int>(font->face->size->metrics.ascender >> 6)
        : font->ptsize;
    const int grow = font->outline > 0 ? font->outline : 0;
    if (layout.has_ink)
    {
        /* Preserve positive bearings and a shared font baseline. Tight ink
         * surfaces put real strokes inside RGSS's top/left outline crop and
         * vertically shift letters in games drawing character by character.
         * Negative bearings need extra canvas space, not clipped pixels. */
        xstart = -std::min(layout.min_x, 0) + grow;
        ystart = -std::min(layout.min_y, 0) + grow;
        width = std::max(layout.max_x + xstart + grow, 1);
        height = std::max(vita_ttf_font_height(font), layout.max_y) + ystart + grow;
    }
    else
    {
        width = std::max(layout.pen_end + 2 * grow, 1);
        height = std::max(vita_ttf_font_height(font) + 2 * grow, 1);
    }
    Uint64 ttfT1 = 0;
    if (ttfSplitEnabled) {
        ttfT1 = SDL_GetPerformanceCounter();
        ttfElapsed[0] = (ttfT1 - ttfT0) * 1000.0 / ttfSplitFreq;
    }
    vitaDiagLog("TTF", "render_begin font=%p bytes=%lu cps=%lu size=%dx%d",
                (void *)font,
                static_cast<unsigned long>(std::strlen(text)),
                static_cast<unsigned long>(codepoints.size()), width, height);
    SDL_Surface *surface = SDL_CreateRGBSurface(
        0, width, height, 32,
        0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
    if (!surface) {
        vitaDiagLog("TTF", "render_surface_failed error=%s", SDL_GetError());
        return NULL;
    }
    vitaDiagLog("TTF", "render_surface_created surface=%p format=%p pixels=%p pitch=%d",
                (void *)surface, (void *)surface->format, surface->pixels,
                surface->pitch);

    SDL_FillRect(surface, NULL, SDL_MapRGBA(surface->format, 0, 0, 0, 0));
    vitaDiagLog("TTF", "render_surface_cleared");
    if (ttfSplitEnabled)
        ttfElapsed[1] = (SDL_GetPerformanceCounter() - ttfT1) * 1000.0 / ttfSplitFreq;
    const Uint64 ttfP0 = ttfSplitEnabled ? SDL_GetPerformanceCounter() : 0;
    for (size_t gi = 0; gi < layout.glyphs.size(); ++gi)
    {
        const VitaTtfPlacedGlyph &placed = layout.glyphs[gi];
        if (placed.coverage.empty() || !placed.width || !placed.rows)
            continue;
        vitaDiagLog("TTF", "glyph_rendered cp=%lu width=%u rows=%u pitch=%d",
                    static_cast<unsigned long>(codepoints[gi]),
                    placed.width, placed.rows, placed.pitch);
        const int origin_x = xstart + placed.pos_x + placed.left;
        const int origin_y = ystart + ascender - placed.top;
        for (unsigned int y = 0; y < placed.rows; ++y)
        {
            const int dst_y = origin_y + static_cast<int>(y);
            if (dst_y < 0 || dst_y >= surface->h)
                continue;
            for (unsigned int x = 0; x < placed.width; ++x)
            {
                const int dst_x = origin_x + static_cast<int>(x);
                if (dst_x < 0 || dst_x >= surface->w)
                    continue;
                const Uint8 alpha = static_cast<Uint8>(
                    (static_cast<unsigned int>(placed.coverage[y * placed.width + x]) * color.a) / 255U);
                const Uint32 pixel = SDL_MapRGBA(surface->format, color.r,
                                                 color.g, color.b, alpha);
                *reinterpret_cast<Uint32 *>(
                    static_cast<Uint8 *>(surface->pixels) +
                    dst_y * surface->pitch + dst_x * sizeof(Uint32)) = pixel;
            }
        }
        if (ttfSplitEnabled)
            ttfElapsed[3] += (SDL_GetPerformanceCounter() - ttfP0) * 1000.0 / ttfSplitFreq;
    }
    vitaDiagLog("TTF", "render_end surface=%p pitch=%d", (void *)surface,
                surface->pitch);
    if (ttfSplitEnabled) {
        const uint64_t ttfCount = ++ttfSplitTotals.count;
        for (int i = 0; i < 4; ++i) ttfSplitTotals.ms[i] += ttfElapsed[i];
        if ((ttfCount & (ttfCount - 1)) == 0 || ttfCount % 16 == 0)
            vitaDiagLog("TTFSPLIT", "draws=%llu mean_ms width=%.3f alloc=%.3f glyphft=%.3f pixloop=%.3f",
                        static_cast<unsigned long long>(ttfCount),
                        ttfSplitTotals.ms[0] / ttfCount, ttfSplitTotals.ms[1] / ttfCount,
                        ttfSplitTotals.ms[2] / ttfCount, ttfSplitTotals.ms[3] / ttfCount);
    }
    return surface;
}

extern "C" {
TTF_Font *TTF_OpenFont(const char *file, int ptsize)
{
    if (!file)
        return NULL;
    SDL_RWops *src = SDL_RWFromFile(file, "rb");
    return src ? TTF_OpenFontRW(src, 1, ptsize) : NULL;
}

TTF_Font *TTF_OpenFontIndexRW(SDL_RWops *src, int freesrc, int ptsize, long index);

TTF_Font *TTF_OpenFontRW(SDL_RWops *src, int freesrc, int ptsize)
{
    return TTF_OpenFontIndexRW(src, freesrc, ptsize, 0);
}

/* 'index' picks the face inside a font collection (.ttc), like SDL_ttf.
 * The file's bytes are shared with other faces of the same file through
 * the blob cache. */
TTF_Font *TTF_OpenFontIndexRW(SDL_RWops *src, int freesrc, int ptsize, long index)
{
    if (!src) {
        vitaDiagLog("TTF", "open_failed source_null ptsize=%d", ptsize);
        return NULL;
    }
    if (!vita_ttf_ensure_library())
    {
        vitaDiagLog("TTF", "open_failed freetype_init ptsize=%d", ptsize);
        if (freesrc)
            SDL_RWclose(src);
        return NULL;
    }

    const Sint64 size = SDL_RWsize(src);
    {
        static uint64_t lastT = 0;
        uint64_t now = sceKernelGetSystemTimeWide();
        vitaDiagLog("TTF", "open_size size=%lld ptsize=%d us_since_prev=%llu",
                    (long long)size, ptsize,
                    (unsigned long long)(lastT ? now - lastT : 0));
        lastT = now;
    }
    if (size <= 0 || static_cast<uint64_t>(size) > SIZE_MAX)
    {
        vitaDiagLog("TTF", "open_stream_invalid size=%lld", (long long)size);
        if (freesrc)
            SDL_RWclose(src);
        return NULL;
    }

    const size_t data_size = static_cast<size_t>(size);
    uint64_t fingerprint = 0;
    const bool fingerprint_ok = vita_ttf_fingerprint(src, data_size,
                                                     &fingerprint);
    unsigned char *data = fingerprint_ok
        ? vita_ttf_find_blob(data_size, fingerprint) : NULL;
    const bool cache_hit = data != NULL;

    if (!cache_hit)
    {
        data = static_cast<unsigned char *>(malloc(data_size));
        if (!data)
        {
            vitaDiagLog("TTF", "open_failed malloc size=%lld", (long long)size);
            if (freesrc)
                SDL_RWclose(src);
            return NULL;
        }
        const Sint64 seek_result = SDL_RWseek(src, 0, RW_SEEK_SET);
        const size_t read = seek_result >= 0
            ? SDL_RWread(src, data, 1, data_size) : 0;
        if (read != data_size)
        {
            vitaDiagLog("TTF", "open_failed read expected=%lld got=%zu seek=%lld",
                        (long long)size, read, (long long)seek_result);
            free(data);
            if (freesrc)
                SDL_RWclose(src);
            return NULL;
        }

        /* A non-seekable source cannot take the fast path, but keeping its
         * backing bytes alive is still required by FT_New_Memory_Face. */
        if (!fingerprint_ok)
            fingerprint = vita_ttf_hash_bytes(
                UINT64_C(14695981039346656037), data, data_size);
    }
    if (freesrc)
        SDL_RWclose(src);

    FT_Face face = NULL;
    const FT_Error face_error = FT_New_Memory_Face(
        vita_ttf_library, data, static_cast<FT_Long>(size), static_cast<FT_Long>(index), &face);
    if (face_error != 0)
    {
        vitaDiagLog("TTF", "open_failed freetype_face size=%lld error=%d",
                    (long long)size, (int)face_error);
        if (!cache_hit)
            free(data);
        return NULL;
    }

    if (!cache_hit)
    {
        vita_ttf_blobs.push_back(VitaTtfBlob{data_size, fingerprint, data});
        size_t blob_total = 0;
        for (const VitaTtfBlob &blob : vita_ttf_blobs)
            blob_total += blob.size;
        vitaDiagLog("TTF", "blob_cache_miss size=%lld entries=%lu total=%lu",
                    (long long)size, (unsigned long)vita_ttf_blobs.size(),
                    (unsigned long)blob_total);
    }
    else
    {
        vitaDiagLog("TTF", "blob_cache_hit size=%lld entries=%lu",
                    (long long)size, (unsigned long)vita_ttf_blobs.size());
    }

    TTF_Font *font = new TTF_Font{};
    font->face = face;
    font->library = vita_ttf_library;
    font->data = data;
    font->data_size = static_cast<size_t>(size);
    font->ptsize = 0;
    font->style = TTF_STYLE_NORMAL;
    font->outline = 0;
    font->hinting = 0;
    font->kerning = 1;
    if (ptsize > 0 && vita_ttf_set_size(font, ptsize) != 0)
    {
        FT_Done_Face(face);
        delete font;
        return NULL;
    }
    vitaDiagLog("TTF", "open_ok font=%p size=%lld ptsize=%d", (void *)font,
                (long long)size, ptsize);
    return font;
}

int TTF_Init(void)
{
    return vita_ttf_ensure_library() ? 0 : -1;
}

void TTF_Quit(void)
{
    /* Font objects own their faces and are destroyed before SDL_ttf quits. */
}

int TTF_FontHeight(TTF_Font *font)
{
    return vita_ttf_font_height(font);
}

int TTF_GetFontStyle(TTF_Font *font)
{
    return font ? font->style : TTF_STYLE_NORMAL;
}

void TTF_SetFontStyle(TTF_Font *font, int style)
{
    if (font)
        font->style = style;
}

int TTF_SizeUTF8(TTF_Font *font, const char *text, int *w, int *h)
{
    if (!font || !font->face || !text) {
        vitaDiagLog("TTF", "size_invalid font=%p face=%p text=%p",
                    (void *)font, font ? (void *)font->face : nullptr,
                    (const void *)text);
        return -1;
    }
    if (w)
    {
        *w = vita_ttf_text_width(font, vita_ttf_decode_utf8(text));
    }
    if (h)
    {
        *h = vita_ttf_font_height(font) + 2 * std::max(font->outline, 0);
    }
    return 0;
}

void TTF_CloseFont(TTF_Font *font)
{
    if (!font)
        return;
    vita_ttf_close_fallback(font);
    vita_ttf_forget_glyphs(font);
    if (font->face)
        FT_Done_Face(font->face);
    /* vita_ttf_blobs owns the immutable backing memory.  It intentionally
     * remains resident until process exit so later sizes can reopen without
     * another full-file read or allocation. */
    delete font;
}

SDL_Surface *TTF_RenderUTF8_Blended(TTF_Font *font, const char *text, SDL_Color fg)
{
    return vita_ttf_render(font, text, fg);
}

SDL_Surface *TTF_RenderUTF8_Solid(TTF_Font *font, const char *text, SDL_Color fg)
{
    return vita_ttf_render(font, text, fg);
}

void TTF_SetFontKerning(TTF_Font *font, int allowed)
{
    if (font)
        font->kerning = allowed != 0;
}

int TTF_GetFontOutline(TTF_Font *font)
{
    return font ? font->outline : 0;
}

void TTF_SetFontOutline(TTF_Font *font, int outline)
{
    if (font)
        font->outline = outline;
}

const char *TTF_FontFaceFamilyName(TTF_Font *font)
{
    return font && font->face ? font->face->family_name : NULL;
}

const char *TTF_FontFaceStyleName(TTF_Font *font)
{
    return font && font->face ? font->face->style_name : NULL;
}

int TTF_SetFontSize(TTF_Font *font, int ptsize)
{
    const int result = vita_ttf_set_size(font, ptsize);
    vitaDiagLog("TTF", "set_size font=%p face=%p ptsize=%d result=%d",
                (void *)font, font ? (void *)font->face : nullptr,
                ptsize, result);
    return result;
}

void TTF_SetFontHinting(TTF_Font *font, int hinting)
{
    if (font)
        font->hinting = hinting;
}

int TTF_GlyphMetrics(TTF_Font *font, Uint16 ch, int *minx, int *maxx,
                     int *miny, int *maxy, int *advance)
{
    if (!font || !font->face || FT_Load_Char(font->face, ch, vita_ttf_load_flags(font->face)) != 0)
        return -1;
    const FT_Glyph_Metrics &metrics = font->face->glyph->metrics;
    const int outline = font->outline > 0 ? font->outline : 0;
    if (minx) *minx = static_cast<int>(metrics.horiBearingX >> 6);
    if (maxx) *maxx = static_cast<int>((metrics.horiBearingX + metrics.width) >> 6) + 2 * outline;
    if (maxy) *maxy = static_cast<int>(metrics.horiBearingY >> 6) + 2 * outline;
    if (miny) *miny = static_cast<int>((metrics.horiBearingY - metrics.height) >> 6);
    if (advance) *advance = static_cast<int>(metrics.horiAdvance >> 6);
    return 0;
}

int TTF_MeasureUTF8(TTF_Font *font, const char *text, int measure_width,
                    int *extent, int *count)
{
    if (!font || !text)
        return -1;
    const std::vector<uint32_t> codepoints = vita_ttf_decode_utf8(text);
    int width = 0;
    int measured = 0;
    for (uint32_t codepoint : codepoints)
    {
        int glyph_width = 0;
        std::vector<uint32_t> one(1, codepoint);
        glyph_width = vita_ttf_text_width(font, one);
        if (measure_width > 0 && measured > 0 && width + glyph_width > measure_width)
            break;
        width += glyph_width;
        ++measured;
    }
    if (extent) *extent = width;
    if (count) *count = measured;
    return 0;
}
}


/* =================================================================
 * pixman — ARM SIMD/NEON optimizations not compiled into Vita's port
 * ================================================================= */
extern "C" {
void _pixman_implementation_create_arm_simd(void);
void _pixman_implementation_create_arm_neon(void);
}
void _pixman_implementation_create_arm_simd(void) {}
void _pixman_implementation_create_arm_neon(void) {}

/* =================================================================
 * OpenAL — alGetBufferi, missing from Vita's OpenAL port
 * ================================================================= */
extern "C" {
void alGetBufferi(unsigned int buffer, int param, int *value);
}
void alGetBufferi(unsigned int buffer, int param, int *value)
{
    (void)buffer;
    (void)param;
    if (value) *value = 0;
}

/* Failed C allocations (Ruby heap pages use memalign) name their size,
 * caller and the heap state, so an out-of-memory can be traced. Runs only
 * when an allocation has already failed. */
extern "C" {
void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
void *__real_realloc(void *, size_t);
void *__real_memalign(size_t, size_t);
}
static void vitaNoteFailedAlloc(const char *what, size_t size, void *caller)
{
    static unsigned logged = 0;
    if (logged >= 24)
        return;
    ++logged;
    struct mallinfo mi = mallinfo();
    SceKernelFreeMemorySizeInfo info;
    info.size = sizeof(info);
    int kr = sceKernelGetFreeMemorySize(&info);
    char line[256];
    snprintf(line, sizeof(line),
             "C allocation failed: %s %u bytes, caller %p (ref %p) arena=%u used=%u free=%u blocks=%u top=%u kuser=%d/%d\n",
             what, (unsigned)size, caller, (void *)&vitaNoteFailedAlloc,
             (unsigned)mi.arena, (unsigned)mi.uordblks, (unsigned)mi.fordblks,
             (unsigned)mi.ordblks, (unsigned)mi.keepcost, kr, kr == 0 ? info.size_user : 0);
    fputs(line, stderr);
}
/* Kernel blocks for allocations of 16 KB and up that the C heap cannot place.
 * The C heap is one fixed area; a long session leaves its free space in
 * thousands of small pieces (LonaRPG: 62 MB free in 5400 pieces, no 128 KB
 * hole, while the kernel still had 56 MB). Each such allocation gets its own
 * block, given back on free. */
extern "C" void __real_free(void *);
extern "C" size_t __real_malloc_usable_size(void *);
static const size_t kBigMin = 16384;
static const int kBigMax = 512;
static struct { uintptr_t lo; size_t size; int uid; } bigBlocks[kBigMax];
static int bigCount = 0;
static uintptr_t bigLo = UINTPTR_MAX, bigHi = 0;
static volatile int bigLock = 0;
static unsigned bigUsed = 0;
static void bigEnter()
{
    int spins = 0;
    while (__sync_lock_test_and_set(&bigLock, 1))
        if (++spins >= 64) { sceKernelDelayThread(50); spins = 0; }
}
static void bigLeave() { __sync_lock_release(&bigLock); }
static void *bigAlloc(size_t n)
{
    if (n < kBigMin || n > (64u << 20))
        return NULL;
    const size_t size = (n + 4095) & ~(size_t)4095;
    SceKernelFreeMemorySizeInfo info;
    info.size = sizeof(info);
    if (sceKernelGetFreeMemorySize(&info) == 0 && (size_t)info.size_user < size + (4u << 20))
        return NULL;
    int uid = sceKernelAllocMemBlock("hardrpg_big", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, NULL);
    if (uid < 0)
        return NULL;
    void *base = NULL;
    if (sceKernelGetMemBlockBase(uid, &base) < 0 || !base) {
        sceKernelFreeMemBlock(uid);
        return NULL;
    }
    bigEnter();
    int slot = -1;
    for (int i = 0; i < bigCount && slot < 0; ++i)
        if (!bigBlocks[i].lo)
            slot = i;
    if (slot < 0 && bigCount < kBigMax)
        slot = bigCount++;
    if (slot >= 0) {
        bigBlocks[slot].lo = (uintptr_t)base;
        bigBlocks[slot].size = size;
        bigBlocks[slot].uid = uid;
        if ((uintptr_t)base < bigLo) bigLo = (uintptr_t)base;
        if ((uintptr_t)base + size > bigHi) bigHi = (uintptr_t)base + size;
    }
    const unsigned used = ++bigUsed;
    bigLeave();
    if (slot < 0) {
        sceKernelFreeMemBlock(uid);
        return NULL;
    }
    if (used <= 3 || (used & (used - 1)) == 0)
        fprintf(stderr, "C heap full: %u bytes from a kernel block (%u so far)\n", (unsigned)n, used);
    return base;
}
/* Size of a kernel-block allocation, or 0. */
static size_t bigSize(void *ptr)
{
    const uintptr_t p = (uintptr_t)ptr;
    if (!bigCount || p < bigLo || p >= bigHi)
        return 0;
    size_t size = 0;
    bigEnter();
    for (int i = 0; i < bigCount; ++i)
        if (bigBlocks[i].lo == p) {
            size = bigBlocks[i].size;
            break;
        }
    bigLeave();
    return size;
}
static bool bigFree(void *ptr)
{
    const uintptr_t p = (uintptr_t)ptr;
    if (!bigCount || p < bigLo || p >= bigHi)
        return false;
    int uid = -1;
    bigEnter();
    for (int i = 0; i < bigCount; ++i)
        if (bigBlocks[i].lo == p) {
            uid = bigBlocks[i].uid;
            bigBlocks[i].lo = 0;
            break;
        }
    bigLeave();
    if (uid < 0)
        return false;
    sceKernelFreeMemBlock(uid);
    return true;
}

/* A failed allocation first gives back the prefetcher's decoded images and
 * sounds and reloadable parked-image RAM copies (they can all be loaded again)
 * and tries once more: LonaRPG's Ruby died on a 128 KB string with 43 MB free
 * in 4000 pieces. */
extern "C" bool vitaDropReloadableParkCopies(size_t needBytes) __attribute__((weak));
static volatile int allocRetrying = 0;
static bool freeForRetry(size_t needBytes = 0)
{
    if (__sync_lock_test_and_set(&allocRetrying, 1))
        return false;
    bool freed = AssetPrefetch::releaseMemoryNoWait();
    if (vitaDropReloadableParkCopies && vitaDropReloadableParkCopies(needBytes))
        freed = true;
    __sync_lock_release(&allocRetrying);
    return freed;
}
extern "C" {
void *__wrap_malloc(size_t n)
{
    void *p = __real_malloc(n);
    if (!p && n && freeForRetry(n))
        p = __real_malloc(n);
    if (!p) {
        p = bigAlloc(n);
        if (!p && n && freeForRetry(n)) {
            p = __real_malloc(n);
            if (!p) p = bigAlloc(n);
        }
    }
    if (!p && n) vitaNoteFailedAlloc("malloc", n, __builtin_return_address(0));
    return p;
}
void *__wrap_calloc(size_t a, size_t b)
{
    void *p = __real_calloc(a, b);
    if (!p && a && b && freeForRetry(a * b))
        p = __real_calloc(a, b);
    if (!p && a && b && b <= (64u << 20) / a) {
        p = bigAlloc(a * b);
        if (!p && freeForRetry(a * b))
            p = bigAlloc(a * b);
        if (p)
            memset(p, 0, a * b);
    }
    if (!p && a && b) vitaNoteFailedAlloc("calloc", a * b, __builtin_return_address(0));
    return p;
}
void *__wrap_realloc(void *o, size_t n)
{
    if (const size_t old = o ? bigSize(o) : 0) {
        if (!n) {
            bigFree(o);
            return NULL;
        }
        void *q = __wrap_malloc(n);
        if (!q)
            return NULL;
        memcpy(q, o, old < n ? old : n);
        bigFree(o);
        return q;
    }
    void *p = __real_realloc(o, n);
    if (!p && n && freeForRetry())
        p = __real_realloc(o, n);
    if (!p && n && o) {
        p = bigAlloc(n);
        if (p) {
            const size_t old = __real_malloc_usable_size(o);
            memcpy(p, o, old < n ? old : n);
            __real_free(o);
        }
    } else if (!p && n) {
        p = bigAlloc(n);
    }
    if (!p && n) vitaNoteFailedAlloc("realloc", n, __builtin_return_address(0));
    return p;
}
/* Ruby heap pages (16 KB, 16 KB aligned) come from their own pool of 1 MB kernel blocks.
 * From the C heap, each needs a 32 KB hole; after a long battle the heap had 18 MB free in
 * 4000 small pieces and no such hole, and Ruby died with "[FATAL] failed to allocate memory"
 * (Pokemon Uranium). Kernel blocks are not fragmented by small allocations. Pool pages are
 * reused, never returned; if the kernel has no block left, the C heap is used as before. */
void __real_free(void *);
/* Set for Pokemon Essentials games only (HardRPGEssentialsNative.memory_rules): elsewhere the
 * pool would take kernel memory the pixel blocks need (Pocket Mirror's 50 MB pictures). */
extern "C" { volatile int vitaEssentialsMemory = 0; }
static const size_t kRubyPage = 16384;
static const size_t kPoolChunk = 1024 * 1024;
static struct { uintptr_t lo, hi; } rubyPoolChunks[96];
static int rubyPoolCount = 0;
static uintptr_t rubyPoolLo = UINTPTR_MAX, rubyPoolHi = 0;
static void *rubyPoolFree = NULL;
static volatile int rubyPoolLock = 0;
static void rubyPoolEnter()
{
    int spins = 0;
    while (__sync_lock_test_and_set(&rubyPoolLock, 1))
        if (++spins >= 64) { sceKernelDelayThread(50); spins = 0; } /* no spin-forever (priorities) */
}
static void rubyPoolLeave() { __sync_lock_release(&rubyPoolLock); }
static bool rubyPoolGrow()
{
    if (rubyPoolCount >= (int)(sizeof(rubyPoolChunks) / sizeof(rubyPoolChunks[0])))
        return false;
    int uid = sceKernelAllocMemBlock("hardrpg_ruby_pages", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, kPoolChunk, NULL);
    if (uid < 0)
        return false;
    void *base = NULL;
    if (sceKernelGetMemBlockBase(uid, &base) < 0 || !base) {
        sceKernelFreeMemBlock(uid);
        return false;
    }
    const uintptr_t lo = (uintptr_t)base, hi = lo + kPoolChunk;
    rubyPoolChunks[rubyPoolCount].lo = lo;
    rubyPoolChunks[rubyPoolCount].hi = hi;
    ++rubyPoolCount;
    if (lo < rubyPoolLo) rubyPoolLo = lo;
    if (hi > rubyPoolHi) rubyPoolHi = hi;
    for (uintptr_t p = (lo + kRubyPage - 1) & ~(uintptr_t)(kRubyPage - 1); p + kRubyPage <= hi; p += kRubyPage) {
        *(void **)p = rubyPoolFree;
        rubyPoolFree = (void *)p;
    }
    return true;
}
static bool rubyPoolOwns(void *ptr)
{
    const uintptr_t p = (uintptr_t)ptr;
    if (p < rubyPoolLo || p >= rubyPoolHi)
        return false;
    for (int i = 0; i < rubyPoolCount; ++i)
        if (p >= rubyPoolChunks[i].lo && p < rubyPoolChunks[i].hi)
            return true;
    return false;
}
size_t __wrap_malloc_usable_size(void *ptr)
{
    if (const size_t size = ptr ? bigSize(ptr) : 0)
        return size;
    return __real_malloc_usable_size(ptr);
}
void __wrap_free(void *ptr)
{
    if (ptr && bigFree(ptr))
        return;
    if (ptr && rubyPoolOwns(ptr)) {
        rubyPoolEnter();
        *(void **)ptr = rubyPoolFree;
        rubyPoolFree = ptr;
        rubyPoolLeave();
        return;
    }
    __real_free(ptr);
}
/* Any game: once the C heap is mostly taken, further Ruby heap pages come from the kernel pool
 * too, while the kernel keeps a reserve for pixel blocks and vitaGL. A game whose event data
 * alone is over a million Ruby objects (Vitamin Quest 2ND, issue 51: a 27 MB CommonEvents.rvdata2)
 * otherwise fills the 112 MB heap at boot, and the first frame fails. Games with ordinary Ruby
 * heaps never reach the threshold, so their kernel memory stays with their pictures. */
static const size_t kHeapBusyBytes = 72u * 1024 * 1024;
static const size_t kKernelReserve = 24u * 1024 * 1024;
static bool rubyPoolOverflow()
{
    if (rubyPoolFree)
        return true; /* pages already taken from the kernel are reused first */
    /* mallinfo walks every free chunk of the heap: decide once per 32 pages (512 KB), not per page. */
    static int untilCheck = 0;
    static bool busy = false;
    if (--untilCheck <= 0) {
        untilCheck = 32;
        busy = (size_t)mallinfo().uordblks >= kHeapBusyBytes;
    }
    if (!busy)
        return false;
    SceKernelFreeMemorySizeInfo info;
    info.size = sizeof(info);
    return sceKernelGetFreeMemorySize(&info) == 0 && (size_t)info.size_user >= kKernelReserve + kPoolChunk;
}
extern "C" unsigned vitaRubyPoolChunks(void) { return (unsigned)rubyPoolCount; }
void *__wrap_memalign(size_t a, size_t n)
{
    if (a == kRubyPage && n == kRubyPage && (vitaEssentialsMemory || rubyPoolOverflow())) {
        rubyPoolEnter();
        if (!rubyPoolFree)
            rubyPoolGrow();
        void *page = rubyPoolFree;
        if (page)
            rubyPoolFree = *(void **)page;
        rubyPoolLeave();
        if (page)
            return page;
    }
    void *p = __real_memalign(a, n);
    if (!p && n && a <= 4096)
        p = bigAlloc(n);
    if (!p && n) vitaNoteFailedAlloc("memalign", n, __builtin_return_address(0));
    return p;
}
}

/* Every failed C++ allocation names its size and caller once in the
 * runtime log (issue 4: an uncaught std::bad_alloc closed BLACK SOULS II
 * with no report). The caller is an address in this executable; the
 * reference address lets it be matched to the ELF's symbols. Logging
 * is rare by construction: it only runs when the heap is already full. */
static void vitaNoteFailedNew(size_t size, void *caller)
{
    static unsigned logged = 0;
    if (logged >= 8)
        return;
    ++logged;
    char line[160];
    snprintf(line, sizeof(line),
             "C++ allocation failed: %u bytes, caller %p (reference vitaNoteFailedNew=%p)\n",
             (unsigned)size, caller, (void *)&vitaNoteFailedNew);
    fputs(line, stderr);
}

void *operator new(size_t size)
{
    if (size == 0)
        size = 1;
    if (void *p = malloc(size))
        return p;
    vitaNoteFailedNew(size, __builtin_return_address(0));
    throw std::bad_alloc();
}

void *operator new[](size_t size)
{
    if (size == 0)
        size = 1;
    if (void *p = malloc(size))
        return p;
    vitaNoteFailedNew(size, __builtin_return_address(0));
    throw std::bad_alloc();
}

void operator delete(void *p) noexcept { free(p); }
void operator delete[](void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }
void operator delete[](void *p, size_t) noexcept { free(p); }
