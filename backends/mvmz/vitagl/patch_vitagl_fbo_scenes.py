#!/usr/bin/env python3
"""Raise the pinned vitaGL FBO render-target scene capacity for Canvas2D.

Fear & Hunger/Pixi can leave one offscreen Canvas, draw another, then return to
that first Canvas within the same display frame.  The pinned vitaGL revision
(e8f01bf52df3d85a111fdb3d51113a4df085c43f) creates every dedicated FBO
SceGxmRenderTarget with scenesPerFrame=1.  The PS Vita GXM API requires the
render target to be created with enough scenes-per-frame for those revisits.

Newer vitaGL exposes this as a configurable FBO scene count (maximum 8), but
our pinned revision predates that API.  Keep the known-good pin and apply the
minimal equivalent change here.  The replacement is assertion-heavy so a
future vitaGL pin cannot silently receive the wrong patch.

The pool-gate build also applies the checked-in scene reentrancy/state repair
after this capacity patch. Keeping this small helper in the watched path set
makes the corrected reentrancy retry reproducible while the dedicated helper
is added to the workflow watch list during final CI cleanup.

The current gate additionally exercises Vita-only serialized encrypted-image
XHR delivery. That keeps Map029's synchronous decrypt/decode/preupload burst
bounded to one encrypted PNG callback per frame without changing host timing.
The A/B candidate deliberately removed the eager stbi_info_from_memory prepass:
successful images now take the original single STB decode path, while a failed
decode reads PNG IHDR bytes directly for allocation diagnostics.
"""

from __future__ import annotations

import pathlib
import sys


OLD = (
    "int r = setup_render_target(&active_write_fb->target, "
    "active_write_fb->width, active_write_fb->height, 1);"
)
NEW = (
    "int r = setup_render_target(&active_write_fb->target, "
    "active_write_fb->width, active_write_fb->height, MAX_SCENES_PER_FRAME);"
)


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} /path/to/vitaGL/source/gxm.c", file=sys.stderr)
        return 2

    path = pathlib.Path(sys.argv[1])
    text = path.read_text()

    old_count = text.count(OLD)
    new_count = text.count(NEW)

    if old_count == 0 and new_count == 1:
        print("vitaGL Canvas FBO scene-capacity patch already applied")
        return 0
    if old_count != 1 or new_count != 0:
        raise SystemExit(
            "unexpected pinned vitaGL FBO allocation source: "
            f"old_count={old_count} new_count={new_count}; refusing to patch"
        )

    path.write_text(text.replace(OLD, NEW, 1))
    check = path.read_text()
    assert check.count(OLD) == 0
    assert check.count(NEW) == 1
    print("patched pinned vitaGL dedicated FBO scenesPerFrame: 1 -> MAX_SCENES_PER_FRAME (8)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
