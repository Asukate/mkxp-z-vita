# vitaShaRK compatibility copy

This directory contains vitaShaRK v1.5 source with the upstream
`shark_init_simple()` behavior backported from later vitaShaRK releases.

Reason: VitaSDK 2026.08 currently packages vitaShaRK v1.5, while Vita3K-safe
initialization requires avoiding SceShaccCgExt extension hooks before vitaGL
creates its immediate GXM context.

Upstream: https://github.com/Rinnegatamante/vitaShaRK
Base tag: v.1.5
License: LGPL-3.0-or-later (see LICENSE)
