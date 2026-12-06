#!/usr/bin/env python3
"""Harden pinned vitaGL GPU bookkeeping.

The pinned vitaGL revision uses small fixed-size framebuffer/render-target GC
pools and had a scene-reset reentrancy bug. This helper keeps the known-good
pin, enlarges and guards those pools, and applies the scene state repair
(patch_vitagl_scene_reentrancy.py).
"""

from __future__ import annotations

import argparse
import pathlib
import subprocess
import sys

SHARED_OLD = "#define FRAME_PURGE_RENDERTARGETS_LIST_SIZE 128 // Number of rendertargets a single frame can hold\n#define FRAME_PURGE_FREQ 4 // Frequency in frames for garbage collection\n#define BUFFERS_NUM 256 // Maximum amount of framebuffers objects usable"
SHARED_NEW = "#define FRAME_PURGE_RENDERTARGETS_LIST_SIZE 512 // F&H Canvas burst: guarded render-target GC capacity\n#define FRAME_PURGE_FREQ 4 // Frequency in frames for garbage collection\n#define BUFFERS_NUM 512 // F&H Canvas burst: framebuffer bookkeeping capacity"

MACRO_SHARED_OLD = "#define _mark_rt_as_dirty(x) frame_rt_purge_list[frame_purge_idx][frame_rt_purge_idx++] = x"
MACRO_SHARED_NEW = "#define _mark_rt_as_dirty(x) do { \\\n\tif (frame_rt_purge_idx < FRAME_PURGE_RENDERTARGETS_LIST_SIZE) \\\n\t\tframe_rt_purge_list[frame_purge_idx][frame_rt_purge_idx++] = (x); \\\n\telse \\\n\t\tvgl_log(\"[fh-vitagl] render-target GC overflow\\n\"); \\\n} while (0)"

MACRO_PLAIN_OLD = "#define mark_rt_as_dirty(x) frame_rt_purge_list[frame_purge_idx][frame_rt_purge_idx++] = x"
MACRO_PLAIN_NEW = "#define mark_rt_as_dirty(x) do { \\\n\tif (frame_rt_purge_idx < FRAME_PURGE_RENDERTARGETS_LIST_SIZE) \\\n\t\tframe_rt_purge_list[frame_purge_idx][frame_rt_purge_idx++] = (x); \\\n\telse \\\n\t\tvgl_log(\"[fh-vitagl] render-target GC overflow\\n\"); \\\n} while (0)"

GEN_OLD = """inline __attribute__((always_inline)) void glGenFramebuffers(GLsizei n, GLuint *ids) {
\tTHREAD_SAFE()

\tint i, j = 0;
#ifndef SKIP_ERROR_HANDLING
\tif (n < 0) {
\t\tSET_GL_ERROR(GL_INVALID_VALUE)
\t}
#endif
\tfor (i = 0; i < BUFFERS_NUM; i++) {
\t\tif (!framebuffers[i].active) {
\t\t\tids[j++] = (GLuint)&framebuffers[i];
\t\t\tframebuffers[i].active = GL_TRUE;
\t\t\tframebuffers[i].is_depth_hidden = GL_FALSE;
\t\t\tframebuffers[i].depthbuffer_ptr = NULL;
\t\t\tframebuffers[i].target = NULL;
\t\t\tframebuffers[i].tex = NULL;
\t\t}
\t\tif (j >= n)
\t\t\tbreak;
\t}
}"""
GEN_NEW = """inline __attribute__((always_inline)) void glGenFramebuffers(GLsizei n, GLuint *ids) {
\tTHREAD_SAFE()

\tint i, j = 0;
#ifndef SKIP_ERROR_HANDLING
\tif (n < 0) {
\t\tSET_GL_ERROR(GL_INVALID_VALUE)
\t}
#endif
\tfor (i = 0; i < n; i++)
\t\tids[i] = 0;
\tfor (i = 0; i < BUFFERS_NUM; i++) {
\t\tif (!framebuffers[i].active) {
\t\t\tids[j++] = (GLuint)&framebuffers[i];
\t\t\tframebuffers[i].active = GL_TRUE;
\t\t\tframebuffers[i].is_depth_hidden = GL_FALSE;
\t\t\tframebuffers[i].depthbuffer_ptr = NULL;
\t\t\tframebuffers[i].target = NULL;
\t\t\tframebuffers[i].tex = NULL;
\t\t}
\t\tif (j >= n)
\t\t\tbreak;
\t}
\tif (j < n)
\t\tvgl_log(\"[fh-vitagl] framebuffer pool exhausted requested=%d allocated=%d limit=%d\\n\", n, j, BUFFERS_NUM);
}"""


def replace_exact(path: pathlib.Path, old: str, new: str, label: str) -> None:
    text = path.read_text()
    old_count = text.count(old)
    new_count = text.count(new)
    if old_count == 0 and new_count == 1:
        print(f"{label}: already applied")
        return
    if old_count != 1 or new_count != 0:
        raise SystemExit(f"{label}: unexpected source old={old_count} new={new_count}")
    path.write_text(text.replace(old, new, 1))
    check = path.read_text()
    if check.count(old) != 0 or check.count(new) != 1:
        raise SystemExit(f"{label}: post-patch verification failed")
    print(f"{label}: patched")


def main() -> int:
    parser = argparse.ArgumentParser(description="Patch pinned vitaGL resource bookkeeping")
    parser.add_argument("root", type=pathlib.Path)
    args = parser.parse_args()
    root = args.root
    shared = root / "source" / "shared.h"
    mem = root / "source" / "utils" / "mem_utils.h"
    fb = root / "source" / "framebuffers.c"
    gxm = root / "source" / "gxm.c"
    for p in (shared, mem, fb, gxm):
        if not p.is_file():
            raise SystemExit(f"missing pinned vitaGL source: {p}")

    replace_exact(shared, SHARED_OLD, SHARED_NEW, "pool capacities")
    replace_exact(mem, MACRO_SHARED_OLD, MACRO_SHARED_NEW, "shared RT GC guard")
    replace_exact(mem, MACRO_PLAIN_OLD, MACRO_PLAIN_NEW, "plain RT GC guard")
    replace_exact(fb, GEN_OLD, GEN_NEW, "framebuffer allocation guard")

    statefix = pathlib.Path(__file__).with_name("patch_vitagl_scene_reentrancy.py")
    if not statefix.is_file():
        raise SystemExit(f"missing checked-in scene reentrancy patch: {statefix}")
    subprocess.run([sys.executable, str(statefix), str(gxm)], check=True)
    fixed = gxm.read_text()
    if "fh_scene_reset_in_progress" not in fixed:
        raise SystemExit("scene reentrancy guard did not patch gxm.c")
    if fixed.count("needs_end_scene = (r == 0);") != 2:
        raise SystemExit("BeginScene active-state transitions were not patched exactly twice")
    print("scene reentrancy/state fix: patched")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
