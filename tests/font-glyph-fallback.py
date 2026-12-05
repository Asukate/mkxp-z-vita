#!/usr/bin/env python3
"""Characters a font lacks come from the bundled CJK font, not as boxes.

On Windows, Japanese text in a Latin-only font, or in the default face when a
game names a font that is not installed, is drawn with a linked Japanese font.
HardRPG's default faces are Latin-only, so such text came out as boxes. The
Vita text renderer now takes each missing character from font-cjk.ttf
(WenQuanYi Micro Hei, assets/wqymicrohei.ttf, already in every package).

Compiles the production Vita TTF backend (src/vita_stubs.cpp) against host
SDL2/FreeType and checks, with Liberation Sans (assets/liberation.ttf) as the
requested font:
  - "あ漢" draws the fallback font's glyphs (same ink as drawing them with it);
  - those characters are full width (one em), like Windows' linked font;
  - Latin text is untouched, and mixed text keeps Latin widths;
  - after the font changes size, the fallback follows the new size;
  - without a fallback file, nothing crashes and the old boxes remain.
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent

PREAMBLE = r'''
#include <SDL.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_STROKER_H
#include FT_TRUETYPE_TABLES_H
#include FT_TRUETYPE_TAGS_H
#include FT_ADVANCES_H
#include FT_BITMAP_H
#include FT_SIZES_H
#include <algorithm>
#include <vector>
#include <list>
#include <new>
#include <string>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#define TTF_STYLE_NORMAL 0
#define TTF_STYLE_BOLD 1
#define TTF_STYLE_ITALIC 2
struct TTF_Font;
extern "C" TTF_Font *TTF_OpenFontRW(SDL_RWops *, int, int);
struct FrameProfile { enum {TtfMeasure,TtfRaster}; struct Scope {explicit Scope(int){}}; };
static void vitaDiagLog(const char *, const char *, ...) {}
static bool vitaDiagTextProfileEnabled() {return false;}
static uint64_t sceKernelGetSystemTimeWide() {return 0;}
'''

CHECKS = r'''
static int failures = 0;
static void check(bool ok, const std::string &what) { printf("%s: %s\n", ok ? "ok" : "FAIL", what.c_str()); failures += !ok; }
static int inkOf(TTF_Font *f, const char *text) {
 SDL_Surface *s = vita_ttf_render(f, text, SDL_Color{255, 255, 255, 255});
 if (!s) return -1;
 long sum = 0;
 for (int y = 0; y < s->h; ++y) for (int x = 0; x < s->w; ++x) {
  Uint32 px = *reinterpret_cast<Uint32 *>(static_cast<Uint8 *>(s->pixels) + y * s->pitch + x * 4);
  Uint8 r, g, b, a; SDL_GetRGBA(px, s->format, &r, &g, &b, &a); sum += a;
 }
 SDL_FreeSurface(s);
 return (int)(sum / 255);
}
static TTF_Font *open(const char *path, int size) {
 return TTF_OpenFontRW(SDL_RWFromFile(path, "rb"), 1, size);
}
static int width(TTF_Font *f, const char *text) { return vita_ttf_text_width(f, vita_ttf_decode_utf8(text)); }

int main(int argc, char **argv) {
 if (argc != 4 || !vita_ttf_ensure_library()) return 2;
 const char *latin = argv[1], *cjk = argv[2];
 const bool haveFallback = std::string(argv[3]) == "with";
 const char *kana = "\xe3\x81\x82\xe6\xbc\xa2";  /* あ漢 */
 TTF_Font *f = open(latin, 20), *ref = open(cjk, 20);
 if (!f || !ref) return 2;
 const int got = inkOf(f, kana), want = inkOf(ref, kana);
 if (!haveFallback) {
  check(got > 0 && got != want, "without font-cjk.ttf the missing characters stay boxes, no crash (ink " + std::to_string(got) + ")");
 } else {
  check(got == want, "\xe3\x81\x82\xe6\xbc\xa2 in Liberation Sans draws the CJK font's glyphs (ink " + std::to_string(got) + " vs " + std::to_string(want) + ")");
  check(width(f, "\xe3\x81\x82") >= 19 && width(f, "\xe3\x81\x82") <= 21, "a kana is full width at 20 px (" + std::to_string(width(f, "\xe3\x81\x82")) + ")");
  const int latinW = width(f, "Hello"), mixedW = width(f, "Hello\xe3\x81\x82");
  check(mixedW - latinW >= 19 && mixedW - latinW <= 21, "mixed text keeps Latin widths and adds one em (" + std::to_string(latinW) + " -> " + std::to_string(mixedW) + ")");
  TTF_Font *plain = open(latin, 20);
  check(inkOf(f, "Hello") == inkOf(plain, "Hello"), "Latin text is untouched");
  TTF_CloseFont(plain);
  TTF_SetFontSize(f, 30);
  check(width(f, "\xe3\x81\x82") >= 29 && width(f, "\xe3\x81\x82") <= 31, "after a resize to 30 px the fallback follows (" + std::to_string(width(f, "\xe3\x81\x82")) + ")");
 }
 TTF_CloseFont(f); TTF_CloseFont(ref);
 for (VitaTtfBlob &blob : vita_ttf_blobs) free(blob.data);
 printf(failures ? "FAILED (%d)\n" : "all passed\n", failures);
 return failures ? 1 : 0;
}
'''


def main():
    source = (ROOT / "src/vita_stubs.cpp").read_text()
    backend = source[source.index("struct TTF_Font\n"):source.index("/* =================================================================\n * pixman")]
    flags = shlex.split(subprocess.check_output(["pkg-config", "--cflags", "--libs", "sdl2", "freetype2"], text=True))
    latin, cjk = ROOT / "assets/liberation.ttf", ROOT / "assets/wqymicrohei.ttf"
    with tempfile.TemporaryDirectory(prefix="hardrpg-glyph-fallback-") as name:
        cpp = Path(name, "fallback.cpp")
        cpp.write_text(PREAMBLE + backend + CHECKS)
        exe = Path(name, "fallback")
        subprocess.run(["c++", "-std=c++17", "-O1", "-g", "-fsanitize=address,undefined", str(cpp), *flags,
                        "-o", str(exe)], check=True)
        code = 0
        for mode, path in (("with", cjk), ("without", Path(name, "missing.ttf"))):
            env = dict(os.environ, HARDRPG_CJK_FALLBACK_FONT=str(path))
            print(f"-- {mode} font-cjk.ttf", flush=True)
            code |= subprocess.run([str(exe), str(latin), str(cjk), mode], env=env).returncode
        return code


if __name__ == "__main__":
    raise SystemExit(main())
