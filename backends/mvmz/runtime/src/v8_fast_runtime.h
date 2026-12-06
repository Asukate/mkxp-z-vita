#pragma once
// Direct-V8 fast bindings, native Pixi 4/5 scene-graph renderer, and native
// MV/MZ tilemap painters. Compiled only when JS_ENGINE=V8.

#include <cstdint>
#include "quickjs.h"

namespace v8_fast_runtime {

void install(JSContext *ctx,
             JSClassID canvasClassId,
             JSClassID contextClassId,
             JSClassID imageClassId,
             JSValueConst canvasProto,
             JSValueConst contextProto,
             JSValueConst performanceObj);

void resetTilemapCaches();
void setLastHwFrameUs(uint64_t us);

} // namespace v8_fast_runtime
