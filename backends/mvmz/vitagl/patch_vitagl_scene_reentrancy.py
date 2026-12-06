#!/usr/bin/env python3
"""Fix pinned vitaGL scene_reset reentrancy exposed by F&H Map029.

The deterministic Map074 -> Map029 route proved this sequence on frame 47:

  BeginScene succeeds -> EndScene succeeds -> EndScene is called again

The second End happens while scene_reset() is allocating the next framebuffer.
vitaGL's GPU allocator falls back to glFinish() under memory pressure;
glFinish() recursively calls scene_reset(), while needs_end_scene still says the
already-ended scene is active.  The nested reset therefore issues a duplicate
sceGxmEndScene and Vita3K returns SCE_GXM_ERROR_WITHIN_SCENE.

Keep scene state truthful and make allocator fallback reentrancy-safe:

* clear needs_end_scene immediately after ending a scene;
* set needs_end_scene only after a successful BeginScene;
* guard scene_reset() while it is constructing the next scene; and
* let a reentrant glFinish() perform only sceGxmFinish(), not another reset.

The patch is assertion-heavy and targets the exact pinned vitaGL source used by
FHvita after the existing FBO scenes-per-frame patch.  It is idempotent.
"""

from __future__ import annotations

import pathlib
import sys

STATE_OLD = """static GLboolean needs_end_scene = GL_FALSE; // Flag for gxm end scene requirement at scene reset
static GLboolean needs_scene_reset = GL_TRUE; // Flag for when a scene reset is required"""
STATE_NEW = """static GLboolean needs_end_scene = GL_FALSE; // Flag for gxm end scene requirement at scene reset
static GLboolean needs_scene_reset = GL_TRUE; // F&H: reset-required scene state
// F&H: allocator fallback can call glFinish() while scene_reset() is building
// the next FBO.  Do not recursively enter scene_reset() from that path.
static GLboolean fh_scene_reset_in_progress = GL_FALSE;"""

RESET_HEAD_OLD = """void scene_reset(void) {
\tif (in_use_framebuffer != active_write_fb || needs_scene_reset || dirty_framebuffer || dirty_query) {
\t\tdirty_framebuffer = GL_FALSE;"""
RESET_HEAD_NEW = """void scene_reset(void) {
\tif (fh_scene_reset_in_progress)
\t\treturn;
\tif (in_use_framebuffer != active_write_fb || needs_scene_reset || dirty_framebuffer || dirty_query) {
\t\tfh_scene_reset_in_progress = GL_TRUE;
\t\tdirty_framebuffer = GL_FALSE;"""

END_STATE_OLD = """\t\tif (needs_end_scene) {
\t\t\tscene_end();
\t\t} else {
\t\t\tif (legacy_pool_size) {
\t\t\t\tlegacy_pool = (float *)gpu_alloc_mapped_temp(legacy_pool_size);
\t\t\t\tlegacy_pool_ptr = legacy_pool;
#ifndef SKIP_ERROR_HANDLING
\t\t\t\tlegacy_pool_end = (float *)((uint8_t *)legacy_pool + legacy_pool_size);
#endif
\t\t\t}
\t\t\tneeds_end_scene = GL_TRUE;
\t\t}"""
END_STATE_NEW = """\t\tif (needs_end_scene) {
\t\t\tscene_end();
\t\t\tneeds_end_scene = GL_FALSE;
\t\t} else {
\t\t\tif (legacy_pool_size) {
\t\t\t\tlegacy_pool = (float *)gpu_alloc_mapped_temp(legacy_pool_size);
\t\t\t\tlegacy_pool_ptr = legacy_pool;
#ifndef SKIP_ERROR_HANDLING
\t\t\t\tlegacy_pool_end = (float *)((uint8_t *)legacy_pool + legacy_pool_size);
#endif
\t\t\t}
\t\t}"""

DISPLAY_OLD = """\t\t\tint r = sceGxmBeginScene(gxm_context, 0, gxm_render_target,
\t\t\t\tNULL, NULL,
\t\t\t\tgxm_sync_objects[gxm_back_buffer_index],
\t\t\t\t&gxm_color_surfaces[gxm_back_buffer_index],
\t\t\t\t&gxm_depth_stencil_surface);
#ifdef LOG_ERRORS"""
DISPLAY_NEW = """\t\t\tint r = sceGxmBeginScene(gxm_context, 0, gxm_render_target,
\t\t\t\tNULL, NULL,
\t\t\t\tgxm_sync_objects[gxm_back_buffer_index],
\t\t\t\t&gxm_color_surfaces[gxm_back_buffer_index],
\t\t\t\t&gxm_depth_stencil_surface);
\t\t\tneeds_end_scene = (r == 0);
#ifdef LOG_ERRORS"""

FBO_OLD = """\t\t\t\t\t&active_write_fb->colorbuffer,
\t\t\t\t\tactive_write_fb->depthbuffer_ptr);
#ifdef LOG_ERRORS"""
FBO_NEW = """\t\t\t\t\t&active_write_fb->colorbuffer,
\t\t\t\t\tactive_write_fb->depthbuffer_ptr);
\t\t\tneeds_end_scene = (r == 0);
#ifdef LOG_ERRORS"""

RESET_TAIL_OLD = """#endif
\t}
\t
\tif (dirty_scissor_state) {
\t\tupdate_scissor_test();
\t}
}"""
RESET_TAIL_NEW = """#endif
\t\tfh_scene_reset_in_progress = GL_FALSE;
\t}
\t
\tif (dirty_scissor_state) {
\t\tupdate_scissor_test();
\t}
}"""

FINISH_OLD = """void glFinish(void) {
\tTHREAD_SAFE()

\t// Waiting for GPU to finish drawing jobs
\tdirty_framebuffer = GL_TRUE;
\tscene_reset();
\tsceGxmFinish(gxm_context);
}"""
FINISH_NEW = """void glFinish(void) {
\tTHREAD_SAFE()

\t// Waiting for GPU to finish drawing jobs.  GPU allocation fallback can
\t// reach here while scene_reset() is between EndScene and BeginScene; in
\t// that case the outer reset already owns scene state and only the GPU wait
\t// is required.
\tif (!fh_scene_reset_in_progress) {
\t\tdirty_framebuffer = GL_TRUE;
\t\tscene_reset();
\t}
\tsceGxmFinish(gxm_context);
}"""


def replace_exact(path: pathlib.Path, old: str, new: str, label: str) -> None:
    text = path.read_text()
    old_count = text.count(old)
    new_count = text.count(new)
    if old_count == 0 and new_count == 1:
        print(f"{label}: already applied")
        return
    if old_count != 1 or new_count != 0:
        raise SystemExit(
            f"{label}: unexpected pinned vitaGL source old={old_count} new={new_count}"
        )
    path.write_text(text.replace(old, new, 1))
    check = path.read_text()
    if check.count(old) != 0 or check.count(new) != 1:
        raise SystemExit(f"{label}: post-patch verification failed")
    print(f"{label}: patched")


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} /path/to/vitaGL/source/gxm.c", file=sys.stderr)
        return 2
    path = pathlib.Path(sys.argv[1])
    if not path.is_file():
        raise SystemExit(f"missing pinned vitaGL source: {path}")

    replace_exact(path, STATE_OLD, STATE_NEW, "scene-reset reentrancy state")
    replace_exact(path, RESET_HEAD_OLD, RESET_HEAD_NEW, "scene-reset reentrancy guard")
    replace_exact(path, END_STATE_OLD, END_STATE_NEW, "scene active-state end transition")
    replace_exact(path, DISPLAY_OLD, DISPLAY_NEW, "display BeginScene active-state transition")
    replace_exact(path, FBO_OLD, FBO_NEW, "FBO BeginScene active-state transition")
    replace_exact(path, RESET_TAIL_OLD, RESET_TAIL_NEW, "scene-reset guard release")
    replace_exact(path, FINISH_OLD, FINISH_NEW, "glFinish reentrancy guard")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
