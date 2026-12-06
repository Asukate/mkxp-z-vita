# Vita runtime shaders

These Cg sources mirror the small shader set used by the Vita presentation and
GPU Canvas2D backends. They are compiled offline to PlayStation Vita GXP
programs so normal gameplay does not call the runtime Cg compiler.

The workflow downloads a pinned compiler executable ephemerally and uploads
only generated .gxp files as an Actions artifact. The compiler executable is
never added to this repository.

The runtime wraps those raw GXP programs in vitaGL's serialized shader-cache
format before `glShaderBinary()`. Vertex programs must include the matrix
uniform metadata for `wvp` (currently parameter index 2); omitting it makes
vitaGL treat the matrix as an ordinary vector array even when linking succeeds.
