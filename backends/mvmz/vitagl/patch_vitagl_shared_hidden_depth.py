#!/usr/bin/env python3
"""Share one hidden depth buffer between all vitaGL framebuffers.

vitaGL gives every framebuffer without a depth attachment its own hidden
depth surface (4 bytes per pixel, in VRAM) so scissor tests work. The canvas
backend keeps up to 12 framebuffers, most of them screen sized, so these
hidden surfaces cost as much VRAM as the canvases themselves and nothing
accounts for them (F&H: ~45 MB of VRAM besides canvas textures at the title).

Scenes run one after another on the GPU and the hidden surface is never
loaded or stored, so one surface, grown to the largest framebuffer seen, can
serve every framebuffer. A framebuffer using it is marked is_depth_hidden == 2
and re-reads the shared surface at each scene start, so growing it never
leaves a framebuffer pointing at the old block (that block is freed through
the normal 4-frame purge list). The places that free a framebuffer's own
hidden surface skip the shared one.
"""
from __future__ import annotations

import argparse
from pathlib import Path

GXM_OLD = """\t\t\tif (!active_write_fb->depthbuffer_ptr) {
\t\t\t\tinit_depth_stencil_buffer(active_write_fb->width, active_write_fb->height, &active_write_fb->depthbuffer, GL_FALSE);
\t\t\t\tactive_write_fb->depthbuffer_ptr = &active_write_fb->depthbuffer;
\t\t\t\tactive_write_fb->is_depth_hidden = GL_TRUE;
\t\t\t}"""

GXM_NEW = """\t\t\t// HardRPG: one shared hidden depth surface for all framebuffers.
\t\t\tif (!active_write_fb->depthbuffer_ptr || active_write_fb->is_depth_hidden == 2) {
\t\t\t\tif (vgl_shared_hidden_depth(active_write_fb->width, active_write_fb->height, &active_write_fb->depthbuffer)) {
\t\t\t\t\tactive_write_fb->depthbuffer_ptr = &active_write_fb->depthbuffer;
\t\t\t\t\tactive_write_fb->is_depth_hidden = 2;
\t\t\t\t} else if (!active_write_fb->depthbuffer_ptr) {
\t\t\t\t\tinit_depth_stencil_buffer(active_write_fb->width, active_write_fb->height, &active_write_fb->depthbuffer, GL_FALSE);
\t\t\t\t\tactive_write_fb->depthbuffer_ptr = &active_write_fb->depthbuffer;
\t\t\t\t\tactive_write_fb->is_depth_hidden = GL_TRUE;
\t\t\t\t}
\t\t\t}"""

FUNC_ANCHOR = "void init_depth_stencil_buffer(uint32_t w, uint32_t h, SceGxmDepthStencilSurface *surface, GLboolean has_stencil) {"

FUNC = """// HardRPG: shared hidden depth surface (see patch_vitagl_shared_hidden_depth.py).
static void *vgl_shared_depth_data = NULL;
static uint32_t vgl_shared_depth_w = 0, vgl_shared_depth_h = 0;
GLboolean vgl_shared_hidden_depth(uint32_t w, uint32_t h, SceGxmDepthStencilSurface *surface) {
	if (msaa_mode != SCE_GXM_MULTISAMPLE_NONE)
		return GL_FALSE;
	uint32_t aw = VGL_ALIGN(w, SCE_GXM_TILE_SIZEX);
	uint32_t ah = VGL_ALIGN(h, SCE_GXM_TILE_SIZEY);
	if (!vgl_shared_depth_data || aw > vgl_shared_depth_w || ah > vgl_shared_depth_h) {
		uint32_t nw = aw > vgl_shared_depth_w ? aw : vgl_shared_depth_w;
		uint32_t nh = ah > vgl_shared_depth_h ? ah : vgl_shared_depth_h;
		void *data = gpu_alloc_mapped_aligned_for_gpu(SCE_GXM_DEPTHSTENCIL_SURFACE_ALIGNMENT, 4 * nw * nh);
		if (!data)
			return GL_FALSE;
		if (vgl_shared_depth_data)
			mark_as_dirty(vgl_shared_depth_data);
		vgl_shared_depth_data = data;
		vgl_shared_depth_w = nw;
		vgl_shared_depth_h = nh;
	}
	vglDepthStencilSurfaceInit(surface, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32M,
		SCE_GXM_DEPTH_STENCIL_SURFACE_LINEAR, vgl_shared_depth_w,
		vgl_shared_depth_data, NULL);
	return GL_TRUE;
}

"""

DECL_ANCHOR = "void init_depth_stencil_buffer(uint32_t w, uint32_t h, SceGxmDepthStencilSurface *surface, GLboolean has_stencil); // Creates depth and stencil surfaces"
DECL = DECL_ANCHOR + "\nGLboolean vgl_shared_hidden_depth(uint32_t w, uint32_t h, SceGxmDepthStencilSurface *surface); // HardRPG: shared hidden depth"

FREE_OLD = "mark_as_dirty(fb->depthbuffer_ptr->depthData);"
FREE_NEW = "if (fb->is_depth_hidden != 2) mark_as_dirty(fb->depthbuffer_ptr->depthData);"


def patch(path: Path, pairs) -> None:
    text = path.read_text()
    for old, new, count in pairs:
        if text.count(new) == count and (old not in text or old in new):
            continue
        found = text.count(old)
        if found != count:
            raise SystemExit(f"{path}: expected {count} of {old[:60]!r}, found {found}")
        text = text.replace(old, new)
    path.write_text(text)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="vitaGL source directory")
    src = parser.parse_args().source
    patch(src / "shared.h", [(DECL_ANCHOR, DECL, 1)])
    patch(src / "gxm.c", [(GXM_OLD, GXM_NEW, 1), (FUNC_ANCHOR, FUNC + FUNC_ANCHOR, 1)])
    patch(src / "framebuffers.c", [(FREE_OLD, FREE_NEW, 5)])
    patch(src / "textures.c", [(FREE_OLD, FREE_NEW, 1)])
    print("vitaGL: shared hidden depth surface patched")


if __name__ == "__main__":
    main()
