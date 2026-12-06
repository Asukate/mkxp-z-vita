#!/usr/bin/env python3
"""Let the caller choose RAM-first placement for the next textures.

vitaGL puts every texture in VRAM (CDRAM) first, in the order they are made.
An MV map loads its pictures (character sheets, tilesets) before it creates
the canvases it draws into every frame (game screen, light mask, tilemap
layers), so those canvases land in slower RAM or the game heap. The GPU then
draws into slow memory every frame.

vglHrpgTexturesPreferRam(GL_TRUE) makes glTexImage2D allocate in the order
RAM, SLOW, BUDGET, VRAM, game heap (vitaGL's own CPU order) until it is set
back to GL_FALSE, so the backend can keep VRAM for canvases it draws into.
"""
from __future__ import annotations

import argparse
from pathlib import Path

# Inside gpu_alloc_texture only (the YUV helper has the same line). Other
# patches (texture_oom) edit this function too, so anchor on the line alone.
ALLOC_OLD = "\tvoid *texture_data = gpu_alloc_mapped_for_gpu(tex_size);\n"
ALLOC_NEW = ("\t// HardRPG: pictures may ask for RAM first (vglHrpgTexturesPreferRam).\n"
             "\tvoid *texture_data = vgl_hrpg_tex_prefer_ram ? gpu_alloc_mapped_for_cpu(tex_size) : gpu_alloc_mapped_for_gpu(tex_size);\n")


def patch_alloc(path: Path) -> None:
    text = path.read_text()
    start = text.index("void gpu_alloc_texture(")
    end = text.index("\n}\n", start)
    body = text[start:end]
    if body.count(ALLOC_NEW) == 1:
        return
    if body.count(ALLOC_OLD) != 1:
        raise SystemExit(f"{path}: expected 1 RGBA allocation in gpu_alloc_texture, found {body.count(ALLOC_OLD)}")
    path.write_text(text[:start] + body.replace(ALLOC_OLD, ALLOC_NEW) + text[end:])


FLAG_OLD = "GLboolean use_extra_mem = GL_TRUE;"
FLAG_NEW = (FLAG_OLD + "\n// HardRPG: RAM-first texture placement while set (see vglHrpgTexturesPreferRam).\n"
            "GLboolean vgl_hrpg_tex_prefer_ram = GL_FALSE;\n"
            "void vglHrpgTexturesPreferRam(GLboolean prefer) { vgl_hrpg_tex_prefer_ram = prefer; }")

EXTERN_OLD = "extern GLboolean use_extra_mem;"
EXTERN_NEW = EXTERN_OLD + "\nextern GLboolean vgl_hrpg_tex_prefer_ram; // HardRPG"

API_OLD = "void vglUseExtraMem(GLboolean usage);"
API_NEW = API_OLD + "\n\n// HardRPG: while GL_TRUE, new textures go to RAM first and VRAM last.\nvoid vglHrpgTexturesPreferRam(GLboolean prefer);"


def patch(path: Path, old: str, new: str) -> None:
    text = path.read_text()
    if text.count(new) == 1:
        return
    if text.count(old) != 1:
        raise SystemExit(f"{path}: expected 1 of {old[:60]!r}, found {text.count(old)}")
    path.write_text(text.replace(old, new))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="vitaGL source directory")
    src = parser.parse_args().source
    patch(src / "utils/gpu_utils.c", FLAG_OLD, FLAG_NEW)
    patch_alloc(src / "utils/gpu_utils.c")
    patch(src / "shared.h", EXTERN_OLD, EXTERN_NEW)
    patch(src / "vitaGL.h", API_OLD, API_NEW)
    print("vitaGL: texture RAM preference patched")


if __name__ == "__main__":
    main()
