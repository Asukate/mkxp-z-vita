// Native Sprite_Character.prototype.update (stock RPG Maker MV 1.6).
//
// Each step of the stock update (base update, bitmap, frame, position,
// animation, balloon, other) is computed here from the plain fields only
// when every function that step would call is still the stock one at call
// time; otherwise the step's own JS method runs. Property writes go through
// normal JS assignment, so PIXI/Sprite setters behave exactly as before.
#include "mv_natives.h"
#include "mv_natives_util.h"

#include <cmath>
#include <initializer_list>

namespace mv_natives {
namespace {

using namespace util;

enum Fn {
    // Sprite / Sprite_Base (looked up on their prototypes or the sprite)
    SpriteUpdate, SpriteSetFrame, BaseUpdate, BaseUpdateVisibility, BaseUpdateAnimationSprites,
    BaseIsAnimationPlaying,
    // Sprite_Character
    ScUpdate, ScUpdateVisibility, ScUpdateBitmap, ScIsImageChanged, ScUpdateFrame,
    ScUpdateCharacterFrame, ScCharacterBlockX, ScCharacterBlockY, ScCharacterPatternX,
    ScCharacterPatternY, ScPatternWidth, ScPatternHeight, ScUpdateHalfBodySprites,
    ScUpdatePosition, ScUpdateAnimation, ScSetupAnimation, ScIsBalloonPlaying,
    ScUpdateBalloon, ScSetupBalloon, ScUpdateOther,
    // Game_CharacterBase
    CbIsTransparent, CbTileId, CbCharacterName, CbCharacterIndex, CbPattern, CbDirection,
    CbScreenX, CbScreenY, CbScreenZ, CbScrolledX, CbScrolledY, CbShiftY, CbJumpHeight,
    CbIsObjectCharacter, CbAnimationId, CbBalloonId, CbEndAnimation, CbEndBalloon,
    CbOpacity, CbBlendMode, CbBushDepth,
    // Game_Map
    MapTilesetId, MapTileWidth, MapTileHeight, MapAdjustX, MapAdjustY, MapIsLoopHorizontal,
    MapIsLoopVertical,
    FnCount
};

struct FnInfo { const char *key; const char *method; };
const FnInfo kFns[FnCount] = {
    {"Sprite.update", "update"}, {"Sprite.setFrame", "setFrame"},
    {"Sprite_Base.update", "update"}, {"Sprite_Base.updateVisibility", "updateVisibility"},
    {"Sprite_Base.updateAnimationSprites", "updateAnimationSprites"},
    {"Sprite_Base.isAnimationPlaying", "isAnimationPlaying"},
    {"Sprite_Character.update", "update"}, {"Sprite_Character.updateVisibility", "updateVisibility"},
    {"Sprite_Character.updateBitmap", "updateBitmap"}, {"Sprite_Character.isImageChanged", "isImageChanged"},
    {"Sprite_Character.updateFrame", "updateFrame"},
    {"Sprite_Character.updateCharacterFrame", "updateCharacterFrame"},
    {"Sprite_Character.characterBlockX", "characterBlockX"},
    {"Sprite_Character.characterBlockY", "characterBlockY"},
    {"Sprite_Character.characterPatternX", "characterPatternX"},
    {"Sprite_Character.characterPatternY", "characterPatternY"},
    {"Sprite_Character.patternWidth", "patternWidth"}, {"Sprite_Character.patternHeight", "patternHeight"},
    {"Sprite_Character.updateHalfBodySprites", "updateHalfBodySprites"},
    {"Sprite_Character.updatePosition", "updatePosition"},
    {"Sprite_Character.updateAnimation", "updateAnimation"},
    {"Sprite_Character.setupAnimation", "setupAnimation"},
    {"Sprite_Character.isBalloonPlaying", "isBalloonPlaying"},
    {"Sprite_Character.updateBalloon", "updateBalloon"}, {"Sprite_Character.setupBalloon", "setupBalloon"},
    {"Sprite_Character.updateOther", "updateOther"},
    {"Game_CharacterBase.isTransparent", "isTransparent"}, {"Game_CharacterBase.tileId", "tileId"},
    {"Game_CharacterBase.characterName", "characterName"},
    {"Game_CharacterBase.characterIndex", "characterIndex"}, {"Game_CharacterBase.pattern", "pattern"},
    {"Game_CharacterBase.direction", "direction"}, {"Game_CharacterBase.screenX", "screenX"},
    {"Game_CharacterBase.screenY", "screenY"}, {"Game_CharacterBase.screenZ", "screenZ"},
    {"Game_CharacterBase.scrolledX", "scrolledX"}, {"Game_CharacterBase.scrolledY", "scrolledY"},
    {"Game_CharacterBase.shiftY", "shiftY"}, {"Game_CharacterBase.jumpHeight", "jumpHeight"},
    {"Game_CharacterBase.isObjectCharacter", "isObjectCharacter"},
    {"Game_CharacterBase.animationId", "animationId"}, {"Game_CharacterBase.balloonId", "balloonId"},
    {"Game_CharacterBase.endAnimation", "endAnimation"}, {"Game_CharacterBase.endBalloon", "endBalloon"},
    {"Game_CharacterBase.opacity", "opacity"}, {"Game_CharacterBase.blendMode", "blendMode"},
    {"Game_CharacterBase.bushDepth", "bushDepth"},
    {"Game_Map.tilesetId", "tilesetId"}, {"Game_Map.tileWidth", "tileWidth"},
    {"Game_Map.tileHeight", "tileHeight"}, {"Game_Map.adjustX", "adjustX"},
    {"Game_Map.adjustY", "adjustY"}, {"Game_Map.isLoopHorizontal", "isLoopHorizontal"},
    {"Game_Map.isLoopVertical", "isLoopVertical"},
};

JSValue g_fn[FnCount];
JSAtom g_name[FnCount];
JSValue g_spriteProto = JS_UNDEFINED, g_baseProto = JS_UNDEFINED;
bool g_ready = false;

enum Step { StBase, StBitmap, StFrame, StPosition, StAnimation, StBalloon, StOther, StepCount };
const char *kStepNames[StepCount] = {"base", "bitmap", "frame", "position", "animation", "balloon", "other"};
uint32_t g_fast[StepCount], g_slow[StepCount];

struct Atoms {
    JSAtom character, children, length, visible, hiding, animationSprites, tileId, tilesetId,
        characterName, characterIndex, transparent, bushDepth, isBigCharacter, bitmap, width,
        height, pattern, direction, upperBody, lowerBody, refreshFrame, frame, x, y, z,
        gameMap, dataMap, scrollType, realX, realY, displayX, displayY, isObjectCharacter,
        jumpPeak, jumpCount, priorityType, animationId, animationPlaying, balloonSprite,
        balloonPlaying, balloonId, opacity, blendMode, opacityF, blendModeF, bushDepthF;
} A;

void initAtoms(JSContext *ctx) {
    struct { JSAtom *dst; const char *name; } t[] = {
        {&A.character, "_character"}, {&A.children, "children"}, {&A.length, "length"},
        {&A.visible, "visible"}, {&A.hiding, "_hiding"}, {&A.animationSprites, "_animationSprites"},
        {&A.tileId, "_tileId"}, {&A.tilesetId, "_tilesetId"}, {&A.characterName, "_characterName"},
        {&A.characterIndex, "_characterIndex"}, {&A.transparent, "_transparent"},
        {&A.bushDepth, "_bushDepth"}, {&A.isBigCharacter, "_isBigCharacter"}, {&A.bitmap, "bitmap"},
        {&A.width, "width"}, {&A.height, "height"}, {&A.pattern, "_pattern"},
        {&A.direction, "_direction"}, {&A.upperBody, "_upperBody"}, {&A.lowerBody, "_lowerBody"},
        {&A.refreshFrame, "_refreshFrame"}, {&A.frame, "_frame"}, {&A.x, "x"}, {&A.y, "y"},
        {&A.z, "z"}, {&A.gameMap, "$gameMap"}, {&A.dataMap, "$dataMap"},
        {&A.scrollType, "scrollType"}, {&A.realX, "_realX"}, {&A.realY, "_realY"},
        {&A.displayX, "_displayX"}, {&A.displayY, "_displayY"},
        {&A.isObjectCharacter, "_isObjectCharacter"}, {&A.jumpPeak, "_jumpPeak"},
        {&A.jumpCount, "_jumpCount"}, {&A.priorityType, "_priorityType"},
        {&A.animationId, "_animationId"}, {&A.animationPlaying, "_animationPlaying"},
        {&A.balloonSprite, "_balloonSprite"}, {&A.balloonPlaying, "_balloonPlaying"},
        {&A.balloonId, "_balloonId"}, {&A.opacity, "opacity"}, {&A.blendMode, "blendMode"},
        {&A.opacityF, "_opacity"}, {&A.blendModeF, "_blendMode"}, {&A.bushDepthF, "bushDepth"},
    };
    for (auto &e : t) *e.dst = JS_NewAtom(ctx, e.name);
    for (int i = 0; i < FnCount; ++i) {
        g_fn[i] = JS_UNDEFINED;
        g_name[i] = JS_NewAtom(ctx, kFns[i].method);
    }
    g_ready = true;
}

// 1 if obj's method for fn is the verified stock function, 0 if not, -1 exception.
inline int is(JSContext *ctx, JSValueConst obj, Fn fn) {
    return isStock(ctx, obj, g_name[fn], g_fn[fn]);
}

// All of fns stock on obj? 1/0/-1.
int allStock(JSContext *ctx, JSValueConst obj, std::initializer_list<Fn> fns) {
    for (Fn f : fns) {
        const int r = is(ctx, obj, f);
        if (r <= 0) return r;
    }
    return 1;
}

inline int callJs(JSContext *ctx, JSValueConst fn, JSValueConst self, int argc = 0, JSValueConst *argv = nullptr) {
    JSValue r = JS_Call(ctx, fn, self, argc, argv);
    if (JS_IsException(r)) return -1;
    JS_FreeValue(ctx, r);
    return 0;
}

inline int setNum(JSContext *ctx, JSValueConst obj, JSAtom a, double d) {
    return JS_SetProperty(ctx, obj, a, newNumber(ctx, d)) < 0 ? -1 : 0;
}

// Reads a numeric property; false when it is not a number (or throws: err set).
bool numProp(JSContext *ctx, JSValueConst obj, JSAtom a, double &out, bool &err) {
    Val v(ctx, get(ctx, obj, a));
    if (v.exc()) { err = true; return false; }
    return asDouble(v.v, out);
}

// ---- steps --------------------------------------------------------------------
// Each returns 0 on success, -1 on exception. fn is the sprite's own method
// for the step (already known to be stock), used for fallbacks.

// Sprite.prototype.update: this.children.forEach(c => c.update && c.update())
int spriteUpdate(JSContext *ctx, JSValueConst s) {
    Val children(ctx, get(ctx, s, A.children));
    if (children.exc()) return -1;
    double len;
    bool err = false;
    if (!numProp(ctx, children.v, A.length, len, err)) {
        if (err) return -1;
        Val f(ctx, get(ctx, g_spriteProto, g_name[SpriteUpdate]));
        return f.exc() ? -1 : callJs(ctx, f.v, s);
    }
    for (uint32_t i = 0; i < (uint32_t)len; ++i) {
        double cur;
        if (!numProp(ctx, children.v, A.length, cur, err)) return err ? -1 : 0;
        if (i >= cur) continue;                          // removed meanwhile: forEach skips it
        Val child(ctx, JS_GetPropertyUint32(ctx, children.v, i));
        if (child.exc()) return -1;
        Val upd(ctx, JS_GetPropertyStr(ctx, child.v, "update"));
        if (upd.exc()) return -1;
        if (JS_ToBool(ctx, upd.v) > 0 && callJs(ctx, upd.v, child.v) < 0) return -1;
    }
    return 0;
}

// Sprite_Base.prototype.update with Sprite_Character's updateVisibility.
int baseUpdate(JSContext *ctx, JSValueConst s, JSValueConst character) {
    {
        Val f(ctx, get(ctx, g_spriteProto, g_name[SpriteUpdate]));
        if (f.exc()) return -1;
        if (sameObject(f.v, g_fn[SpriteUpdate])) { if (spriteUpdate(ctx, s) < 0) return -1; }
        else if (callJs(ctx, f.v, s) < 0) return -1;
    }
    // this.updateVisibility()
    {
        Val f(ctx, get(ctx, s, g_name[ScUpdateVisibility]));
        if (f.exc()) return -1;
        int fast = sameObject(f.v, g_fn[ScUpdateVisibility]);
        if (fast) {
            Val bf(ctx, get(ctx, g_baseProto, g_name[BaseUpdateVisibility]));
            if (bf.exc()) return -1;
            fast = sameObject(bf.v, g_fn[BaseUpdateVisibility]);
            if (fast) { fast = is(ctx, character, CbIsTransparent); if (fast < 0) return -1; }
        }
        if (!fast) {
            if (callJs(ctx, f.v, s) < 0) return -1;
        } else {
            const int hiding = boolProp(ctx, s, A.hiding);
            if (hiding < 0) return -1;
            if (JS_SetProperty(ctx, s, A.visible, JS_NewBool(ctx, !hiding)) < 0) return -1;
            const int tr = boolProp(ctx, character, A.transparent);
            if (tr < 0) return -1;
            if (tr && JS_SetProperty(ctx, s, A.visible, JS_FALSE) < 0) return -1;
        }
    }
    // this.updateAnimationSprites(): nothing to do while the list is empty
    {
        Val f(ctx, get(ctx, s, g_name[BaseUpdateAnimationSprites]));
        if (f.exc()) return -1;
        if (sameObject(f.v, g_fn[BaseUpdateAnimationSprites])) {
            Val list(ctx, get(ctx, s, A.animationSprites));
            if (list.exc()) return -1;
            double n;
            bool err = false;
            if (numProp(ctx, list.v, A.length, n, err) && !(n > 0)) return 0;
            if (err) return -1;
        }
        return callJs(ctx, f.v, s);
    }
}

// Sprite_Character.prototype.updateBitmap: work only when the image changed.
int updateBitmap(JSContext *ctx, JSValueConst s, JSValueConst fn, JSValueConst ch, JSValueConst map, bool &fast) {
    int ok = is(ctx, s, ScIsImageChanged);
    if (ok > 0) ok = is(ctx, map, MapTilesetId);
    if (ok > 0) ok = allStock(ctx, ch, {CbTileId, CbCharacterName, CbCharacterIndex});
    if (ok < 0) return -1;
    fast = ok > 0;
    if (!fast) return callJs(ctx, fn, s);
    struct { JSValueConst obj; JSAtom field; } pairs[] = {
        {map, A.tilesetId}, {ch, A.tileId}, {ch, A.characterName}, {ch, A.characterIndex},
    };
    JSAtom mine[] = {A.tilesetId, A.tileId, A.characterName, A.characterIndex};
    for (int i = 0; i < 4; ++i) {
        Val a(ctx, get(ctx, s, mine[i]));
        if (a.exc()) return -1;
        Val b(ctx, get(ctx, pairs[i].obj, pairs[i].field));
        if (b.exc()) return -1;
        if (!JS_StrictEq(ctx, a.v, b.v)) return callJs(ctx, fn, s);   // changed: stock JS loads it
    }
    return 0;
}

// sprite.setFrame(x, y, w, h) with the stock early-out when nothing changed.
int setFrame(JSContext *ctx, JSValueConst s, double x, double y, double w, double h) {
    Val f(ctx, get(ctx, s, g_name[SpriteSetFrame]));
    if (f.exc()) return -1;
    if (sameObject(f.v, g_fn[SpriteSetFrame])) {
        if (JS_SetProperty(ctx, s, A.refreshFrame, JS_FALSE) < 0) return -1;
        Val frame(ctx, get(ctx, s, A.frame));
        if (frame.exc()) return -1;
        double fx, fy, fw, fh;
        bool err = false;
        const bool nums = numProp(ctx, frame.v, A.x, fx, err) && numProp(ctx, frame.v, A.y, fy, err) &&
                          numProp(ctx, frame.v, A.width, fw, err) && numProp(ctx, frame.v, A.height, fh, err);
        if (err) return -1;
        if (nums && fx == x && fy == y && fw == w && fh == h) return 0;   // x !== frame.x ... all false
    }
    JSValue args[4] = {newNumber(ctx, x), newNumber(ctx, y), newNumber(ctx, w), newNumber(ctx, h)};
    const int r = callJs(ctx, f.v, s, 4, args);
    for (JSValue &a : args) JS_FreeValue(ctx, a);
    return r;
}

// Sprite_Character.prototype.updateFrame for character sprites.
int updateFrame(JSContext *ctx, JSValueConst s, JSValueConst fn, JSValueConst ch, bool &fast) {
    fast = false;
    double tileId, bush;
    bool err = false;
    if (!numProp(ctx, s, A.tileId, tileId, err) || tileId > 0) return err ? -1 : callJs(ctx, fn, s);
    Val ucf(ctx, get(ctx, s, g_name[ScUpdateCharacterFrame]));
    if (ucf.exc()) return -1;
    int ok = sameObject(ucf.v, g_fn[ScUpdateCharacterFrame]);
    if (ok) ok = allStock(ctx, s, {ScPatternWidth, ScPatternHeight, ScCharacterBlockX, ScCharacterBlockY,
                                   ScCharacterPatternX, ScCharacterPatternY, ScUpdateHalfBodySprites});
    if (ok > 0) ok = allStock(ctx, ch, {CbCharacterIndex, CbPattern, CbDirection});
    if (ok < 0) return -1;
    // Bush depth (half-body sprites) and anything unusual take the JS path.
    if (ok && (!numProp(ctx, s, A.bushDepth, bush, err) || bush > 0)) ok = 0;
    if (err) return -1;
    if (!ok) return callJs(ctx, ucf.v, s);

    const int big = boolProp(ctx, s, A.isBigCharacter);
    if (big < 0) return -1;
    Val bitmap(ctx, get(ctx, s, A.bitmap));
    if (bitmap.exc()) return -1;
    double bw, bh, pattern, dir, index = 0;
    const bool nums = numProp(ctx, bitmap.v, A.width, bw, err) && numProp(ctx, bitmap.v, A.height, bh, err) &&
                      numProp(ctx, ch, A.pattern, pattern, err) && numProp(ctx, ch, A.direction, dir, err) &&
                      (big || numProp(ctx, ch, A.characterIndex, index, err));
    if (err) return -1;
    if (!nums) return callJs(ctx, ucf.v, s);

    const double pw = big ? bw / 3 : bw / 12;
    const double ph = big ? bh / 4 : bh / 8;
    const double blockX = big ? 0 : std::fmod(index, 4) * 3;
    const double blockY = big ? 0 : std::floor(index / 4) * 4;
    const double patternX = pattern < 3 ? pattern : 1;
    const double patternY = (dir - 2) / 2;
    const double sx = (blockX + patternX) * pw;
    const double sy = (blockY + patternY) * ph;
    // updateHalfBodySprites() with _bushDepth <= 0: hide existing halves
    const int halves = boolProp(ctx, s, A.upperBody);
    if (halves < 0) return -1;
    if (halves) {
        Val up(ctx, get(ctx, s, A.upperBody));
        Val low(ctx, get(ctx, s, A.lowerBody));
        if (up.exc() || low.exc()) return -1;
        if (JS_SetProperty(ctx, up.v, A.visible, JS_FALSE) < 0) return -1;
        if (JS_SetProperty(ctx, low.v, A.visible, JS_FALSE) < 0) return -1;
    }
    fast = true;
    return setFrame(ctx, s, sx, sy, pw, ph);
}

// Sprite_Character.prototype.updatePosition for non-looping maps.
int updatePosition(JSContext *ctx, JSValueConst s, JSValueConst fn, JSValueConst ch, JSValueConst map, bool &fast) {
    fast = false;
    int ok = allStock(ctx, ch, {CbScreenX, CbScreenY, CbScreenZ, CbScrolledX, CbScrolledY, CbShiftY,
                                CbJumpHeight, CbIsObjectCharacter});
    if (ok > 0) ok = allStock(ctx, map, {MapTileWidth, MapTileHeight, MapAdjustX, MapAdjustY,
                                         MapIsLoopHorizontal, MapIsLoopVertical});
    if (ok < 0) return -1;
    if (!ok) return callJs(ctx, fn, s);
    Val dataMap(ctx, global(ctx, A.dataMap));
    if (dataMap.exc()) return -1;
    double scroll = 0;
    bool err = false;
    if (numProp(ctx, dataMap.v, A.scrollType, scroll, err) && scroll >= 1 && scroll <= 3)
        return callJs(ctx, fn, s);                       // looping map
    if (err) return -1;
    double rx, ry, dx, dy, peak, count, prio;
    const bool nums = numProp(ctx, ch, A.realX, rx, err) && numProp(ctx, ch, A.realY, ry, err) &&
                      numProp(ctx, map, A.displayX, dx, err) && numProp(ctx, map, A.displayY, dy, err) &&
                      numProp(ctx, ch, A.jumpPeak, peak, err) && numProp(ctx, ch, A.jumpCount, count, err) &&
                      numProp(ctx, ch, A.priorityType, prio, err);
    if (err) return -1;
    if (!nums) return callJs(ctx, fn, s);
    const int object = boolProp(ctx, ch, A.isObjectCharacter);
    if (object < 0) return -1;
    const double tw = 48, th = 48;
    const double screenX = jsRound((rx - dx) * tw + tw / 2);
    const double jump = (peak * peak - std::pow(std::fabs(count - peak), 2)) / 2;
    const double screenY = jsRound((ry - dy) * th + th - (object ? 0 : 6) - jump);
    if (setNum(ctx, s, A.x, screenX) < 0) return -1;
    if (setNum(ctx, s, A.y, screenY) < 0) return -1;
    if (setNum(ctx, s, A.z, prio * 2 + 1) < 0) return -1;
    fast = true;
    return 0;
}

// Sprite_Character.prototype.updateAnimation with no animation to start.
int updateAnimation(JSContext *ctx, JSValueConst s, JSValueConst fn, JSValueConst ch, bool &fast) {
    fast = false;
    int ok = allStock(ctx, s, {ScSetupAnimation, BaseIsAnimationPlaying, ScIsBalloonPlaying});
    if (ok > 0) ok = allStock(ctx, ch, {CbAnimationId, CbEndAnimation, CbEndBalloon});
    if (ok < 0) return -1;
    double id;
    bool err = false;
    if (ok && (!numProp(ctx, ch, A.animationId, id, err) || id > 0)) ok = 0;
    if (err) return -1;
    if (!ok) return callJs(ctx, fn, s);
    Val list(ctx, get(ctx, s, A.animationSprites));
    if (list.exc()) return -1;
    double n;
    if (!numProp(ctx, list.v, A.length, n, err)) return err ? -1 : callJs(ctx, fn, s);
    if (!(n > 0) && JS_SetProperty(ctx, ch, A.animationPlaying, JS_FALSE) < 0) return -1;
    const int balloon = boolProp(ctx, s, A.balloonSprite);
    if (balloon < 0) return -1;
    if (!balloon && JS_SetProperty(ctx, ch, A.balloonPlaying, JS_FALSE) < 0) return -1;
    fast = true;
    return 0;
}

// Sprite_Character.prototype.updateBalloon: nothing to do without a balloon.
int updateBalloon(JSContext *ctx, JSValueConst s, JSValueConst fn, JSValueConst ch, bool &fast) {
    fast = false;
    int ok = is(ctx, s, ScSetupBalloon);
    if (ok > 0) ok = is(ctx, ch, CbBalloonId);
    if (ok < 0) return -1;
    double id;
    bool err = false;
    if (ok && (!numProp(ctx, ch, A.balloonId, id, err) || id > 0)) ok = 0;
    if (err) return -1;
    if (ok) {
        const int balloon = boolProp(ctx, s, A.balloonSprite);
        if (balloon < 0) return -1;
        if (balloon) ok = 0;
    }
    if (!ok) return callJs(ctx, fn, s);
    fast = true;
    return 0;
}

// Sprite_Character.prototype.updateOther
int updateOther(JSContext *ctx, JSValueConst s, JSValueConst fn, JSValueConst ch, bool &fast) {
    const int ok = allStock(ctx, ch, {CbOpacity, CbBlendMode, CbBushDepth});
    if (ok < 0) return -1;
    fast = ok > 0;
    if (!fast) return callJs(ctx, fn, s);
    JSAtom from[] = {A.opacityF, A.blendModeF, A.bushDepth};
    JSAtom to[] = {A.opacity, A.blendMode, A.bushDepth};
    for (int i = 0; i < 3; ++i) {
        JSValue v = get(ctx, ch, from[i]);
        if (JS_IsException(v)) return -1;
        if (JS_SetProperty(ctx, s, to[i], v) < 0) return -1;
    }
    return 0;
}

typedef int (*StepFn)(JSContext *, JSValueConst, JSValueConst, JSValueConst, JSValueConst, bool &);

// Native Sprite_Character.prototype.update
JSValue spriteCharacterUpdate(JSContext *ctx, JSValueConst s, int, JSValueConst *) {
    Val ch(ctx, get(ctx, s, A.character));
    if (ch.exc()) return JS_EXCEPTION;
    Val map(ctx, global(ctx, A.gameMap));
    if (map.exc()) return JS_EXCEPTION;
    const bool plain = JS_IsObject(ch.v) && JS_IsObject(map.v);

    // Sprite_Base.prototype.update.call(this)
    {
        Val f(ctx, get(ctx, g_baseProto, g_name[BaseUpdate]));
        if (f.exc()) return JS_EXCEPTION;
        const bool fast = plain && sameObject(f.v, g_fn[BaseUpdate]);
        (fast ? g_fast : g_slow)[StBase]++;
        if ((fast ? baseUpdate(ctx, s, ch.v) : callJs(ctx, f.v, s)) < 0) return JS_EXCEPTION;
    }

    struct { Fn fn; Step step; } steps[] = {
        {ScUpdateBitmap, StBitmap}, {ScUpdateFrame, StFrame}, {ScUpdatePosition, StPosition},
        {ScUpdateAnimation, StAnimation}, {ScUpdateBalloon, StBalloon}, {ScUpdateOther, StOther},
    };
    for (auto &st : steps) {
        Val f(ctx, get(ctx, s, g_name[st.fn]));
        if (f.exc()) return JS_EXCEPTION;
        bool fast = false;
        int r;
        if (!plain || !sameObject(f.v, g_fn[st.fn])) {
            r = callJs(ctx, f.v, s);
        } else {
            switch (st.step) {
            case StBitmap: r = updateBitmap(ctx, s, f.v, ch.v, map.v, fast); break;
            case StFrame: r = updateFrame(ctx, s, f.v, ch.v, fast); break;
            case StPosition: r = updatePosition(ctx, s, f.v, ch.v, map.v, fast); break;
            case StAnimation: r = updateAnimation(ctx, s, f.v, ch.v, fast); break;
            case StBalloon: r = updateBalloon(ctx, s, f.v, ch.v, fast); break;
            default: r = updateOther(ctx, s, f.v, ch.v, fast); break;
            }
        }
        (fast ? g_fast : g_slow)[st.step]++;
        if (r < 0) return JS_EXCEPTION;
    }
    return JS_UNDEFINED;
}

JSValue jsSpriteStats(JSContext *ctx, JSValueConst, int, JSValueConst *) {
    JSValue o = JS_NewObject(ctx);
    for (int i = 0; i < StepCount; ++i) {
        JSValue pair = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, pair, 0, JS_NewUint32(ctx, g_fast[i]));
        JS_SetPropertyUint32(ctx, pair, 1, JS_NewUint32(ctx, g_slow[i]));
        JS_SetPropertyStr(ctx, o, kStepNames[i], pair);
    }
    return o;
}

} // namespace

// stock: {"Sprite.update": fn|null, ..., spriteProto, baseProto}.
// Returns {update, stats} or undefined when Sprite_Character.update is not stock.
JSValue installSpriteNatives(JSContext *ctx, JSValueConst stock) {
    if (!g_ready) initAtoms(ctx);
    for (int i = 0; i < FnCount; ++i) {
        JS_FreeValue(ctx, g_fn[i]);
        JSValue v = JS_GetPropertyStr(ctx, stock, kFns[i].key);
        g_fn[i] = JS_IsFunction(ctx, v) ? v : (JS_FreeValue(ctx, v), JS_NULL);
    }
    JS_FreeValue(ctx, g_spriteProto);
    JS_FreeValue(ctx, g_baseProto);
    g_spriteProto = JS_GetPropertyStr(ctx, stock, "spriteProto");
    g_baseProto = JS_GetPropertyStr(ctx, stock, "baseProto");
    if (!JS_IsFunction(ctx, g_fn[ScUpdate]) || !JS_IsObject(g_spriteProto) || !JS_IsObject(g_baseProto))
        return JS_UNDEFINED;
    JSValue out = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, out, "update", JS_NewCFunction(ctx, spriteCharacterUpdate, "update", 0));
    JS_SetPropertyStr(ctx, out, "stats", JS_NewCFunction(ctx, jsSpriteStats, "stats", 0));
    return out;
}

} // namespace mv_natives
