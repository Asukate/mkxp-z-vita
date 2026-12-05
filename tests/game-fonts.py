#!/usr/bin/env python3
"""A game's own Fonts/ folder serves collections and Japanese font names (issue 41).

The scan once took only .ttf/.otf files and registered one name per file, so a
game shipping a .ttc, or asking for the Japanese name of its font, fell back to
the default face (a player had to copy the game's fonts to the HardRPG fonts
folder to make it start). Builds a Fonts/ folder with a stand-in msgothic.ttc
(face 0 "MS Gothic" / "ＭＳ ゴシック", face 1 "MS PGothic" / "ＭＳ Ｐゴシック") and a
regular + bold "UmePlus Gothic", feeds each file to the production
SharedFontState::registerGameFontFaces (src/display/font.cpp) through an SDL
RWops as FileSystem does, and opens the chosen face with the production Vita
TTF_OpenFontIndexRW (src/vita_stubs.cpp). Needs fontTools, SDL2 and freetype2.
"""
from pathlib import Path
import importlib.util
import os
import shlex
import subprocess
import tempfile

from fontTools.ttLib.ttCollection import TTCollection

ROOT = Path(__file__).resolve().parent.parent
FONT = (ROOT / "src/display/font.cpp").read_text()


def load(name, file):
    spec = importlib.util.spec_from_file_location(name, ROOT / "tests" / file)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


ff = load("font_fallback", "font-fallback.py")
uf = load("user_fonts", "user-fonts.py")

STATE = r'''
struct Subs {
 std::map<std::string, std::string> m;
 bool contains(const std::string &k) const { return m.count(k) != 0; }
 std::string operator[](const std::string &k) const { return m.at(k); }
};
struct SharedFontStatePrivate {
 Subs subs; std::map<std::string, FontSet> sets;
 struct UserFont { std::string path; long index = 0; bool regular = false; };
 std::unordered_map<std::string, UserFont> userFonts;
};
struct SharedFontState {
 SharedFontStatePrivate *p;
 bool fontPresent(std::string family, bool withFallbackPack = true) const;
 bool registerGameFontFaces(SDL_RWops &ops, const std::string &filename);
};
'''

CHECKS = r'''
extern "C" TTF_Font *TTF_OpenFontIndexRW(SDL_RWops *src, int freesrc, int ptsize, long index);
static int failures = 0;
static void check(bool ok, const std::string &what) { printf("%s: %s\n", ok ? "ok" : "FAIL", what.c_str()); failures += !ok; }
static bool scan(SharedFontState &sfs, const std::string &path) {
 SDL_RWops *ops = SDL_RWFromFile(path.c_str(), "rb");
 if (!ops) return false;
 bool ok = sfs.registerGameFontFaces(*ops, path);
 SDL_RWclose(ops);
 return ok;
}
static std::string opened(SharedFontStatePrivate &p, const char *family) {
 auto it = p.sets.find(family);
 if (it == p.sets.end() || it->second->empty()) return "<not registered>";
 TTF_Font *f = TTF_OpenFontIndexRW(SDL_RWFromFile(it->second->c_str(), "rb"), 1, 0, it->second.faceIndex());
 if (!f) return "<open failed>";
 std::string name = f->face->family_name;
 vita_ttf_forget_glyphs(f); FT_Done_Face(f->face); delete f;
 return name;
}

int main(int argc, char **argv) {
 if (argc != 2 || !vita_ttf_ensure_library()) return 2;
 std::string dir = argv[1];
 SharedFontStatePrivate priv; SharedFontState sfs{&priv};
 check(scan(sfs, dir + "/msgothic.ttc"), "a .ttc collection registers");
 check(scan(sfs, dir + "/a-umeplus-bold.ttf") && scan(sfs, dir + "/z-umeplus.ttf"), "plain .ttf files register");
 check(!scan(sfs, dir + "/notes.txt"), "a file that is not a font registers nothing");

 const char *jpGothic = "\xef\xbc\xad\xef\xbc\xb3 \xe3\x82\xb4\xe3\x82\xb7\xe3\x83\x83\xe3\x82\xaf";
 const char *jpPGothic = "\xef\xbc\xad\xef\xbc\xb3 \xef\xbc\xb0\xe3\x82\xb4\xe3\x82\xb7\xe3\x83\x83\xe3\x82\xaf";
 check(priv.sets.count("ms gothic") && priv.sets["ms gothic"].faceIndex() == 0, "MS Gothic = face 0 of msgothic.ttc");
 check(priv.sets.count("ms pgothic") && priv.sets["ms pgothic"].faceIndex() == 1, "MS PGothic = face 1 of the same file");
 check(sfs.fontPresent(jpGothic) && sfs.fontPresent(jpPGothic), "Font.exist? answers the Japanese names too");
 check(opened(priv, "ms gothic") == "MS Gothic", "MS Gothic opens face 0 (got " + opened(priv, "ms gothic") + ")");
 check(opened(priv, "ms pgothic") == "MS PGothic", "MS PGothic opens face 1 (got " + opened(priv, "ms pgothic") + ")");
 check(opened(priv, jpPGothic) == "MS PGothic", "\xef\xbc\xad\xef\xbc\xb3 \xef\xbc\xb0\xe3\x82\xb4\xe3\x82\xb7\xe3\x83\x83\xe3\x82\xaf opens face 1 too");
 check(priv.sets["umeplus gothic"]->find("z-umeplus.ttf") != std::string::npos, "the regular face wins over the bold one");
 std::string out;
 pickExistingFontName({"No Such Font", jpGothic}, out, sfs, false);
 check(out == jpGothic, "a game's name list picks its own font by the Japanese name");
 for (VitaTtfBlob &blob : vita_ttf_blobs) free(blob.data);
 printf(failures ? "FAILED (%d)\n" : "all passed\n", failures);
 return failures ? 1 : 0;
}
'''


def main():
    stubs = (ROOT / "src/vita_stubs.cpp").read_text()
    backend = stubs[stubs.index("struct TTF_Font\n"):stubs.index("/* =================================================================\n * pixman")]
    parts = [
        ff.block(FONT, "struct FontSet\n", ";"),
        STATE,
        ff.block(FONT, "static std::string decodeSfntName("),
        ff.block(FONT, "static const char *builtinFallbackFor("),
        ff.block(FONT, "static bool bundledFallbackPackAvailable()"),
        ff.block(FONT, "static bool isRegularStyle("),
        ff.block(FONT, "static unsigned long rwopsStreamRead("),
        "static void rwopsStreamClose(FT_Stream) {}\n",
        ff.block(FONT, "bool SharedFontState::registerGameFontFaces("),
        ff.block(FONT, "bool SharedFontState::fontPresent("),
        ff.block(FONT, "static bool pickExistingFontName("),
    ]
    host = {k: v for k, v in os.environ.items() if not k.startswith("PKG_CONFIG_")}
    flags = shlex.split(subprocess.check_output(["pkg-config", "--cflags", "--libs", "sdl2", "freetype2"], text=True, env=host))
    with tempfile.TemporaryDirectory(prefix="hardrpg-game-fonts-") as name:
        fonts = Path(name, "Fonts")
        fonts.mkdir()
        collection = TTCollection()
        collection.fonts = [uf.renamed(ROOT / "assets/kosugi.ttf", "MS Gothic", "ＭＳ ゴシック"),
                            uf.renamed(ROOT / "assets/liberation.ttf", "MS PGothic", "ＭＳ Ｐゴシック")]
        collection.save(fonts / "msgothic.ttc")
        uf.renamed(ROOT / "assets/liberation.ttf", "UmePlus Gothic", style="Bold").save(fonts / "a-umeplus-bold.ttf")
        uf.renamed(ROOT / "assets/liberation.ttf", "UmePlus Gothic").save(fonts / "z-umeplus.ttf")
        (fonts / "notes.txt").write_text("not a font\n")
        cpp = Path(name, "check.cpp")
        cpp.write_text(ff.PREAMBLE + uf.EXTRA + backend + "".join(parts) + CHECKS)
        exe = Path(name, "check")
        subprocess.run(["c++", "-std=gnu++17", "-O1", "-g", "-D__vita__", "-fsanitize=address,undefined",
                        str(cpp), *flags, "-o", str(exe)], check=True)
        return subprocess.run([str(exe), str(fonts)]).returncode


if __name__ == "__main__":
    raise SystemExit(main())
