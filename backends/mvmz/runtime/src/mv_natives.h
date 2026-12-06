#pragma once

#include "quickjs.h"

// Native C versions of hot stock RPG Maker MV methods.
//
// install() only defines the global __mvNatives object. The JS installer
// (mv_natives.js), run after the game's plugins are loaded, compares each
// game function's source with stock MV and swaps in the native only for
// groups that are unchanged. Every native re-checks at call time that the
// helpers it inlines (e.g. Game_Switches.prototype.value) are still the
// stock functions, and otherwise calls the original JS function, so plugin
// overrides keep their exact behavior. Game files are not touched.
namespace mv_natives {

typedef void (*LogFn)(const char *msg);

void install(JSContext *ctx, LogFn log);

// Internal: native Sprite_Character.update (mv_sprite_natives.cpp).
JSValue installSpriteNatives(JSContext *ctx, JSValueConst stock);
// Internal: native Game_Interpreter loop (mv_interp_natives.cpp).
JSValue installInterpNatives(JSContext *ctx, JSValueConst stock);
// Internal: $gameSwitches/$gameVariables reads for the known implementations
// (stock or the Olivia_MetaControls native). Switch: 1/0, -1 exception,
// 2 unknown implementation. Variable: 1 done (out set), 0 unknown, -1 exception.
int nativeSwitchValue(JSContext *ctx, JSValueConst switches, JSValueConst id);
int nativeVariableValue(JSContext *ctx, JSValueConst vars, JSValueConst id, JSValue &out);

} // namespace mv_natives
