#!/usr/bin/env python3
"""Persist failed GXM setup calls before vitaGL continues into viewport setup."""
from pathlib import Path
import sys
p=Path(sys.argv[1]);s=p.read_text()
if 'fh_scene_error_log' not in s:
 marker='static inline __attribute__((always_inline)) int setup_render_target('
 idx=s.index(marker)
 s=s[:idx]+'''// File-backed runtime diagnostics; failure-only so normal draws stay quiet.
extern void vita_log(const char *msg);
static void fh_scene_error_log(const char *op, int rc, int w, int h, void *target) {
    if (!rc) return;
    char message[192];
    snprintf(message, sizeof(message), "[gxm-failure] %s rc=0x%08x size=%dx%d target=%p\\n", op, (unsigned)rc, w, h, target);
    vita_log(message);
}

'''+s[idx:]
 old='return sceGxmCreateRenderTarget(&renderTargetParams, rt);'
 assert s.count(old)==1
 s=s.replace(old,'''int result = sceGxmCreateRenderTarget(&renderTargetParams, rt);
    fh_scene_error_log("CreateRenderTarget", result, w, h, *rt);
    return result;''',1)
 old='\t\t\tneeds_end_scene = (r == 0);'
 assert s.count(old)==2
 replacements=[old+'\n            fh_scene_error_log("BeginScene-display", r, DISPLAY_WIDTH, DISPLAY_HEIGHT, gxm_render_target);',old+'\n            fh_scene_error_log("BeginScene-fbo", r, active_write_fb->width, active_write_fb->height, active_write_fb->target);']
 parts=s.split(old);s=parts[0]+replacements[0]+parts[1]+replacements[1]+parts[2]
 p.write_text(s)
