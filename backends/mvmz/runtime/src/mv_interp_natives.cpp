// Native Game_Interpreter.prototype.update loop and Game_Interpreter.requestImages
// (stock RPG Maker MV 1.6).
//
// The loop does the stock wait/child/scene/freeze checks and command dispatch
// in C. Each command still goes through this['command' + code]; the stock
// handlers for conditional branches (111), else (411) and skipBranch run
// natively, every other handler runs as JS. Every helper is identity-checked
// at call time and runs as JS when a plugin replaced it.
#include "mv_natives.h"
#include "mv_natives_util.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <initializer_list>

namespace mv_natives {
namespace {

using namespace util;

enum Fn {
    Update, IsRunning, UpdateChild, UpdateWait, UpdateWaitCount, UpdateWaitMode, ExecuteCommand,
    CurrentCommand, CheckFreeze, SkipBranch, Command111, Command411, RequestImages,
    IsSceneChanging, SelfSwitchesValue, GabWaitMode, FnCount
};
const char *kKeys[FnCount] = {
    "Game_Interpreter.prototype.update", "Game_Interpreter.prototype.isRunning",
    "Game_Interpreter.prototype.updateChild", "Game_Interpreter.prototype.updateWait",
    "Game_Interpreter.prototype.updateWaitCount", "Game_Interpreter.prototype.updateWaitMode",
    "Game_Interpreter.prototype.executeCommand", "Game_Interpreter.prototype.currentCommand",
    "Game_Interpreter.prototype.checkFreeze", "Game_Interpreter.prototype.skipBranch",
    "Game_Interpreter.prototype.command111", "Game_Interpreter.prototype.command411",
    "Game_Interpreter.requestImages", "SceneManager.isSceneChanging",
    "Game_SelfSwitches.prototype.value", "gabWaitMode",
};
const char *kMethods[FnCount] = {
    "update", "isRunning", "updateChild", "updateWait", "updateWaitCount", "updateWaitMode",
    "executeCommand", "currentCommand", "checkFreeze", "skipBranch", "command111", "command411",
    "requestImages", "isSceneChanging", "value", "updateWaitMode",
};

JSValue g_fn[FnCount];
JSAtom g_name[FnCount];
JSValue g_gabHolder = JS_UNDEFINED;     // Yanfly.Gab (YEP_GabWindow), when verified
JSAtom g_gabInnerKey = JS_ATOM_NULL;    // Game_Interpreter_updateWaitMode
JSValue g_nativeRequestImages = JS_UNDEFINED;
bool g_ready = false;

const int kCodeAtoms = 1000;
JSAtom g_command[kCodeAtoms];           // "command0" .. "command999"

struct Stats { uint32_t loops, cmds, native111, native411, js, reqLists, reqCmds, reqForwarded; } g_st;

struct Atoms {
    JSAtom list, index, childInterpreter, waitCount, waitMode, exiting, nextScene, sceneManager,
        graphics, frameCount, frameCountF, freezeChecker, parameters, indent, code, params,
        indentF, terminate, branch, gameSwitches, gameVariables, gameSelfSwitches, data, eventId,
        mapId, gameInterpreter, dataCommonEvents, contains, push, length, listPlain;
} A;

void initAtoms(JSContext *ctx) {
    struct { JSAtom *dst; const char *name; } t[] = {
        {&A.list, "_list"}, {&A.index, "_index"}, {&A.childInterpreter, "_childInterpreter"},
        {&A.waitCount, "_waitCount"}, {&A.waitMode, "_waitMode"}, {&A.exiting, "_exiting"},
        {&A.nextScene, "_nextScene"}, {&A.sceneManager, "SceneManager"}, {&A.graphics, "Graphics"},
        {&A.frameCount, "frameCount"}, {&A.frameCountF, "_frameCount"},
        {&A.freezeChecker, "_freezeChecker"}, {&A.parameters, "parameters"}, {&A.indent, "indent"},
        {&A.code, "code"}, {&A.params, "_params"}, {&A.indentF, "_indent"},
        {&A.terminate, "terminate"}, {&A.branch, "_branch"}, {&A.gameSwitches, "$gameSwitches"},
        {&A.gameVariables, "$gameVariables"}, {&A.gameSelfSwitches, "$gameSelfSwitches"},
        {&A.data, "_data"}, {&A.eventId, "_eventId"}, {&A.mapId, "_mapId"},
        {&A.gameInterpreter, "Game_Interpreter"}, {&A.dataCommonEvents, "$dataCommonEvents"},
        {&A.contains, "contains"}, {&A.push, "push"}, {&A.length, "length"}, {&A.listPlain, "list"},
    };
    for (auto &e : t) *e.dst = JS_NewAtom(ctx, e.name);
    for (int i = 0; i < FnCount; ++i) { g_fn[i] = JS_NULL; g_name[i] = JS_NewAtom(ctx, kMethods[i]); }
    for (int i = 0; i < kCodeAtoms; ++i) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "command%d", i);
        g_command[i] = JS_NewAtom(ctx, buf);
    }
    g_gabInnerKey = JS_NewAtom(ctx, "Game_Interpreter_updateWaitMode");
    g_ready = true;
}

inline int callJs(JSContext *ctx, JSValueConst fn, JSValueConst self, int argc = 0, JSValueConst *argv = nullptr) {
    JSValue r = JS_Call(ctx, fn, self, argc, argv);
    if (JS_IsException(r)) return -1;
    JS_FreeValue(ctx, r);
    return 0;
}

// fn(self) -> truthiness: 1/0, -1 exception.
inline int callBool(JSContext *ctx, JSValueConst fn, JSValueConst self) {
    Val r(ctx, JS_Call(ctx, fn, self, 0, nullptr));
    if (r.exc()) return -1;
    return JS_ToBool(ctx, r.v);
}

bool numProp(JSContext *ctx, JSValueConst obj, JSAtom a, double &out, bool &err) {
    Val v(ctx, get(ctx, obj, a));
    if (v.exc()) { err = true; return false; }
    return asDouble(v.v, out);
}

inline bool isZero(JSValueConst v) {          // v === 0
    double d;
    return asDouble(v, d) && d == 0;
}

// ---- skipBranch -------------------------------------------------------------------
// while (this._list[this._index + 1].indent > this._indent) this._index++;
int skipBranch(JSContext *ctx, JSValueConst self) {
    Val f(ctx, get(ctx, self, g_name[SkipBranch]));
    if (f.exc()) return -1;
    if (!sameObject(f.v, g_fn[SkipBranch])) return callJs(ctx, f.v, self);
    Val list(ctx, get(ctx, self, A.list));
    if (list.exc()) return -1;
    double index, indent;
    bool err = false;
    if (!numProp(ctx, self, A.index, index, err) || !numProp(ctx, self, A.indentF, indent, err) ||
        !JS_IsObject(list.v) || index < -1 || index != std::floor(index))
        return err ? -1 : callJs(ctx, f.v, self);
    double i = index;
    for (;;) {
        Val cmd(ctx, JS_GetPropertyUint32(ctx, list.v, (uint32_t)(i + 1)));
        if (cmd.exc()) return -1;
        double next;
        if (!JS_IsObject(cmd.v) || !numProp(ctx, cmd.v, A.indent, next, err)) {
            if (err) return -1;
            // Unusual entry (end of list, odd indent): let the JS loop finish
            // from where we are, so it throws or compares exactly as stock.
            if (JS_SetProperty(ctx, self, A.index, newNumber(ctx, i)) < 0) return -1;
            return callJs(ctx, f.v, self);
        }
        if (!(next > indent)) break;
        i += 1;
    }
    if (i != index && JS_SetProperty(ctx, self, A.index, newNumber(ctx, i)) < 0) return -1;
    return 0;
}

// ---- command111 / command411 -----------------------------------------------------

// Stock command111 for switch, variable and self-switch conditions.
// 1/0 = handled with that result, 2 = let the JS handler run, -1 exception.
int condition(JSContext *ctx, JSValueConst self, JSValueConst params, bool &result) {
    Val type(ctx, JS_GetPropertyUint32(ctx, params, 0));
    if (type.exc()) return -1;
    if (JS_VALUE_GET_TAG(type.v) != JS_TAG_INT) return 2;
    const int t = JS_VALUE_GET_INT(type.v);
    if (t == 0) {                                          // switch
        Val sw(ctx, global(ctx, A.gameSwitches));
        if (sw.exc()) return -1;
        Val id(ctx, JS_GetPropertyUint32(ctx, params, 1));
        if (id.exc()) return -1;
        const int on = nativeSwitchValue(ctx, sw.v, id.v);
        if (on < 0) return -1;
        if (on == 2) return 2;
        Val want(ctx, JS_GetPropertyUint32(ctx, params, 2));
        if (want.exc()) return -1;
        result = (on != 0) == isZero(want.v);
        return 1;
    }
    if (t == 1) {                                          // variable
        Val vars(ctx, global(ctx, A.gameVariables));
        if (vars.exc()) return -1;
        Val p1(ctx, JS_GetPropertyUint32(ctx, params, 1));
        Val p2(ctx, JS_GetPropertyUint32(ctx, params, 2));
        Val p3(ctx, JS_GetPropertyUint32(ctx, params, 3));
        Val p4(ctx, JS_GetPropertyUint32(ctx, params, 4));
        if (p1.exc() || p2.exc() || p3.exc() || p4.exc()) return -1;
        Val v1(ctx, JS_UNDEFINED), v2(ctx, JS_UNDEFINED);
        int k = nativeVariableValue(ctx, vars.v, p1.v, v1.v);
        if (k <= 0) return k < 0 ? -1 : 2;
        if (JS_StrictEq(ctx, p2.v, JS_NewInt32(ctx, 0))) {
            v2.v = JS_DupValue(ctx, p3.v);
        } else {
            k = nativeVariableValue(ctx, vars.v, p3.v, v2.v);
            if (k <= 0) return k < 0 ? -1 : 2;
        }
        double a, b;
        if (!asDouble(v1.v, a) || !asDouble(v2.v, b)) return 2;   // non-numbers: JS compares
        if (JS_VALUE_GET_TAG(p4.v) != JS_TAG_INT) return 2;
        switch (JS_VALUE_GET_INT(p4.v)) {
        case 0: result = a == b; break;
        case 1: result = a >= b; break;
        case 2: result = a <= b; break;
        case 3: result = a > b; break;
        case 4: result = a < b; break;
        case 5: result = a != b; break;
        default: result = false; break;
        }
        return 1;
    }
    if (t == 2) {                                          // self switch
        double eventId, mapId;
        bool err = false;
        if (!numProp(ctx, self, A.eventId, eventId, err)) return err ? -1 : 2;
        if (!(eventId > 0)) { result = false; return 1; }
        Val self_(ctx, global(ctx, A.gameSelfSwitches));
        if (self_.exc()) return -1;
        const int stock = isStock(ctx, self_.v, g_name[SelfSwitchesValue], g_fn[SelfSwitchesValue]);
        if (stock <= 0) return stock < 0 ? -1 : 2;
        Val ch(ctx, JS_GetPropertyUint32(ctx, params, 1));
        if (ch.exc()) return -1;
        if (!numProp(ctx, self, A.mapId, mapId, err) || !JS_IsString(ch.v) ||
            mapId != std::floor(mapId) || eventId != std::floor(eventId) ||
            std::fabs(mapId) > 1e15 || eventId > 1e15)
            return err ? -1 : 2;
        size_t chLen = 0;
        const char *chs = JS_ToCStringLen(ctx, &chLen, ch.v);
        if (!chs) return -1;
        if (std::strlen(chs) != chLen) { JS_FreeCString(ctx, chs); return 2; }
        char key[96];
        const int n = std::snprintf(key, sizeof(key), "%.0f,%.0f,%s", mapId, eventId, chs);
        JS_FreeCString(ctx, chs);
        if (n <= 0 || n >= (int)sizeof(key) || (mapId == 0 && std::signbit(mapId))) return 2;
        Val data(ctx, get(ctx, self_.v, A.data));
        if (data.exc()) return -1;
        Val v(ctx, JS_GetPropertyStr(ctx, data.v, key));
        if (v.exc()) return -1;
        Val want(ctx, JS_GetPropertyUint32(ctx, params, 2));
        if (want.exc()) return -1;
        result = (JS_ToBool(ctx, v.v) > 0) == isZero(want.v);
        return 1;
    }
    return 2;
}

// this._branch[this._indent]: get (set=false) or set to value.
JSValue branchGet(JSContext *ctx, JSValueConst self) {
    Val branch(ctx, get(ctx, self, A.branch));
    if (branch.exc()) return JS_EXCEPTION;
    Val indent(ctx, get(ctx, self, A.indentF));
    if (indent.exc()) return JS_EXCEPTION;
    return getByKey(ctx, branch.v, indent.v);
}

int command111(JSContext *ctx, JSValueConst self, JSValueConst fn, JSValueConst params) {
    bool result = false;
    const int r = JS_IsObject(params) ? condition(ctx, self, params, result) : 2;
    if (r < 0) return -1;
    if (r == 2) { g_st.js++; return callBool(ctx, fn, self); }
    g_st.native111++;
    Val branch(ctx, get(ctx, self, A.branch));
    if (branch.exc()) return -1;
    Val indent(ctx, get(ctx, self, A.indentF));
    if (indent.exc()) return -1;
    JSAtom key = JS_ValueToAtom(ctx, indent.v);
    if (key == JS_ATOM_NULL) return -1;
    const int set = JS_SetProperty(ctx, branch.v, key, JS_NewBool(ctx, result));
    JS_FreeAtom(ctx, key);
    if (set < 0) return -1;
    // if (this._branch[this._indent] === false) this.skipBranch();
    Val now(ctx, branchGet(ctx, self));
    if (now.exc()) return -1;
    if (JS_VALUE_GET_TAG(now.v) == JS_TAG_BOOL && !JS_VALUE_GET_BOOL(now.v) && skipBranch(ctx, self) < 0)
        return -1;
    return 1;
}

int command411(JSContext *ctx, JSValueConst self) {
    g_st.native411++;
    Val now(ctx, branchGet(ctx, self));
    if (now.exc()) return -1;
    if (!(JS_VALUE_GET_TAG(now.v) == JS_TAG_BOOL && !JS_VALUE_GET_BOOL(now.v)) && skipBranch(ctx, self) < 0)
        return -1;
    return 1;
}

// ---- executeCommand ----------------------------------------------------------------

// Stock executeCommand. 1/0 = its return value, -1 exception.
int executeCommand(JSContext *ctx, JSValueConst self) {
    Val command(ctx, JS_UNDEFINED);
    {
        Val f(ctx, get(ctx, self, g_name[CurrentCommand]));
        if (f.exc()) return -1;
        if (sameObject(f.v, g_fn[CurrentCommand])) {
            Val list(ctx, get(ctx, self, A.list));
            if (list.exc()) return -1;
            Val index(ctx, get(ctx, self, A.index));
            if (index.exc()) return -1;
            command.v = getByKey(ctx, list.v, index.v);
        } else {
            command.v = JS_Call(ctx, f.v, self, 0, nullptr);
        }
        if (command.exc()) return -1;
    }
    const int has = JS_ToBool(ctx, command.v);
    if (has < 0) return -1;
    if (!has) {
        Val f(ctx, get(ctx, self, A.terminate));
        if (f.exc()) return -1;
        return callJs(ctx, f.v, self) < 0 ? -1 : 1;
    }
    g_st.cmds++;
    Val params(ctx, get(ctx, command.v, A.parameters));
    if (params.exc()) return -1;
    if (JS_SetProperty(ctx, self, A.params, JS_DupValue(ctx, params.v)) < 0) return -1;
    {
        JSValue indent = get(ctx, command.v, A.indent);
        if (JS_IsException(indent)) return -1;
        if (JS_SetProperty(ctx, self, A.indentF, indent) < 0) return -1;
    }
    Val code(ctx, get(ctx, command.v, A.code));
    if (code.exc()) return -1;
    JSAtom name;
    bool freeName = false;
    if (JS_VALUE_GET_TAG(code.v) == JS_TAG_INT && JS_VALUE_GET_INT(code.v) >= 0 &&
        JS_VALUE_GET_INT(code.v) < kCodeAtoms) {
        name = g_command[JS_VALUE_GET_INT(code.v)];
    } else {
        // 'command' + code, with JS string conversion
        Val str(ctx, JS_ToString(ctx, code.v));
        if (str.exc()) return -1;
        size_t len = 0;
        const char *cs = JS_ToCStringLen(ctx, &len, str.v);
        if (!cs) return -1;
        std::string joined = std::string("command") + std::string(cs, len);
        JS_FreeCString(ctx, cs);
        name = JS_NewAtomLen(ctx, joined.data(), joined.size());
        if (name == JS_ATOM_NULL) return -1;
        freeName = true;
    }
    Val handler(ctx, JS_GetProperty(ctx, self, name));
    if (freeName) JS_FreeAtom(ctx, name);
    if (handler.exc()) return -1;
    if (JS_IsFunction(ctx, handler.v)) {
        int ok;
        if (sameObject(handler.v, g_fn[Command111])) ok = command111(ctx, self, handler.v, params.v);
        else if (sameObject(handler.v, g_fn[Command411])) ok = command411(ctx, self);
        else { g_st.js++; ok = callBool(ctx, handler.v, self); }
        if (ok <= 0) return ok;
    }
    // this._index++
    Val index(ctx, get(ctx, self, A.index));
    if (index.exc()) return -1;
    double i;
    if (!asDouble(index.v, i) && JS_ToFloat64(ctx, &i, index.v) < 0) return -1;
    if (JS_SetProperty(ctx, self, A.index, newNumber(ctx, i + 1)) < 0) return -1;
    return 1;
}

// ---- update loop -----------------------------------------------------------------

// method(self) with a native body when it is the stock one. 1/0/-1.
int updateChild(JSContext *ctx, JSValueConst self) {
    Val f(ctx, get(ctx, self, g_name[UpdateChild]));
    if (f.exc()) return -1;
    if (sameObject(f.v, g_fn[UpdateChild])) {
        const int has = boolProp(ctx, self, A.childInterpreter);
        if (has <= 0) return has;                          // no child: false
    }
    return callBool(ctx, f.v, self);
}

// updateWaitMode with an empty wait mode: sets '' and returns false.
// Stock, or YEP_GabWindow's wrapper around stock. 1/0/-1.
int updateWaitMode(JSContext *ctx, JSValueConst self) {
    Val f(ctx, get(ctx, self, g_name[UpdateWaitMode]));
    if (f.exc()) return -1;
    bool known = sameObject(f.v, g_fn[UpdateWaitMode]);
    if (!known && sameObject(f.v, g_fn[GabWaitMode])) {
        const int inner = isStock(ctx, g_gabHolder, g_gabInnerKey, g_fn[UpdateWaitMode]);
        if (inner < 0) return -1;
        known = inner > 0;
    }
    if (known) {
        Val mode(ctx, get(ctx, self, A.waitMode));
        if (mode.exc()) return -1;
        if (JS_IsString(mode.v)) {
            size_t len = 0;
            const char *s = JS_ToCStringLen(ctx, &len, mode.v);
            if (!s) return -1;
            JS_FreeCString(ctx, s);
            if (len == 0) {
                Val empty(ctx, JS_NewString(ctx, ""));
                if (JS_SetProperty(ctx, self, A.waitMode, JS_DupValue(ctx, empty.v)) < 0) return -1;
                return 0;
            }
        }
    }
    return callBool(ctx, f.v, self);
}

int updateWait(JSContext *ctx, JSValueConst self) {
    Val f(ctx, get(ctx, self, g_name[UpdateWait]));
    if (f.exc()) return -1;
    if (!sameObject(f.v, g_fn[UpdateWait])) return callBool(ctx, f.v, self);
    // updateWaitCount(): if (this._waitCount > 0) { this._waitCount--; return true; }
    {
        Val g(ctx, get(ctx, self, g_name[UpdateWaitCount]));
        if (g.exc()) return -1;
        int waited;
        double count;
        bool err = false;
        if (sameObject(g.v, g_fn[UpdateWaitCount]) && numProp(ctx, self, A.waitCount, count, err)) {
            waited = count > 0;
            if (waited && JS_SetProperty(ctx, self, A.waitCount, newNumber(ctx, count - 1)) < 0) return -1;
        } else {
            if (err) return -1;
            waited = callBool(ctx, g.v, self);
        }
        if (waited) return waited;
    }
    return updateWaitMode(ctx, self);
}

int sceneChanging(JSContext *ctx) {
    Val sm(ctx, global(ctx, A.sceneManager));
    if (sm.exc()) return -1;
    Val f(ctx, get(ctx, sm.v, g_name[IsSceneChanging]));
    if (f.exc()) return -1;
    if (!sameObject(f.v, g_fn[IsSceneChanging])) return callBool(ctx, f.v, sm.v);
    const int exiting = boolProp(ctx, sm.v, A.exiting);      // this._exiting || !!this._nextScene
    if (exiting != 0) return exiting;
    return boolProp(ctx, sm.v, A.nextScene);
}

int checkFreeze(JSContext *ctx, JSValueConst self) {
    Val f(ctx, get(ctx, self, g_name[CheckFreeze]));
    if (f.exc()) return -1;
    if (!sameObject(f.v, g_fn[CheckFreeze])) return callBool(ctx, f.v, self);
    Val gr(ctx, global(ctx, A.graphics));
    if (gr.exc()) return -1;
    Val frame(ctx, get(ctx, gr.v, A.frameCount));
    if (frame.exc()) return -1;
    Val mine(ctx, get(ctx, self, A.frameCountF));
    if (mine.exc()) return -1;
    if (!JS_StrictEq(ctx, mine.v, frame.v)) {
        if (JS_SetProperty(ctx, self, A.frameCountF, JS_DupValue(ctx, frame.v)) < 0) return -1;
        if (JS_SetProperty(ctx, self, A.freezeChecker, JS_NewInt32(ctx, 0)) < 0) return -1;
    }
    double n;
    bool err = false;
    if (!numProp(ctx, self, A.freezeChecker, n, err)) return err ? -1 : callBool(ctx, f.v, self);
    if (JS_SetProperty(ctx, self, A.freezeChecker, newNumber(ctx, n + 1)) < 0) return -1;
    return n >= 100000;
}

// Native Game_Interpreter.prototype.update
JSValue interpreterUpdate(JSContext *ctx, JSValueConst self, int, JSValueConst *) {
    g_st.loops++;
    for (;;) {
        int r;
        {   // while (this.isRunning())
            Val f(ctx, get(ctx, self, g_name[IsRunning]));
            if (f.exc()) return JS_EXCEPTION;
            r = sameObject(f.v, g_fn[IsRunning]) ? boolProp(ctx, self, A.list) : callBool(ctx, f.v, self);
        }
        if (r <= 0) return r < 0 ? JS_EXCEPTION : JS_UNDEFINED;
        if ((r = updateChild(ctx, self)) != 0) return r < 0 ? JS_EXCEPTION : JS_UNDEFINED;
        if ((r = updateWait(ctx, self)) != 0) return r < 0 ? JS_EXCEPTION : JS_UNDEFINED;
        if ((r = sceneChanging(ctx)) != 0) return r < 0 ? JS_EXCEPTION : JS_UNDEFINED;
        {
            Val f(ctx, get(ctx, self, g_name[ExecuteCommand]));
            if (f.exc()) return JS_EXCEPTION;
            r = sameObject(f.v, g_fn[ExecuteCommand]) ? executeCommand(ctx, self) : callBool(ctx, f.v, self);
        }
        if (r <= 0) return r < 0 ? JS_EXCEPTION : JS_UNDEFINED;
        if ((r = checkFreeze(ctx, self)) != 0) return r < 0 ? JS_EXCEPTION : JS_UNDEFINED;
    }
}

// ---- requestImages -----------------------------------------------------------------

bool isImageCode(int c) {
    switch (c) {
    case 101: case 117: case 129: case 205: case 212: case 337: case 216: case 231:
    case 282: case 283: case 284: case 322: case 323: case 336: return true;
    default: return false;
    }
}

int requestImages(JSContext *ctx, JSValueConst list, JSValue &commonList);

// The stock function on [command] (with commonList), for image commands.
int forward(JSContext *ctx, JSValueConst command, JSValueConst commonList) {
    g_st.reqForwarded++;
    JSValue one = JS_NewArray(ctx);
    if (JS_SetPropertyUint32(ctx, one, 0, JS_DupValue(ctx, command)) < 0) { JS_FreeValue(ctx, one); return -1; }
    JSValueConst args[2] = {one, commonList};
    const int r = callJs(ctx, g_fn[RequestImages], JS_UNDEFINED, 2, args);
    JS_FreeValue(ctx, one);
    return r;
}

// Common Event (117): recurse once per common event id.
int requestCommon(JSContext *ctx, JSValueConst command, JSValue &commonList) {
    Val params(ctx, get(ctx, command, A.parameters));
    if (params.exc()) return -1;
    Val id(ctx, JS_GetPropertyUint32(ctx, params.v, 0));
    if (id.exc()) return -1;
    Val events(ctx, global(ctx, A.dataCommonEvents));
    if (events.exc()) return -1;
    Val ce(ctx, getByKey(ctx, events.v, id.v));
    if (ce.exc()) return -1;
    const int truthy = JS_ToBool(ctx, ce.v);
    if (truthy <= 0) return truthy;
    if (JS_ToBool(ctx, commonList) <= 0) {
        JS_FreeValue(ctx, commonList);
        commonList = JS_NewArray(ctx);
    }
    JSValueConst idArg = id.v;
    Val has(ctx, callMethod(ctx, commonList, A.contains, 1, &idArg));
    if (has.exc()) return -1;
    if (JS_ToBool(ctx, has.v) > 0) return 0;
    Val pushed(ctx, callMethod(ctx, commonList, A.push, 1, &idArg));
    if (pushed.exc()) return -1;
    Val sub(ctx, get(ctx, ce.v, A.listPlain));
    if (sub.exc()) return -1;
    // Game_Interpreter.requestImages(commonEvent.list, commonList), looked up now
    Val gi(ctx, global(ctx, A.gameInterpreter));
    if (gi.exc()) return -1;
    Val f(ctx, get(ctx, gi.v, g_name[RequestImages]));
    if (f.exc()) return -1;
    if (sameObject(f.v, g_nativeRequestImages)) {
        JSValue inner = JS_DupValue(ctx, commonList);
        const int r = requestImages(ctx, sub.v, inner);
        JS_FreeValue(ctx, inner);
        return r;
    }
    JSValueConst args[2] = {sub.v, commonList};
    return callJs(ctx, f.v, gi.v, 2, args);
}

// Stock requestImages(list, commonList). commonList is owned by the caller
// and may be replaced (created) here, like the JS parameter variable.
int requestImages(JSContext *ctx, JSValueConst list, JSValue &commonList) {
    g_st.reqLists++;
    const int truthy = JS_ToBool(ctx, list);
    if (truthy <= 0) return truthy;                       // if (!list) return;
    if (!JS_IsArray(ctx, list)) {
        JSValueConst args[2] = {list, commonList};
        return callJs(ctx, g_fn[RequestImages], JS_UNDEFINED, 2, args);
    }
    double len;
    bool err = false;
    if (!numProp(ctx, list, A.length, len, err)) return err ? -1 : 0;
    for (uint32_t i = 0; i < (uint32_t)len; ++i) {
        Val cmd(ctx, JS_GetPropertyUint32(ctx, list, i));
        if (cmd.exc()) return -1;
        g_st.reqCmds++;
        if (!JS_IsObject(cmd.v)) { if (forward(ctx, cmd.v, commonList) < 0) return -1; continue; }
        Val code(ctx, get(ctx, cmd.v, A.code));
        if (code.exc()) return -1;
        int c;
        if (JS_VALUE_GET_TAG(code.v) == JS_TAG_INT) {
            c = JS_VALUE_GET_INT(code.v);
        } else {
            double d;   // a float equal to an image code still matches the JS switch
            if (!asDouble(code.v, d) || d != std::floor(d) || d < 0 || d > 1000) continue;
            c = (int)d;
        }
        if (!isImageCode(c)) continue;
        if (c == 117) { if (requestCommon(ctx, cmd.v, commonList) < 0) return -1; }
        else if (forward(ctx, cmd.v, commonList) < 0) return -1;
    }
    return 0;
}

JSValue jsRequestImages(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    JSValue commonList = JS_DupValue(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    const int r = requestImages(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, commonList);
    JS_FreeValue(ctx, commonList);
    return r < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

JSValue jsStats(JSContext *ctx, JSValueConst, int, JSValueConst *) {
    JSValue o = JS_NewObject(ctx);
    struct { const char *k; uint32_t v; } rows[] = {
        {"loops", g_st.loops}, {"cmds", g_st.cmds}, {"native111", g_st.native111},
        {"native411", g_st.native411}, {"js", g_st.js}, {"reqLists", g_st.reqLists},
        {"reqCmds", g_st.reqCmds}, {"reqForwarded", g_st.reqForwarded},
    };
    for (auto &r : rows) JS_SetPropertyStr(ctx, o, r.k, JS_NewUint32(ctx, r.v));
    return o;
}

} // namespace

// stock: {"Game_Interpreter.prototype.update": fn|null, ..., gabHolder?}.
// Returns {update?, requestImages?, stats}.
JSValue installInterpNatives(JSContext *ctx, JSValueConst stock) {
    if (!g_ready) initAtoms(ctx);
    for (int i = 0; i < FnCount; ++i) {
        JS_FreeValue(ctx, g_fn[i]);
        JSValue v = JS_GetPropertyStr(ctx, stock, kKeys[i]);
        g_fn[i] = JS_IsFunction(ctx, v) ? v : (JS_FreeValue(ctx, v), JS_NULL);
    }
    JS_FreeValue(ctx, g_gabHolder);
    g_gabHolder = JS_GetPropertyStr(ctx, stock, "gabHolder");
    JSValue out = JS_NewObject(ctx);
    if (JS_IsFunction(ctx, g_fn[Update]))
        JS_SetPropertyStr(ctx, out, "update", JS_NewCFunction(ctx, interpreterUpdate, "update", 0));
    if (JS_IsFunction(ctx, g_fn[RequestImages])) {
        if (JS_IsUndefined(g_nativeRequestImages))
            g_nativeRequestImages = JS_NewCFunction(ctx, jsRequestImages, "requestImages", 2);
        JS_SetPropertyStr(ctx, out, "requestImages", JS_DupValue(ctx, g_nativeRequestImages));
    }
    JS_SetPropertyStr(ctx, out, "stats", JS_NewCFunction(ctx, jsStats, "stats", 0));
    return out;
}

} // namespace mv_natives
