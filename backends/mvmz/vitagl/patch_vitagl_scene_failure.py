#!/usr/bin/env python3
"""Propagate failed GXM scene setup instead of drawing through a null target.
Apply after the pinned scene-reentrancy and failure-logging patches.
"""
from pathlib import Path
import sys
root=Path(sys.argv[1]);p=root/'gxm.c';s=p.read_text()
if 'GLboolean scene_reset(void)' in s: raise SystemExit('already applied')
s=s.replace('void scene_reset(void)', 'GLboolean scene_reset(void)',1)
s=s.replace('if (fh_scene_reset_in_progress)\n\t\treturn;', 'if (fh_scene_reset_in_progress)\n\t\treturn GL_FALSE;',1)
# All failures leave a retryable state, and skip viewport/scissor/drawing.
failure='''
            if (r != 0) {
                vgl_error = r == SCE_GXM_ERROR_OUT_OF_MEMORY ? GL_OUT_OF_MEMORY : GL_INVALID_OPERATION;
                needs_scene_reset = GL_TRUE;
                fh_scene_reset_in_progress = GL_FALSE;
                return GL_FALSE;
            }'''
lines=s.splitlines(True)
for i,line in enumerate(lines):
 if 'fh_scene_error_log("BeginScene-' in line:
  lines[i]=line+failure+'\n'
s=''.join(lines)
old='int r = setup_render_target(&active_write_fb->target, active_write_fb->width, active_write_fb->height, MAX_SCENES_PER_FRAME);'
assert s.count(old)==1;s=s.replace(old,old+failure,1)
old='\t\tupdate_scissor_test();\n\t}\n}'
assert s.count(old)==1;s=s.replace(old,'\t\tupdate_scissor_test();\n\t}\n\treturn GL_TRUE;\n}',1)
p.write_text(s)
p=root/'shared.h';s=p.read_text();assert 'void scene_reset(void);' in s;p.write_text(s.replace('void scene_reset(void);','GLboolean scene_reset(void);'))
# These GL APIs return void. Do not issue any GXM draw/state commands on failure.
for name in ['draw.c','framebuffers.c','misc.c','ffp.c','buffers.c']:
 p=root/name;s=p.read_text();assert 'scene_reset();' in s
 p.write_text(s.replace('scene_reset();','if (!scene_reset()) return;'))
