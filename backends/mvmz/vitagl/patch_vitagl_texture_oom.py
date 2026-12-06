#!/usr/bin/env python3
"""Guard pinned vitaGL texture replacement copies on allocation failure.

Keep the previous texture and its descriptor intact. Do not free storage that
the GPU may still be sampling, and expose GL_OUT_OF_MEMORY to the caller.
"""
from pathlib import Path
import sys

GUARD = """\t\tif (!texture_data) {
\t\t\tSET_GL_ERROR(GL_OUT_OF_MEMORY)
\t\t}
"""


def insert_guard(path: Path, anchor: str) -> None:
    source = path.read_text()
    replacement = anchor + GUARD
    if source.count(replacement) == 1:
        print(f'{path.name}: already guarded')
        return
    if source.count(anchor) != 1:
        raise SystemExit(f'{path}: expected one allocation anchor')
    path.write_text(source.replace(anchor, replacement, 1))


def main() -> None:
    root = Path(sys.argv[1])
    insert_guard(root / 'textures.c',
                 '\t\tvoid *texture_data = gpu_alloc_mapped_for_gpu(size);\n')
    # The compressed-mipmap growth fallback has the same unchecked-copy bug.
    # Its indent differs; retain the same unconditional safety check even in
    # builds that disable ordinary GL argument validation.
    path = root / 'utils/gpu_utils.c'
    source = path.read_text()
    anchor = '\t\t\t\ttexture_data = gpu_alloc_mapped_for_gpu(tex_size);\n'
    replacement = anchor + GUARD.replace('\t\t', '\t\t\t\t')
    if replacement not in source:
        if source.count(anchor) != 1:
            raise SystemExit(f'{path}: expected one mip-growth allocation anchor')
        path.write_text(source.replace(anchor, replacement, 1))
    # Allocate new RGBA backing before retiring the previous texture. The
    # original helper silently left a dangling TEX_VALID object on failure.
    source = path.read_text()
    start = source.index('void gpu_alloc_texture(')
    end = source.index('\nvoid gpu_alloc_paletted_texture(', start)
    body = source[start:end]
    retirement = ('\t// If there\'s already a texture in passed texture object we first dealloc it\n'
                  '\tif (tex->status == TEX_VALID)\n\t\tgpu_free_texture_data(tex);\n\n')
    anchor = '\tvoid *texture_data = gpu_alloc_mapped_for_gpu(tex_size);\n'
    check = ('\tif (!texture_data) {\n\t\tSET_GL_ERROR(GL_OUT_OF_MEMORY)\n\t}\n'
             '\t// Retire old backing only after replacement allocation succeeds.\n'
             '\tif (tex->status == TEX_VALID)\n\t\tgpu_free_texture_data(tex);\n')
    if anchor + check not in body:
        if body.count(retirement) != 1 or body.count(anchor) != 1:
            raise SystemExit(f'{path}: unexpected RGBA allocation helper')
        changed = body.replace(retirement, '', 1).replace(anchor, anchor + check, 1)
        path.write_text(source[:start] + changed + source[end:])
    print('vitaGL texture replacement OOM guards verified')


if __name__ == '__main__':
    main()
