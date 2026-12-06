#include "mv_natives.h"
#include "mv_natives_util.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace mv_natives {
namespace {

using namespace util;

LogFn g_log = nullptr;

// Stock functions captured by the installer (identity checks + fallbacks).
struct Stock {
    JSValue eventRefresh = JS_UNDEFINED, findPage = JS_UNDEFINED, meets = JS_UNDEFINED,
            eventData = JS_UNDEFINED, switchesValue = JS_UNDEFINED,
            variablesValue = JS_UNDEFINED, selfValue = JS_UNDEFINED,
            mapRefresh = JS_UNDEFINED, mapEvents = JS_UNDEFINED, refreshTile = JS_UNDEFINED,
            isTile = JS_UNDEFINED, ceRefresh = JS_UNDEFINED, ceIsActive = JS_UNDEFINED,
            ceEvent = JS_UNDEFINED;
} g_stock;

// The native function objects, to recognize them on other instances.
JSValue g_nativeEventRefresh = JS_UNDEFINED;
JSValue g_nativeCeRefresh = JS_UNDEFINED;

struct Atoms {
    JSAtom erased, pageIndex, eventId, mapId, findProperPageIndex, meetsConditions,
        event, setupPage, pages, length, conditions, switch1Valid, switch1Id,
        switch2Valid, switch2Id, variableValid, variableId, variableValue,
        selfSwitchValid, selfSwitchCh, itemValid, actorValid, data, value,
        gameSwitches, gameVariables, gameSelfSwitches, dataMap, events, refresh,
        eventsArr, commonEvents, refreshTileEvents, tileEvents, needsRefresh, isTile,
        tileId, priorityType, commonEventId, dataCommonEvents, trigger, switchId,
        interpreter, gameInterpreter, isActive;
} A;
bool g_atomsReady = false;

void initAtoms(JSContext *ctx) {
    if (g_atomsReady) return;
    struct { JSAtom *dst; const char *name; } table[] = {
        {&A.erased, "_erased"}, {&A.pageIndex, "_pageIndex"}, {&A.eventId, "_eventId"},
        {&A.mapId, "_mapId"}, {&A.findProperPageIndex, "findProperPageIndex"},
        {&A.meetsConditions, "meetsConditions"}, {&A.event, "event"},
        {&A.setupPage, "setupPage"}, {&A.pages, "pages"}, {&A.length, "length"},
        {&A.conditions, "conditions"}, {&A.switch1Valid, "switch1Valid"},
        {&A.switch1Id, "switch1Id"}, {&A.switch2Valid, "switch2Valid"},
        {&A.switch2Id, "switch2Id"}, {&A.variableValid, "variableValid"},
        {&A.variableId, "variableId"}, {&A.variableValue, "variableValue"},
        {&A.selfSwitchValid, "selfSwitchValid"}, {&A.selfSwitchCh, "selfSwitchCh"},
        {&A.itemValid, "itemValid"}, {&A.actorValid, "actorValid"}, {&A.data, "_data"},
        {&A.value, "value"}, {&A.gameSwitches, "$gameSwitches"},
        {&A.gameVariables, "$gameVariables"}, {&A.gameSelfSwitches, "$gameSelfSwitches"},
        {&A.dataMap, "$dataMap"}, {&A.events, "events"}, {&A.refresh, "refresh"},
        {&A.eventsArr, "_events"}, {&A.commonEvents, "_commonEvents"},
        {&A.refreshTileEvents, "refreshTileEvents"}, {&A.tileEvents, "tileEvents"},
        {&A.needsRefresh, "_needsRefresh"}, {&A.isTile, "isTile"}, {&A.tileId, "_tileId"},
        {&A.priorityType, "_priorityType"}, {&A.commonEventId, "_commonEventId"},
        {&A.dataCommonEvents, "$dataCommonEvents"}, {&A.trigger, "trigger"},
        {&A.switchId, "switchId"}, {&A.interpreter, "_interpreter"},
        {&A.gameInterpreter, "Game_Interpreter"}, {&A.isActive, "isActive"},
    };
    for (auto &e : table) *e.dst = JS_NewAtom(ctx, e.name);
    g_atomsReady = true;
}

// ---- plugin case: Olivia_MetaControls (Fear & Hunger) ----------------------
// Its Game_Switches/Game_Variables.value test the switch/variable *name* in
// $dataSystem against two regexes on every read, and call the stock value
// for untagged names. Names are fixed once the database is loaded, so the
// native classifies each id once (with the same regexes, run in JS by the
// installer's classify function) and reads _data directly for untagged ids.
// Tagged ids, or anything unexpected, call the plugin's own JS function.
struct ValueHook {
    bool variables = false;
    JSValue inner = JS_UNDEFINED;     // the plugin's value function
    JSValue holder = JS_UNDEFINED;    // Olivia.MetaControls
    JSAtom origKey = JS_ATOM_NULL;    // ___Game_Switches_value___ etc.
    JSValue stockOrig = JS_UNDEFINED; // verified stock function stored there
    JSValue classify = JS_UNDEFINED;  // names -> [0 plain, 1 tagged, 2 unusual]
    JSAtom namesKey = JS_ATOM_NULL;   // "switches" / "variables"
    JSValue names = JS_UNDEFINED;     // $dataSystem array the kinds belong to
    std::vector<uint8_t> kind;
    JSValue nativeFn = JS_UNDEFINED;
} g_swHook, g_varHook;
JSAtom g_dataSystemAtom = JS_ATOM_NULL;

// 1 = id is untagged and the plugin would return the stock value, 0 = use
// the plugin's JS, -1 = exception.
int hookPlain(JSContext *ctx, ValueHook &h, JSValueConst id) {
    if (JS_IsUndefined(h.inner)) return 0;
    if (JS_VALUE_GET_TAG(id) != JS_TAG_INT || JS_VALUE_GET_INT(id) < 0) return 0;
    Val ds(ctx, global(ctx, g_dataSystemAtom));
    if (ds.exc()) return -1;
    if (!JS_IsObject(ds.v)) return 0;
    Val names(ctx, get(ctx, ds.v, h.namesKey));
    if (names.exc()) return -1;
    if (!JS_IsObject(names.v)) return 0;
    if (!sameObject(names.v, h.names)) {
        JSValueConst arg = names.v;
        Val kinds(ctx, JS_Call(ctx, h.classify, JS_UNDEFINED, 1, &arg));
        if (kinds.exc()) return -1;
        Val lenVal(ctx, get(ctx, kinds.v, A.length));
        if (lenVal.exc()) return -1;
        double len;
        if (!asDouble(lenVal.v, len) || len < 0 || len > 1e6) return 0;
        h.kind.assign((size_t)len, 2);
        for (uint32_t i = 0; i < (uint32_t)len; ++i) {
            Val k(ctx, JS_GetPropertyUint32(ctx, kinds.v, i));
            if (k.exc()) return -1;
            double d;
            h.kind[i] = asDouble(k.v, d) && d >= 0 && d <= 2 ? (uint8_t)d : 2;
        }
        JS_FreeValue(ctx, h.names);
        h.names = JS_DupValue(ctx, names.v);
    }
    const uint32_t i = (uint32_t)JS_VALUE_GET_INT(id);
    if (i >= h.kind.size() || h.kind[i] != 0) return 0;
    const int orig = isStock(ctx, h.holder, h.origKey, h.stockOrig);
    return orig < 0 ? -1 : orig;
}

// Native Game_Switches/Game_Variables.prototype.value replacing the plugin's.
JSValue hookValue(JSContext *ctx, ValueHook &h, JSValueConst self, int argc, JSValueConst *argv) {
    JSValueConst id = argc > 0 ? argv[0] : JS_UNDEFINED;
    const int plain = hookPlain(ctx, h, id);
    if (plain < 0) return JS_EXCEPTION;
    if (!plain) return JS_Call(ctx, h.inner, self, argc, argv);
    Val data(ctx, get(ctx, self, A.data));
    if (data.exc()) return JS_EXCEPTION;
    JSValue v = getByKey(ctx, data.v, id);
    if (JS_IsException(v)) return v;
    const int truthy = JS_ToBool(ctx, v);
    if (!h.variables) { JS_FreeValue(ctx, v); return JS_NewBool(ctx, truthy > 0); }
    if (truthy > 0) return v;                      // this._data[id] || 0
    JS_FreeValue(ctx, v);
    return JS_NewInt32(ctx, 0);
}

JSValue switchHookValue(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv) {
    return hookValue(ctx, g_swHook, self, argc, argv);
}
JSValue variableHookValue(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv) {
    return hookValue(ctx, g_varHook, self, argc, argv);
}

// $gameSwitches.value(id) for the known implementations: 1/0, -1 exception,
// 2 = unknown implementation (the caller calls the JS).
int switchValue(JSContext *ctx, JSValueConst switches, JSValueConst id) {
    Val f(ctx, get(ctx, switches, A.value));
    if (f.exc()) return -1;
    if (sameObject(f.v, g_stock.switchesValue)) {
        Val data(ctx, get(ctx, switches, A.data));
        if (data.exc()) return -1;
        Val v(ctx, getByKey(ctx, data.v, id));
        if (v.exc()) return -1;
        return JS_ToBool(ctx, v.v);
    }
    if (sameObject(f.v, g_swHook.nativeFn)) {
        Val r(ctx, switchHookValue(ctx, switches, 1, &id));
        if (r.exc()) return -1;
        return JS_ToBool(ctx, r.v);
    }
    return 2;
}

// $gameVariables.value(id) for the known implementations, into out.
// 1 = done, 0 = unknown implementation, -1 = exception.
int variableValue(JSContext *ctx, JSValueConst vars, JSValueConst id, JSValue &out) {
    Val f(ctx, get(ctx, vars, A.value));
    if (f.exc()) return -1;
    if (sameObject(f.v, g_stock.variablesValue)) {
        Val data(ctx, get(ctx, vars, A.data));
        if (data.exc()) return -1;
        JSValue v = getByKey(ctx, data.v, id);
        if (JS_IsException(v)) return -1;
        if (JS_ToBool(ctx, v) > 0) { out = v; return 1; }
        JS_FreeValue(ctx, v);
        out = JS_NewInt32(ctx, 0);
        return 1;
    }
    if (sameObject(f.v, g_varHook.nativeFn)) {
        out = variableHookValue(ctx, vars, 1, &id);
        return JS_IsException(out) ? -1 : 1;
    }
    return 0;
}

// Stock Game_Event.meetsConditions(page) for switch, variable and self-switch
// conditions. Returns 1/0, -1 on exception, 2 when the JS version must decide
// (item/actor conditions, non-numeric variables, unusual self-switch keys,
// or overridden helpers).
int meets(JSContext *ctx, JSValueConst ev, JSValueConst page) {
    Val c(ctx, get(ctx, page, A.conditions));
    if (c.exc()) return -1;

    for (int k = 0; k < 2; ++k) {
        const int valid = boolProp(ctx, c.v, k ? A.switch2Valid : A.switch1Valid);
        if (valid < 0) return -1;
        if (!valid) continue;
        Val sw(ctx, global(ctx, A.gameSwitches));
        if (sw.exc()) return -1;
        Val id(ctx, get(ctx, c.v, k ? A.switch2Id : A.switch1Id));
        if (id.exc()) return -1;
        const int on = switchValue(ctx, sw.v, id.v);
        if (on < 0) return -1;
        if (on == 2) return 2;           // unknown value(): the JS version decides
        if (!on) return 0;
    }

    int valid = boolProp(ctx, c.v, A.variableValid);
    if (valid < 0) return -1;
    if (valid) {
        Val vars(ctx, global(ctx, A.gameVariables));
        if (vars.exc()) return -1;
        Val id(ctx, get(ctx, c.v, A.variableId));
        if (id.exc()) return -1;
        Val raw(ctx, JS_UNDEFINED);
        const int known = variableValue(ctx, vars.v, id.v, raw.v);
        if (known <= 0) return known < 0 ? -1 : 2;
        double value;
        if (!asDouble(raw.v, value)) return 2;             // strings etc.: JS compares
        Val limit(ctx, get(ctx, c.v, A.variableValue));
        if (limit.exc()) return -1;
        double lim;
        if (!asDouble(limit.v, lim)) return 2;
        if (value < lim) return 0;                           // NaN compares false, as in JS
    }

    valid = boolProp(ctx, c.v, A.selfSwitchValid);
    if (valid < 0) return -1;
    if (valid) {
        Val self(ctx, global(ctx, A.gameSelfSwitches));
        if (self.exc()) return -1;
        const int stock = isStock(ctx, self.v, A.value, g_stock.selfValue);
        if (stock <= 0) return stock < 0 ? -1 : 2;
        Val mapId(ctx, get(ctx, ev, A.mapId));
        Val eventId(ctx, get(ctx, ev, A.eventId));
        Val ch(ctx, get(ctx, c.v, A.selfSwitchCh));
        if (mapId.exc() || eventId.exc() || ch.exc()) return -1;
        long long m, e;
        if (!asInteger(mapId.v, m) || !asInteger(eventId.v, e) || !JS_IsString(ch.v)) return 2;
        size_t chLen = 0;
        const char *chStr = JS_ToCStringLen(ctx, &chLen, ch.v);
        if (!chStr) return -1;
        // [mapId, eventId, ch] as a property key is "mapId,eventId,ch".
        char key[96];
        const int n = std::snprintf(key, sizeof(key), "%lld,%lld,%s", m, e, chStr);
        JS_FreeCString(ctx, chStr);
        if (n <= 0 || n >= (int)sizeof(key) || std::strlen(key) != (size_t)n) return 2;
        Val data(ctx, get(ctx, self.v, A.data));
        if (data.exc()) return -1;
        Val v(ctx, JS_GetPropertyStr(ctx, data.v, key));
        if (v.exc()) return -1;
        const int on = JS_ToBool(ctx, v.v);
        if (on < 0) return -1;
        if (!on) return 0;
    }

    valid = boolProp(ctx, c.v, A.itemValid);
    if (valid < 0) return -1;
    if (valid) return 2;
    valid = boolProp(ctx, c.v, A.actorValid);
    if (valid < 0) return -1;
    if (valid) return 2;
    return 1;
}

// Stock Game_Event.findProperPageIndex(); returns the index value.
JSValue findProperPageIndex(JSContext *ctx, JSValueConst ev) {
    int s1 = isStock(ctx, ev, A.findProperPageIndex, g_stock.findPage);
    int s2 = s1 > 0 ? isStock(ctx, ev, A.meetsConditions, g_stock.meets) : s1;
    int s3 = s2 > 0 ? isStock(ctx, ev, A.event, g_stock.eventData) : s2;
    if (s3 < 0) return JS_EXCEPTION;
    if (!s3) return callMethod(ctx, ev, A.findProperPageIndex, 0, nullptr);

    Val dataMap(ctx, global(ctx, A.dataMap));
    if (dataMap.exc()) return JS_EXCEPTION;
    Val events(ctx, get(ctx, dataMap.v, A.events));
    if (events.exc()) return JS_EXCEPTION;
    Val eventId(ctx, get(ctx, ev, A.eventId));
    if (eventId.exc()) return JS_EXCEPTION;
    Val data(ctx, getByKey(ctx, events.v, eventId.v));
    if (data.exc()) return JS_EXCEPTION;
    Val pages(ctx, get(ctx, data.v, A.pages));
    if (pages.exc()) return JS_EXCEPTION;
    Val lenVal(ctx, get(ctx, pages.v, A.length));
    if (lenVal.exc()) return JS_EXCEPTION;
    double len;
    if (!asDouble(lenVal.v, len) || len < 0 || len > 1e6 || len != (double)(int)len)
        return callMethod(ctx, ev, A.findProperPageIndex, 0, nullptr);

    for (int i = (int)len - 1; i >= 0; --i) {
        Val page(ctx, JS_GetPropertyUint32(ctx, pages.v, (uint32_t)i));
        if (page.exc()) return JS_EXCEPTION;
        int ok = meets(ctx, ev, page.v);
        if (ok == 2) {
            JSValueConst arg = page.v;
            Val r(ctx, JS_Call(ctx, g_stock.meets, ev, 1, &arg));
            if (r.exc()) return JS_EXCEPTION;
            ok = JS_ToBool(ctx, r.v);
        }
        if (ok < 0) return JS_EXCEPTION;
        if (ok) return JS_NewInt32(ctx, i);
    }
    return JS_NewInt32(ctx, -1);
}

// Stock Game_Event.refresh()
JSValue eventRefresh(JSContext *ctx, JSValueConst ev, int, JSValueConst *) {
    const int erased = boolProp(ctx, ev, A.erased);
    if (erased < 0) return JS_EXCEPTION;
    Val index(ctx, erased ? JS_NewInt32(ctx, -1) : findProperPageIndex(ctx, ev));
    if (index.exc()) return JS_EXCEPTION;
    Val current(ctx, get(ctx, ev, A.pageIndex));
    if (current.exc()) return JS_EXCEPTION;
    if (!JS_StrictEq(ctx, current.v, index.v)) {
        if (JS_SetProperty(ctx, ev, A.pageIndex, JS_DupValue(ctx, index.v)) < 0)
            return JS_EXCEPTION;
        Val r(ctx, callMethod(ctx, ev, A.setupPage, 0, nullptr));
        if (r.exc()) return JS_EXCEPTION;
    }
    return JS_UNDEFINED;
}

// Stock Game_CommonEvent.refresh()
JSValue ceRefresh(JSContext *ctx, JSValueConst ce, int, JSValueConst *) {
    int active;
    int s1 = isStock(ctx, ce, A.isActive, g_stock.ceIsActive);
    int s2 = s1 > 0 ? isStock(ctx, ce, A.event, g_stock.ceEvent) : s1;
    if (s2 < 0) return JS_EXCEPTION;
    if (!s2) {
        Val r(ctx, callMethod(ctx, ce, A.isActive, 0, nullptr));
        if (r.exc()) return JS_EXCEPTION;
        active = JS_ToBool(ctx, r.v);
    } else {
        Val list(ctx, global(ctx, A.dataCommonEvents));
        if (list.exc()) return JS_EXCEPTION;
        Val id(ctx, get(ctx, ce, A.commonEventId));
        if (id.exc()) return JS_EXCEPTION;
        Val event(ctx, getByKey(ctx, list.v, id.v));
        if (event.exc()) return JS_EXCEPTION;
        Val trigger(ctx, get(ctx, event.v, A.trigger));
        if (trigger.exc()) return JS_EXCEPTION;
        double t;
        active = 0;
        if (asDouble(trigger.v, t) && t == 2) {   // event.trigger === 2
            Val sw(ctx, global(ctx, A.gameSwitches));
            if (sw.exc()) return JS_EXCEPTION;
            Val switchId(ctx, get(ctx, event.v, A.switchId));
            if (switchId.exc()) return JS_EXCEPTION;
            active = switchValue(ctx, sw.v, switchId.v);
            if (active == 2) {
                JSValueConst arg = switchId.v;
                Val r(ctx, callMethod(ctx, sw.v, A.value, 1, &arg));
                if (r.exc()) return JS_EXCEPTION;
                active = JS_ToBool(ctx, r.v);
            }
        }
    }
    if (active < 0) return JS_EXCEPTION;
    if (active) {
        const int has = boolProp(ctx, ce, A.interpreter);
        if (has < 0) return JS_EXCEPTION;
        if (!has) {
            Val ctor(ctx, global(ctx, A.gameInterpreter));
            if (ctor.exc()) return JS_EXCEPTION;
            JSValue interp = JS_CallConstructor(ctx, ctor.v, 0, nullptr);
            if (JS_IsException(interp)) return JS_EXCEPTION;
            if (JS_SetProperty(ctx, ce, A.interpreter, interp) < 0) return JS_EXCEPTION;
        }
    } else if (JS_SetProperty(ctx, ce, A.interpreter, JS_NULL) < 0) {
        return JS_EXCEPTION;
    }
    return JS_UNDEFINED;
}

// this.events(): the truthy entries of this._events, in order.
bool collectEvents(JSContext *ctx, JSValueConst map, std::vector<JSValue> &out) {
    Val arr(ctx, get(ctx, map, A.eventsArr));
    if (arr.exc()) return false;
    Val lenVal(ctx, get(ctx, arr.v, A.length));
    if (lenVal.exc()) return false;
    double len;
    if (!asDouble(lenVal.v, len) || len < 0 || len > 1e6) return false;
    out.reserve((size_t)len);
    for (uint32_t i = 0; i < (uint32_t)len; ++i) {
        JSValue e = JS_GetPropertyUint32(ctx, arr.v, i);
        if (JS_IsException(e)) return false;
        const int truthy = JS_ToBool(ctx, e);
        if (truthy > 0) out.push_back(e);
        else JS_FreeValue(ctx, e);
    }
    return true;
}

void freeAll(JSContext *ctx, std::vector<JSValue> &list) {
    for (JSValue v : list) JS_FreeValue(ctx, v);
    list.clear();
}

// Calls item.refresh(), going straight to a native when that is what it is.
bool refreshOne(JSContext *ctx, JSValueConst item) {
    Val fn(ctx, get(ctx, item, A.refresh));
    if (fn.exc()) return false;
    JSValue r;
    if (sameObject(fn.v, g_nativeEventRefresh)) r = eventRefresh(ctx, item, 0, nullptr);
    else if (sameObject(fn.v, g_nativeCeRefresh)) r = ceRefresh(ctx, item, 0, nullptr);
    else r = JS_Call(ctx, fn.v, item, 0, nullptr);
    if (JS_IsException(r)) return false;
    JS_FreeValue(ctx, r);
    return true;
}

// Stock Game_Map.refresh()
JSValue mapRefresh(JSContext *ctx, JSValueConst map, int, JSValueConst *) {
    int s1 = isStock(ctx, map, A.events, g_stock.mapEvents);
    int s2 = s1 > 0 ? isStock(ctx, map, A.refreshTileEvents, g_stock.refreshTile) : s1;
    if (s2 < 0) return JS_EXCEPTION;
    if (!s2) return JS_Call(ctx, g_stock.mapRefresh, map, 0, nullptr);

    std::vector<JSValue> list;
    if (!collectEvents(ctx, map, list)) { freeAll(ctx, list); return JS_EXCEPTION; }
    for (JSValue e : list) {
        if (!refreshOne(ctx, e)) { freeAll(ctx, list); return JS_EXCEPTION; }
    }
    freeAll(ctx, list);

    {
        Val ces(ctx, get(ctx, map, A.commonEvents));
        if (ces.exc()) return JS_EXCEPTION;
        Val lenVal(ctx, get(ctx, ces.v, A.length));
        if (lenVal.exc()) return JS_EXCEPTION;
        double len;
        if (!asDouble(lenVal.v, len) || len < 0) return JS_ThrowTypeError(ctx, "mv_natives: _commonEvents");
        for (uint32_t i = 0; i < (uint32_t)len; ++i) {
            Val ce(ctx, JS_GetPropertyUint32(ctx, ces.v, i));
            if (ce.exc()) return JS_EXCEPTION;
            if (JS_IsUndefined(ce.v)) continue;   // forEach skips holes
            if (!refreshOne(ctx, ce.v)) return JS_EXCEPTION;
        }
    }

    // refreshTileEvents(): this.events().filter(e => e.isTile())
    if (!collectEvents(ctx, map, list)) { freeAll(ctx, list); return JS_EXCEPTION; }
    JSValue tiles = JS_NewArray(ctx);
    uint32_t count = 0;
    for (JSValue e : list) {
        int tile;
        Val fn(ctx, get(ctx, e, A.isTile));
        if (fn.exc()) { tile = -1; }
        else if (sameObject(fn.v, g_stock.isTile)) {
            // this._tileId > 0 && this._priorityType === 0
            Val tileId(ctx, get(ctx, e, A.tileId));
            Val prio(ctx, get(ctx, e, A.priorityType));
            double t, p;
            if (tileId.exc() || prio.exc()) tile = -1;
            else if (asDouble(tileId.v, t) && asDouble(prio.v, p)) tile = t > 0 && p == 0;
            else {
                Val r(ctx, JS_Call(ctx, fn.v, e, 0, nullptr));
                tile = r.exc() ? -1 : JS_ToBool(ctx, r.v);
            }
        } else {
            Val r(ctx, JS_Call(ctx, fn.v, e, 0, nullptr));
            tile = r.exc() ? -1 : JS_ToBool(ctx, r.v);
        }
        if (tile < 0) { JS_FreeValue(ctx, tiles); freeAll(ctx, list); return JS_EXCEPTION; }
        if (tile) JS_SetPropertyUint32(ctx, tiles, count++, JS_DupValue(ctx, e));
    }
    freeAll(ctx, list);
    if (JS_SetProperty(ctx, map, A.tileEvents, tiles) < 0) return JS_EXCEPTION;
    if (JS_SetProperty(ctx, map, A.needsRefresh, JS_FALSE) < 0) return JS_EXCEPTION;
    return JS_UNDEFINED;
}

void keep(JSContext *ctx, JSValueConst stock, const char *name, JSValue &slot) {
    JSValue v = JS_GetPropertyStr(ctx, stock, name);
    JS_FreeValue(ctx, slot);
    slot = v;
}

// __mvNatives.install(stock) -> {eventRefresh, commonEventRefresh, mapRefresh}
// stock: the verified original JS functions, by short name.
JSValue jsInstall(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_ThrowTypeError(ctx, "mv_natives: stock object");
    initAtoms(ctx);
    JSValueConst s = argv[0];
    keep(ctx, s, "eventRefresh", g_stock.eventRefresh);
    keep(ctx, s, "findProperPageIndex", g_stock.findPage);
    keep(ctx, s, "meetsConditions", g_stock.meets);
    keep(ctx, s, "event", g_stock.eventData);
    keep(ctx, s, "switchesValue", g_stock.switchesValue);
    keep(ctx, s, "variablesValue", g_stock.variablesValue);
    keep(ctx, s, "selfSwitchesValue", g_stock.selfValue);
    keep(ctx, s, "mapRefresh", g_stock.mapRefresh);
    keep(ctx, s, "mapEvents", g_stock.mapEvents);
    keep(ctx, s, "refreshTileEvents", g_stock.refreshTile);
    keep(ctx, s, "isTile", g_stock.isTile);
    keep(ctx, s, "commonEventRefresh", g_stock.ceRefresh);
    keep(ctx, s, "commonEventIsActive", g_stock.ceIsActive);
    keep(ctx, s, "commonEventEvent", g_stock.ceEvent);

    // Olivia_MetaControls value hooks (installer passes them only when verified).
    if (g_dataSystemAtom == JS_ATOM_NULL) g_dataSystemAtom = JS_NewAtom(ctx, "$dataSystem");
    JSValue olivia = JS_GetPropertyStr(ctx, s, "oliviaMeta");
    if (JS_IsObject(olivia)) {
        struct { ValueHook *h; bool vars; const char *inner, *orig, *key, *names; JSCFunction *fn; } hooks[] = {
            {&g_swHook, false, "switchesValue", "switchesOrig", "___Game_Switches_value___", "switches", switchHookValue},
            {&g_varHook, true, "variablesValue", "variablesOrig", "___Game_Variables_value___", "variables", variableHookValue},
        };
        for (auto &e : hooks) {
            ValueHook &h = *e.h;
            h.variables = e.vars;
            keep(ctx, olivia, e.inner, h.inner);
            keep(ctx, olivia, e.orig, h.stockOrig);
            keep(ctx, olivia, "holder", h.holder);
            keep(ctx, olivia, "classify", h.classify);
            if (h.origKey == JS_ATOM_NULL) h.origKey = JS_NewAtom(ctx, e.key);
            if (h.namesKey == JS_ATOM_NULL) h.namesKey = JS_NewAtom(ctx, e.names);
            JS_FreeValue(ctx, h.names);
            h.names = JS_UNDEFINED;
            h.kind.clear();
            if (JS_IsUndefined(h.nativeFn)) h.nativeFn = JS_NewCFunction(ctx, e.fn, "value", 1);
        }
    }
    JS_FreeValue(ctx, olivia);

    if (JS_IsUndefined(g_nativeEventRefresh))
        g_nativeEventRefresh = JS_NewCFunction(ctx, eventRefresh, "refresh", 0);
    if (JS_IsUndefined(g_nativeCeRefresh))
        g_nativeCeRefresh = JS_NewCFunction(ctx, ceRefresh, "refresh", 0);

    JSValue out = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, out, "eventRefresh", JS_DupValue(ctx, g_nativeEventRefresh));
    JS_SetPropertyStr(ctx, out, "commonEventRefresh", JS_DupValue(ctx, g_nativeCeRefresh));
    JS_SetPropertyStr(ctx, out, "mapRefresh", JS_NewCFunction(ctx, mapRefresh, "refresh", 0));
    {
        JSValue interpStock = JS_GetPropertyStr(ctx, s, "interp");
        if (JS_IsObject(interpStock))
            JS_SetPropertyStr(ctx, out, "interp", installInterpNatives(ctx, interpStock));
        JS_FreeValue(ctx, interpStock);
    }
    {
        JSValue spriteStock = JS_GetPropertyStr(ctx, s, "sprite");
        if (JS_IsObject(spriteStock))
            JS_SetPropertyStr(ctx, out, "sprite", installSpriteNatives(ctx, spriteStock));
        JS_FreeValue(ctx, spriteStock);
    }
    if (!JS_IsUndefined(g_swHook.nativeFn)) {
        JS_SetPropertyStr(ctx, out, "switchesValue", JS_DupValue(ctx, g_swHook.nativeFn));
        JS_SetPropertyStr(ctx, out, "variablesValue", JS_DupValue(ctx, g_varHook.nativeFn));
    }
    return out;
}

JSValue jsLog(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    if (g_log && argc > 0) {
        const char *s = JS_ToCString(ctx, argv[0]);
        if (s) {
            char buf[512];
            std::snprintf(buf, sizeof(buf), "[mv-natives] %s\n", s);
            g_log(buf);
            JS_FreeCString(ctx, s);
        }
    }
    return JS_UNDEFINED;
}

} // namespace

int nativeSwitchValue(JSContext *ctx, JSValueConst switches, JSValueConst id) {
    return switchValue(ctx, switches, id);
}
int nativeVariableValue(JSContext *ctx, JSValueConst vars, JSValueConst id, JSValue &out) {
    return variableValue(ctx, vars, id, out);
}

void install(JSContext *ctx, LogFn log) {
    g_log = log;
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue n = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, n, "install", JS_NewCFunction(ctx, jsInstall, "install", 1));
    JS_SetPropertyStr(ctx, n, "log", JS_NewCFunction(ctx, jsLog, "log", 1));
    JS_DefinePropertyValueStr(ctx, g, "__mvNatives", n, JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, g);
}

} // namespace mv_natives
