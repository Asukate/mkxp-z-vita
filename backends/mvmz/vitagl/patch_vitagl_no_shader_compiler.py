#!/usr/bin/env python3
"""Never start vitaGL's runtime shader compiler: every shader the MV/MZ
runtime uses is precompiled to GXP (runtime/shaders/bin)."""
import sys
from pathlib import Path

p = Path(sys.argv[1])
s = p.read_text()
old = 'if (start_shader_compiler()) {'
assert s.count(old) == 1, 'start_shader_compiler call not found'
p.write_text(s.replace(old, 'if (GL_FALSE && start_shader_compiler()) {', 1))
