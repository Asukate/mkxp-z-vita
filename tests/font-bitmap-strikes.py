#!/usr/bin/env python3
"""Fonts with embedded bitmap strikes draw like Windows, not as stripes (issue 41).

MS Gothic, MS Mincho and many other Japanese fonts carry ready-made 1-bit
glyphs for small sizes. FreeType returns those as they are, and the Vita text
renderer once read the 1-bit rows as 8-bit coverage: every letter came out as
diagonal stripes (and the read ran past the glyph). RGSS on Windows draws such
fonts smooth from their outlines at every size (RPG Maker VX Ace, Windows 11,
MS Gothic 12-24 px), so the renderer now ignores strikes when a font has
outlines, and converts them properly for a font that has nothing else.

Builds two free test fonts from assets/kosugi.ttf with a 1-bit strike at 16 px
for "A" (a known 9x12 pattern): one keeps its outlines, one is bitmap-only.
Compiles the production Vita TTF backend (src/vita_stubs.cpp) against host
SDL2/FreeType and checks:
  - with outlines, "A" at 16 px draws its smooth outline, as Windows does;
  - bitmap-only, "A" draws exactly the strike's pixels;
  - outlined text (Font.outline) still gets its outline from the stroker.
Extra fonts given as arguments (say msgothic.ttc copied from Windows) are drawn
at 12-24 px and must come out smooth; with --out DIR each line is saved as a
BMP to look at. Needs fontTools.
"""
import argparse
from pathlib import Path
import shlex
import subprocess
import tempfile

from fontTools import subset
from fontTools.ttLib import TTFont

ROOT = Path(__file__).resolve().parent.parent

# 9 x 12, rows of the strike glyph. 9 columns: bit-aligned rows cross bytes.
PATTERN = [
    "#........",
    "##.......",
    "###......",
    "####.....",
    "#####....",
    "######...",
    "#######..",
    "########.",
    "#########",
    "#.#.#.#.#",
    ".#.#.#.#.",
    "#...#...#",
]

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
static Uint8 alphaAt(SDL_Surface *s, int x, int y) {
 Uint32 px = *reinterpret_cast<Uint32 *>(static_cast<Uint8 *>(s->pixels) + y * s->pitch + x * 4);
 Uint8 r, g, b, a; SDL_GetRGBA(px, s->format, &r, &g, &b, &a); return a;
}
static bool openFace(TTF_Font &f, const char *path, long index, int size, int outline) {
 f = TTF_Font{}; f.ptsize = size; f.kerning = 1; f.outline = outline;
 if (FT_New_Face(vita_ttf_library, path, index, &f.face)) return false;
 FT_Set_Pixel_Sizes(f.face, 0, size); return true;
}
static void closeFace(TTF_Font &f) { vita_ttf_forget_glyphs(&f); FT_Done_Face(f.face); }
struct Ink { int on = 0, partial = 0, minx = 1 << 30, miny = 1 << 30; };
static Ink ink(SDL_Surface *s) {
 Ink k;
 for (int y = 0; y < s->h; ++y) for (int x = 0; x < s->w; ++x) {
  Uint8 a = alphaAt(s, x, y); if (!a) continue;
  k.on++; k.partial += a != 255; k.minx = std::min(k.minx, x); k.miny = std::min(k.miny, y);
 }
 return k;
}

int main(int argc, char **argv) {
 if (argc < 4 || !vita_ttf_ensure_library()) return 2;
 const char *test = argv[1], *bitmapOnly = argv[2], *outDir = argv[3];
 static const char *pattern[] = {PATTERN_ROWS};
 const int rows = sizeof pattern / sizeof *pattern, cols = (int)strlen(pattern[0]);

 TTF_Font f;
 if (!openFace(f, test, 0, 16, 0)) return 2;
 check(FT_HAS_FIXED_SIZES(f.face) && FT_IS_SCALABLE(f.face), "the test font carries outlines and a bitmap strike");
 SDL_Surface *smooth = vita_ttf_render(&f, "A", SDL_Color{255, 255, 255, 255});
 Ink ks = ink(smooth);
 check(ks.on > 20 && ks.partial > 0, "with outlines, the strike size draws the smooth outline, as Windows does");
 SDL_FreeSurface(smooth);
 closeFace(f);

 if (!openFace(f, bitmapOnly, 0, 16, 0)) return 2;
 check(FT_HAS_FIXED_SIZES(f.face) && !FT_IS_SCALABLE(f.face), "the bitmap-only font has no outlines");
 SDL_Surface *a = vita_ttf_render(&f, "A", SDL_Color{255, 255, 255, 255});
 if (!a) return 2;
 Ink k = ink(a);
 int mismatches = 0, expected = 0;
 for (int y = 0; y < rows; ++y) for (int x = 0; x < cols; ++x) {
  bool want = pattern[y][x] == '#'; expected += want;
  int sx = k.minx + x, sy = k.miny + y;
  bool got = sx < a->w && sy < a->h && alphaAt(a, sx, sy) == 255;
  mismatches += want != got;
 }
 check(k.partial == 0, "strike glyph uses only fully on/off pixels (partial=" + std::to_string(k.partial) + ")");
 check(k.on == expected && mismatches == 0,
       "strike glyph draws its exact 9x12 pattern (ink " + std::to_string(k.on) + "/" + std::to_string(expected) +
       ", mismatches " + std::to_string(mismatches) + ")");
 SDL_FreeSurface(a);
 closeFace(f);

 if (!openFace(f, test, 0, 16, 2)) return 2;
 SDL_Surface *o = vita_ttf_render(&f, "A", SDL_Color{255, 255, 255, 255});
 Ink ko = ink(o);
 check(ko.on > expected && ko.partial > 0, "outlined text strokes the outline glyph (ink " + std::to_string(ko.on) + ")");
 SDL_FreeSurface(o);
 closeFace(f);

 for (int i = 4; i < argc; ++i) {
  FT_Face probe;
  if (FT_New_Face(vita_ttf_library, argv[i], -1, &probe)) { check(false, std::string("open ") + argv[i]); continue; }
  long faces = probe->num_faces; FT_Done_Face(probe);
  for (long index = 0; index < faces; ++index) for (int size : {12, 16, 20, 22, 24}) {
   if (!openFace(f, argv[i], index, size, 0)) continue;
   bool strike = false;
   for (int s = 0; s < f.face->num_fixed_sizes; ++s) strike |= f.face->available_sizes[s].y_ppem >> 6 == size;
   const char *text = "\xe3\x81\x82\xe3\x81\x84\xe3\x81\x86 \xe6\xbc\xa2\xe5\xad\x97 Hello 123";  /* あいう 漢字 */
   SDL_Surface *s = vita_ttf_render(&f, text, SDL_Color{255, 255, 255, 255});
   Ink kt = s ? ink(s) : Ink{};
   char what[256];
   snprintf(what, sizeof what, "%s face %ld (%s) %d px: %s, ink %d partial %d", argv[i], index,
            f.face->family_name, size, strike ? "has a strike" : "no strike", kt.on, kt.partial);
   check(s && kt.on > 50 && kt.partial > 0, std::string(what) + " -> smooth");
   if (s && *outDir) {
    char path[512]; snprintf(path, sizeof path, "%s/face%ld-%02d.bmp", outDir, index, size);
    SDL_SaveBMP(s, path);
   }
   if (s) SDL_FreeSurface(s);
   closeFace(f);
  }
 }
 for (VitaTtfBlob &blob : vita_ttf_blobs) free(blob.data);
 printf(failures ? "FAILED (%d)\n" : "all passed\n", failures);
 return failures ? 1 : 0;
}
'''


def strike_xml(glyph_id):
    rows, cols = len(PATTERN), len(PATTERN[0])
    bits = "".join("1" if c == "#" else "0" for row in PATTERN for c in row)
    bits += "0" * (-len(bits) % 8)
    data = bytes(int(bits[i:i + 8], 2) for i in range(0, len(bits), 8)).hex()
    line = """<sbitLineMetrics direction="{d}"><ascender value="14"/><descender value="-2"/>
      <widthMax value="16"/><caretSlopeNumerator value="{n}"/><caretSlopeDenominator value="{m}"/>
      <caretOffset value="0"/><minOriginSB value="0"/><minAdvanceSB value="0"/>
      <maxBeforeBL value="14"/><minAfterBL value="-2"/><pad1 value="0"/><pad2 value="0"/></sbitLineMetrics>"""
    eblc = f"""<EBLC><header version="2.0"/><strike index="0"><bitmapSizeTable>
      {line.format(d="hori", n=1, m=0)}{line.format(d="vert", n=0, m=1)}
      <colorRef value="0"/><startGlyphIndex value="{glyph_id}"/><endGlyphIndex value="{glyph_id}"/>
      <ppemX value="16"/><ppemY value="16"/><bitDepth value="1"/><flags value="1"/></bitmapSizeTable>
      <eblc_index_sub_table_2 imageFormat="5" firstGlyphIndex="{glyph_id}" lastGlyphIndex="{glyph_id}">
        <imageSize value="{len(data) // 2}"/>
        <BigGlyphMetrics><height value="{rows}"/><width value="{cols}"/><horiBearingX value="1"/>
          <horiBearingY value="12"/><horiAdvance value="12"/><vertBearingX value="0"/>
          <vertBearingY value="0"/><vertAdvance value="16"/></BigGlyphMetrics>
        <glyphLoc id="{glyph_id}" name="A"/>
      </eblc_index_sub_table_2></strike></EBLC>"""
    ebdt = f"""<EBDT><header version="2.0"/><strikedata index="0">
      <ebdt_bitmap_format_5 name="A"><rawimagedata>{data}</rawimagedata></ebdt_bitmap_format_5>
      </strikedata></EBDT>"""
    return eblc, ebdt


def build_font(path, bitmap_only=False):
    font = TTFont(ROOT / "assets/kosugi.ttf")
    options = subset.Options()
    options.notdef_outline = True
    sub = subset.Subsetter(options)
    sub.populate(text="AB")
    sub.subset(font)
    eblc, ebdt = strike_xml(font.getGlyphID("A"))
    # EBDT first: EBLC compiles against its glyph offsets.
    for xml in (ebdt, eblc):
        holder = Path(path).with_suffix(".ttx")
        holder.write_text('<?xml version="1.0" encoding="UTF-8"?><ttFont>' + xml + "</ttFont>")
        font.importXML(holder)
    if bitmap_only:
        for tag in ("glyf", "loca", "fpgm", "prep", "cvt ", "gasp"):
            if tag in font:
                del font[tag]
        font["maxp"].tableVersion = 0x00005000
    font.save(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("fonts", nargs="*", type=Path, help="extra fonts to draw (e.g. msgothic.ttc)")
    parser.add_argument("--out", type=Path, help="save the extra fonts' text as BMPs here")
    args = parser.parse_args()
    source = (ROOT / "src/vita_stubs.cpp").read_text()
    backend = source[source.index("struct TTF_Font\n"):source.index("/* =================================================================\n * pixman")]
    rows = ",".join(f'"{row}"' for row in PATTERN)
    flags = shlex.split(subprocess.check_output(["pkg-config", "--cflags", "--libs", "sdl2", "freetype2"], text=True))
    with tempfile.TemporaryDirectory(prefix="hardrpg-font-strikes-") as name:
        work = Path(name)
        test_font = work / "strike.ttf"
        build_font(test_font)
        bitmap_font = work / "bitmap-only.ttf"
        build_font(bitmap_font, bitmap_only=True)
        cpp = work / "strikes.cpp"
        cpp.write_text(PREAMBLE + backend + CHECKS.replace("PATTERN_ROWS", rows))
        exe = work / "strikes"
        subprocess.run(["c++", "-std=c++17", "-O1", "-g", "-fsanitize=address,undefined", str(cpp), *flags,
                        "-o", str(exe)], check=True)
        if args.out:
            args.out.mkdir(parents=True, exist_ok=True)
        return subprocess.run([str(exe), str(test_font), str(bitmap_font),
                               str(args.out.resolve()) if args.out else "",
                               *(str(f.resolve()) for f in args.fonts)]).returncode


if __name__ == "__main__":
    raise SystemExit(main())
