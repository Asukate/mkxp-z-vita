// mz_adapter_late.js — QuickRPG runtime MZ compatibility (shipped in VPK).
// Loaded AFTER rmmz_*.js + plugins.js, BEFORE SceneManager.run(Scene_Boot).
//
// Runtime-only MZ canvas compatibility. Deliberately unsupported here:
//   - Effekseer effects (needs WebGL context + wasm): DISABLED, reported.
//   - Compressed string saves use the game-relative filesystem driver.
//   - WOFF fonts (stb_truetype): runtime substitutes a TTF face, reported.
(function() {
"use strict";
const G = globalThis;
G.__mzlog = G.__mzlog || [];
const log = m => G.__mzlog.push("[adapter-late] " + m);
G.__mzproto = {
    effekseer: "DISABLED-unsupported (needs WebGL+wasm)",
    saves: "filesystem (compressed strings, game-relative save/.mz-store)",
    fonts: "substituted (WOFF unsupported, runtime TTF under MZ family names)"
};

// --- Effekseer native vitaGL bridge (with graceful null fallback) ------
const nativeEfk = G.__hrpgEfk;
const hasNativeEfk = !!(nativeEfk && typeof nativeEfk.init === "function");
if (hasNativeEfk) {
    G.__mzproto.effekseer = "native vitaGL (Effekseer 170e)";
    G.effekseer = {
        initRuntime: function(_wasmPath, onLoad, onError) {
            if (nativeEfk.init()) {
                if (typeof onLoad === "function") onLoad();
            } else {
                if (typeof onError === "function") onError("native effekseer init failed");
            }
        },
        createContext: function() {
            if (!nativeEfk.init()) return null;
            const ctxObj = {
                init: function(_gl) {},
                setRestorationOfStatesFlag: function(_flag) {},
                loadEffect: function(url, magnification, onLoad, onError) {
                    const mag = (typeof magnification === "number" && magnification > 0) ? magnification : 1.0;
                    const id = nativeEfk.load(String(url), mag);
                    const effect = { __id: id, isLoaded: id > 0 };
                    if (id > 0) {
                        if (typeof onLoad === "function") onLoad();
                    } else {
                        if (typeof onError === "function") onError("load failed", url);
                    }
                    return effect;
                },
                releaseEffect: function(effect) {
                    if (effect && effect.__id > 0) {
                        nativeEfk.release(effect.__id);
                        effect.__id = 0;
                        effect.isLoaded = false;
                    }
                },
                play: function(effect) {
                    if (!effect || effect.__id <= 0) return null;
                    const hid = nativeEfk.play(effect.__id);
                    if (hid < 0) return null;
                    const handle = {
                        __hid: hid,
                        stop: function() { nativeEfk.stop(this.__hid); },
                        setLocation: function(x, y, z) { nativeEfk.setLocation(this.__hid, x, y, z); },
                        setRotation: function(x, y, z) { nativeEfk.setRotation(this.__hid, x, y, z); },
                        setScale: function(x, y, z) { nativeEfk.setScale(this.__hid, x, y, z); },
                        setSpeed: function(s) { nativeEfk.setSpeed(this.__hid, s); }
                    };
                    Object.defineProperty(handle, "exists", {
                        get: function() { return nativeEfk.exists(this.__hid); },
                        enumerable: true
                    });
                    return handle;
                },
                update: function(deltaFrames) {
                    nativeEfk.update(typeof deltaFrames === "number" ? deltaFrames : 1.0);
                },
                stopAll: function() {
                    if (nativeEfk.stopAll) nativeEfk.stopAll();
                },
                setProjectionMatrix: function(m) {
                    if (m && m.length >= 16) nativeEfk.setProjection(m);
                },
                setCameraMatrix: function(m) {
                    if (m && m.length >= 16) nativeEfk.setCamera(m);
                },
                beginDraw: function() {},
                drawHandle: function(_handle) {},
                endDraw: function() {},
                drawHandleIntoCanvas: function(canvas, handle, vx, vy, vw, vh) {
                    if (canvas && handle && handle.__hid >= 0) {
                        nativeEfk.drawHandle(canvas, handle.__hid, vx | 0, vy | 0, vw | 0, vh | 0);
                    }
                }
            };
            return ctxObj;
        }
    };
    log("window.effekseer := native vitaGL bridge");
} else if ("effekseer" in G) {
    G.effekseer = null;
    log("window.effekseer := null (native effekseer unavailable)");
}
G.indexedDB = { __mzproto: "dummy-capability-only, no persistence" };
log("window.indexedDB := dummy (boot gate only)");

// WebGL gate override: backed by a REAL renderer (pixi-legacy CanvasRenderer
// driving the runtime 2D context), not a fake gl object. Tilemap/WindowLayer
// canvas adapters below complete the picture; effekseer remains disabled.
Utils.canUseWebGL = function() { return true; };
log("Utils.canUseWebGL := true (canvas-via-legacy, real renderer)");

// Repaint pixi's WHITE texture source: it was created during the pixi eval,
// before the color-translation wrapper existed, so a named 'white' fill
// baked in as opaque BLACK. Native hex repaint fixes it for all sprites.
try {
    const whiteSrc = PIXI.Texture.WHITE.baseTexture.resource.source;
    const wx = whiteSrc.getContext("2d");
    wx.fillStyle = "#ffffff";
    wx.fillRect(0, 0, whiteSrc.width, whiteSrc.height);
    PIXI.Texture.WHITE.baseTexture.update();
    log("PIXI.Texture.WHITE repainted (#ffffff)");
} catch (e) {
    log("WHITE repaint FAILED: " + (e && e.message));
}

// The boot key inventory is synchronous; localforage's driver selection is
// asynchronous and must not hold Scene_Boot open without a browser backend.
(function installFileDriver() {
    const storage = G.__vitaMzFileStore;
    const bootStore = storage.create(localforage.config());
    StorageManager.updateForageKeys = function() {
        this._forageKeys = bootStore.keysSync();
        this._forageKeysUpdated = true;
        return Promise.resolve(0);
    };
    // Skip browser-IndexedDB forageTestKey double-write and redundant full-dir
    // scans on every save: vitaMzFiles writes directly to the local filesystem.
    StorageManager.saveToForage = function(saveName, zip) {
        const key = this.forageKey(saveName);
        return localforage.setItem(key, zip).then(() => {
            if (!Array.isArray(this._forageKeys)) {
                this._forageKeys = bootStore.keysSync();
            } else if (this._forageKeys.indexOf(key) < 0) {
                this._forageKeys.push(key);
                this._forageKeys.sort();
            }
            this._forageKeysUpdated = true;
        });
    };
    log("StorageManager forage keys := game filesystem (direct save)");
    // Complete the unsupported browser driver's initial rejection before
    // selecting files. Start Scene_Boot only after this promise settles.
    G.__vitaMzFilesReady = Promise.resolve(localforage._driverSet)
        .catch(() => {})
        .then(() => localforage.defineDriver(storage.driver))
        .then(() => localforage.setDriver("vitaMzFiles"))
        .then(() => localforage.ready())
        .then(() => log("localforage driver := vitaMzFiles"));
})();

// FontFace state-machine stub: the real raster font is provided by the
// runtime (canvas2d loadFont under the MZ family name). This only lets
// FontManager.startLoading resolve instead of throwing.
G.FontFace = function(family, source) {
    this.family = family;
    this.source = source;
    this.status = "loaded";
};
G.FontFace.prototype.load = function() { return Promise.resolve(this); };
if (document.fonts && !document.fonts.add) {
    document.fonts.add = function() {};
    log("document.fonts.add stubbed");
}
// window.location.href: the runtime provides location without href; MZ's
// Utils.isLocal (used by WebAudio loading) calls href.startsWith.
// Files ARE local, so a file: URL is the honest value.
if (!window.location.href) {
    window.location.href = "file:///index.html";
    log("window.location.href := file:///index.html (isLocal=true)");
}
// document.createElementNS: absent natively; pixi's canvas-graphics pattern
// path calls it unguarded (the call itself throws). Returning null engages
// pixi's BUILT-IN fallback (pattern matrix disabled, fills still paint).
// Solid fills (all stock MZ uses: ScreenSprite fades/flashes) render
// correctly since alignment is irrelevant for uniform colors. True texture
// fills would misalign: documented limitation, not a crash.
if (typeof document.createElementNS !== "function") {
    document.createElementNS = function() { return null; };
    log("document.createElementNS := null-stub (pattern-matrix off, solids fine)");
}
// document.getElementById: the runtime DOM doesn't track element ids.
// Without this, Graphics.endLoading (called by printError) throws and
// masks every real engine error with a double fault. null = no spinner.
if (typeof document.getElementById !== "function") {
    document.getElementById = function() { return null; };
    log("document.getElementById := null-stub (error path unmasked)");
}
// document.body.addEventListener: real EventTarget method. Plugins attach
// key handlers here (bunchastuff's F12 guard). No-op: the probe injects
// input via Input._currentState, not DOM events.
if (document.body && typeof document.body.addEventListener !== "function") {
    document.body.addEventListener = function() {};
    document.body.removeEventListener = function() {};
    log("document.body.addEventListener := no-op (input via Input state)");
}
// window.self: standard Window alias (Worker-safe global). OrangeGreenworks
// references bare `self` at load; without it the plugin fails to parse-run.
if (typeof self === "undefined" && typeof globalThis !== "undefined") {
    globalThis.self = globalThis;
    log("globalThis.self := globalThis (Window alias)");
}
// spy: record which families MZ requests
if (typeof FontManager !== "undefined") {
    const _load = FontManager.load.bind(FontManager);
    G.__mzFontRequests = [];
    FontManager.load = function(family, filename) {
        G.__mzFontRequests.push(family + " <- " + filename);
        return _load(family, filename);
    };
}

// --- canvas helpers ----------------------------------------------------
function ctxOf(renderer) {
    if (renderer && renderer.context) return renderer.context;
    return Graphics._canvas.getContext("2d");
}

// --- Tilemap.Layer canvas rendering ------------------------------------
// setNumber IS the image index (tilemap combines images[i] into internal
// texture i>>2, quadrant (i%2,(i>>1)%2); the vertex builder inverts the
// same mapping). So each element draws directly from _images[setNumber].
Tilemap.Layer.prototype.setBitmaps = function(bitmaps) {
    this._bitmaps = bitmaps; // keep for canvas readiness (stock drops this)
    this._images = bitmaps.map(bitmap => bitmap.image || bitmap.canvas);
    this._needsTexturesUpdate = true;
};
Tilemap.Layer.prototype.isReady = function() {
    if (!this._bitmaps || this._bitmaps.length === 0) return false;
    for (const b of this._bitmaps) {
        if (!b || !b.isReady()) return false;
    }
    return true;
};
Tilemap.Layer.prototype._renderCanvas = function(renderer) {
    const elements = this._elements;
    if (!this.visible || this.worldAlpha <= 0 || elements.length === 0) return;
    const images = this._images;
    const ctx = ctxOf(renderer);
    const wt = this.worldTransform;
    ctx.save();
    ctx.setTransform(wt.a, wt.b, wt.c, wt.d, wt.tx, wt.ty);
    ctx.globalAlpha = this.worldAlpha;
    let drawn = 0;
    for (let i = 0; i < elements.length; i++) {
        const el = elements[i];
        if (el[0] < 0) {
            // shadow quad: stock GL shader emits vec4(0,0,0,0.5) for
            // textureId < 0. Exact match, in layer space.
            ctx.fillStyle = "rgba(0,0,0,0.5)";
            ctx.fillRect(el[3], el[4], el[5], el[6]);
            drawn++;
            continue;
        }
        const img = images[el[0]];
        if (!img) continue;
        try {
            ctx.drawImage(img, el[1], el[2], el[5], el[6], el[3], el[4], el[5], el[6]);
            drawn++;
        } catch (e) {
            G.__mzTileError = (e && e.message) + " set=" + el[0];
            break;
        }
    }
    ctx.restore();
    G.__mzTileDrawn = drawn;
    G.__mzTileElements = elements.length;
};
// Stock render() is WebGL-only; under the canvas renderer the traversal
// uses _renderCanvas, so make render() a harmless no-op there.
Tilemap.Layer.prototype.render = function(renderer) {
    if (renderer instanceof PIXI.CanvasRenderer) return;
    throw new Error("mzproto: Tilemap.Layer WebGL render called (no GL)");
};

// --- WindowLayer canvas rendering ---------------------------------------
// Stock MZ overrides render() using WebGL stencil masking so upper windows
// occlude lower overlapping windows (e.g. Window_BattleEnemy over
// Window_BattleSkill). On 2D canvas without stencil, draw windows back-to-front
// (0 .. len-1). When two or more visible open windows overlap, composite via a
// reusable _tempCanvas and clearRect each window's rect before drawing it —
// exact match to WebGL stencil with zero extra cost when windows don't overlap.
const _wlWins = [];
const _wlRects = [];
const _wlStripsA = [];
const _wlStripsB = [];
// Exact axis-aligned rectangle subtraction: returns non-overlapping visible
// strips of [x0,y0,x1,y1] after subtracting all occluders at indices > idx.
// Returns null if strip count exceeds maxStrips (caller falls back to _tempCanvas).
function _wlVisibleStrips(idx, count, rects, maxStrips) {
    let cur = _wlStripsA;
    let nxt = _wlStripsB;
    cur.length = 0;
    const bx0 = rects[idx * 4], by0 = rects[idx * 4 + 1];
    const bx1 = rects[idx * 4 + 2], by1 = rects[idx * 4 + 3];
    cur.push(bx0, by0, bx1, by1);
    for (let j = idx + 1; j < count; j++) {
        const ox0 = rects[j * 4], oy0 = rects[j * 4 + 1];
        const ox1 = rects[j * 4 + 2], oy1 = rects[j * 4 + 3];
        if (ox0 >= bx1 || ox1 <= bx0 || oy0 >= by1 || oy1 <= by0) continue;
        nxt.length = 0;
        for (let k = 0; k < cur.length; k += 4) {
            const x0 = cur[k], y0 = cur[k + 1], x1 = cur[k + 2], y1 = cur[k + 3];
            if (ox0 >= x1 || ox1 <= x0 || oy0 >= y1 || oy1 <= y0) {
                nxt.push(x0, y0, x1, y1);
                continue;
            }
            const cx0 = ox0 > x0 ? ox0 : x0;
            const cx1 = ox1 < x1 ? ox1 : x1;
            const cy0 = oy0 > y0 ? oy0 : y0;
            const cy1 = oy1 < y1 ? oy1 : y1;
            if (cy0 > y0) nxt.push(x0, y0, x1, cy0);
            if (cy1 < y1) nxt.push(x0, cy1, x1, y1);
            if (cx0 > x0) nxt.push(x0, cy0, cx0, cy1);
            if (cx1 < x1) nxt.push(cx1, cy0, x1, cy1);
            if (nxt.length > maxStrips * 4) return null;
        }
        const tmp = cur; cur = nxt; nxt = tmp;
        if (cur.length === 0) break;
    }
    return cur;
}
function _wlNeedsClip(w) {
    if (w._openness < 255) return true;
    if (w.origin && (w.origin.x !== 0 || w.origin.y !== 0)) return true;
    const cs = w._contentsSprite;
    if (cs && cs.bitmap && (cs.bitmap.width > w.width || cs.bitmap.height > w.height)) return true;
    return false;
}
WindowLayer.prototype.renderCanvas = function(renderer) {
    G.__wlRenderCount = (G.__wlRenderCount || 0) + 1;
    if (!this.visible || this.worldAlpha <= 0 || !this.renderable) return;
    const realCtx = ctxOf(renderer);
    const children = this.children;
    const flush = window.__hrpgDrawFlush;
    const wins = _wlWins;
    const rects = _wlRects;
    wins.length = 0;
    rects.length = 0;
    for (let i = 0; i < children.length; i++) {
        const w = children[i];
        if (w && w._isWindow && w.visible && w.openness > 0 && w.renderCanvas && w.width > 0 && w.height > 0) {
            if (w._hrpgFlushParts) w._hrpgFlushParts();
            const oh = w.height * (w._openness / 255);
            const oy = w.y + (w.height - oh) * 0.5;
            wins.push(w);
            rects.push(w.x, oy, w.x + w.width, oy + oh);
        }
    }
    let overlaps = false;
    for (let i = 0; i < wins.length && !overlaps; i++) {
        const ax0 = rects[i * 4], ay0 = rects[i * 4 + 1], ax1 = rects[i * 4 + 2], ay1 = rects[i * 4 + 3];
        for (let j = i + 1; j < wins.length; j++) {
            if (ax0 < rects[j * 4 + 2] && ax1 > rects[j * 4] &&
                ay0 < rects[j * 4 + 3] && ay1 > rects[j * 4 + 1]) {
                overlaps = true;
                break;
            }
        }
    }
    const lwt = this.worldTransform;
    // Direct occlusion-clipped rendering: avoids allocating an 816x624 _tempCanvas
    // FBO and triple GXM render-target switches (targets=3.0 -> 1.0) while producing
    // mathematically identical pixels to _tempCanvas + clearRect.
    let useDirectOverlap = false;
    if (overlaps && !G.__hrpgForceWlTempCanvas && this.worldAlpha >= 0.999) {
        useDirectOverlap = true;
        for (let i = 0; i < wins.length; i++) {
            if (_wlVisibleStrips(i, wins.length, rects, 8) === null) {
                useDirectOverlap = false;
                break;
            }
        }
    }
    if (useDirectOverlap) {
        for (let i = 0; i < wins.length; i++) {
            const win = wins[i];
            const strips = _wlVisibleStrips(i, wins.length, rects, 8);
            if (!strips || strips.length === 0) continue;
            const rx0 = rects[i * 4], ry0 = rects[i * 4 + 1], rx1 = rects[i * 4 + 2], ry1 = rects[i * 4 + 3];
            const fullVisible = strips.length === 4 &&
                strips[0] === rx0 && strips[1] === ry0 && strips[2] === rx1 && strips[3] === ry1;
            if (fullVisible && !_wlNeedsClip(win)) {
                win.renderCanvas(renderer);
            } else {
                for (let k = 0; k < strips.length; k += 4) {
                    const sx0 = strips[k], sy0 = strips[k + 1], sx1 = strips[k + 2], sy1 = strips[k + 3];
                    if (sx1 <= sx0 || sy1 <= sy0) continue;
                    if (flush) flush();
                    realCtx.save();
                    realCtx.setTransform(lwt.a, lwt.b, lwt.c, lwt.d, lwt.tx, lwt.ty);
                    realCtx.beginPath();
                    realCtx.rect(sx0, sy0, sx1 - sx0, sy1 - sy0);
                    realCtx.clip();
                    win.renderCanvas(renderer);
                    if (flush) flush();
                    realCtx.restore();
                }
            }
            G.__wlWinCount = (G.__wlWinCount || 0) + 1;
        }
    } else if (overlaps) {
        if (flush) flush();
        const gw = Graphics.width || 816;
        const gh = Graphics.height || 624;
        if (!this._tempCanvas) this._tempCanvas = document.createElement("canvas");
        if (this._tempCanvas.width !== gw) this._tempCanvas.width = gw;
        if (this._tempCanvas.height !== gh) this._tempCanvas.height = gh;
        let bx0 = gw, by0 = gh, bx1 = 0, by1 = 0;
        for (let i = 0; i < wins.length; i++) {
            const x0 = Math.floor(lwt.tx + rects[i * 4]) - 2;
            const y0 = Math.floor(lwt.ty + rects[i * 4 + 1]) - 2;
            const x1 = Math.ceil(lwt.tx + rects[i * 4 + 2]) + 2;
            const y1 = Math.ceil(lwt.ty + rects[i * 4 + 3]) + 2;
            if (x0 < bx0) bx0 = x0;
            if (y0 < by0) by0 = y0;
            if (x1 > bx1) bx1 = x1;
            if (y1 > by1) by1 = y1;
        }
        if (bx0 < 0) bx0 = 0;
        if (by0 < 0) by0 = 0;
        if (bx1 > gw) bx1 = gw;
        if (by1 > gh) by1 = gh;
        let bw = bx1 - bx0, bh = by1 - by0;
        if (bw <= 0 || bh <= 0) { bx0 = 0; by0 = 0; bw = gw; bh = gh; }
        const tctx = this._tempCanvas.getContext("2d");
        tctx.save();
        tctx.setTransform(1, 0, 0, 1, 0, 0);
        tctx.clearRect(bx0, by0, bw, bh);
        renderer.context = tctx;
        for (let i = 0; i < wins.length; i++) {
            const win = wins[i];
            const rx0 = rects[i * 4], ry0 = rects[i * 4 + 1], rx1 = rects[i * 4 + 2], ry1 = rects[i * 4 + 3];
            let needClear = false;
            for (let j = 0; j < i; j++) {
                if (rx0 < rects[j * 4 + 2] && rx1 > rects[j * 4] &&
                    ry0 < rects[j * 4 + 3] && ry1 > rects[j * 4 + 1]) {
                    needClear = true;
                    break;
                }
            }
            const clip = _wlNeedsClip(win);
            if (needClear || clip) {
                if (flush) flush();
                tctx.save();
                tctx.setTransform(lwt.a, lwt.b, lwt.c, lwt.d, lwt.tx, lwt.ty);
                if (needClear) tctx.clearRect(rx0, ry0, rx1 - rx0, ry1 - ry0);
                if (clip) {
                    tctx.beginPath();
                    tctx.rect(rx0, ry0, rx1 - rx0, ry1 - ry0);
                    tctx.clip();
                }
                win.renderCanvas(renderer);
                if (flush) flush();
                tctx.restore();
            } else {
                win.renderCanvas(renderer);
            }
            G.__wlWinCount = (G.__wlWinCount || 0) + 1;
        }
        if (flush) flush();
        tctx.restore();
        renderer.context = realCtx;
        realCtx.save();
        realCtx.setTransform(1, 0, 0, 1, 0, 0);
        realCtx.globalCompositeOperation = "source-over";
        realCtx.globalAlpha = this.worldAlpha;
        realCtx.drawImage(this._tempCanvas, bx0, by0, bw, bh, bx0, by0, bw, bh);
        realCtx.restore();
    } else {
        for (let i = 0; i < wins.length; i++) {
            const win = wins[i];
            if (_wlNeedsClip(win)) {
                const rx0 = rects[i * 4], ry0 = rects[i * 4 + 1], rx1 = rects[i * 4 + 2], ry1 = rects[i * 4 + 3];
                if (flush) flush();
                realCtx.save();
                realCtx.setTransform(lwt.a, lwt.b, lwt.c, lwt.d, lwt.tx, lwt.ty);
                realCtx.beginPath();
                realCtx.rect(rx0, ry0, rx1 - rx0, ry1 - ry0);
                realCtx.clip();
                win.renderCanvas(renderer);
                if (flush) flush();
                realCtx.restore();
            } else {
                win.renderCanvas(renderer);
            }
            G.__wlWinCount = (G.__wlWinCount || 0) + 1;
        }
    }
    wins.length = 0;
    rects.length = 0;
    for (let i = 0; i < children.length; i++) {
        const child = children[i];
        if (child && !child._isWindow && child.renderCanvas) {
            child.renderCanvas(renderer);
        }
    }
};
WindowLayer.prototype.renderCanvas.__hrpgBatchSafe = true;
WindowLayer.prototype.render = function(renderer) {
    if (renderer instanceof PIXI.CanvasRenderer) return;
    throw new Error("mzproto: WindowLayer WebGL render called (no GL)");
};

// --- MZ Canvas scene snapshot & transition lifetime -----------------------
// MZ Bitmap.snap expects PIXI.RenderTexture+renderer.extract.canvas(), which
// CanvasRenderer does not implement. Reuse the last *presented* frame instead
// of allocating a temporary render texture/FBO (also saves peak memory during
// Menu/Name scene changes). This is one frame old at most.
if (typeof Bitmap !== "undefined" && typeof Bitmap.snap === "function") {
    const stockSnap = Bitmap.snap;
    let reusableBgSnap = null;
    Bitmap.snap = function(stage, targetBitmap) {
        const renderer = Graphics.app && Graphics.app.renderer;
        if (!(renderer instanceof PIXI.CanvasRenderer)) return stockSnap(stage);
        const w = Graphics.width, h = Graphics.height;
        const bitmap = (targetBitmap && targetBitmap.width === w && targetBitmap.height === h)
            ? targetBitmap : new Bitmap(w, h);
        const view = renderer.view || Graphics._canvas;
        if (stage && view && view.width > 0 && view.height > 0) {
            const ctx = bitmap.context;
            ctx.save();
            ctx.setTransform(1, 0, 0, 1, 0, 0);
            ctx.globalCompositeOperation = "copy";
            ctx.globalAlpha = 1;
            ctx.drawImage(view, 0, 0, view.width, view.height, 0, 0, w, h);
            ctx.restore();
        }
        bitmap.baseTexture.update();
        return bitmap;
    };
    if (typeof SceneManager !== "undefined" && typeof SceneManager.snapForBackground === "function") {
        const stockSnapForBg = SceneManager.snapForBackground;
        SceneManager.snapForBackground = function() {
            const renderer = Graphics.app && Graphics.app.renderer;
            if (!(renderer instanceof PIXI.CanvasRenderer) || !this._scene) {
                return stockSnapForBg.apply(this, arguments);
            }
            const w = Graphics.width, h = Graphics.height;
            if (!reusableBgSnap || reusableBgSnap.width !== w || reusableBgSnap.height !== h) {
                if (reusableBgSnap) {
                    const c = reusableBgSnap._canvas || reusableBgSnap.__canvas;
                    try { reusableBgSnap.destroy(); } catch (_) {}
                    if (c && typeof c.__hrpgRelease === "function") c.__hrpgRelease();
                }
                reusableBgSnap = new Bitmap(w, h);
            }
            this._backgroundBitmap = Bitmap.snap(this._scene, reusableBgSnap);
        };
    }
    log("Bitmap.snap := Canvas last-frame copy (reusable FBO)");
}

// The existing native bridge recognizes __vitaSceneGcPending at the end of a
// frame and runs QuickJS GC + low-headroom canvas-mirror trimming. MZ normally
// creates the new scene in the same call that terminates the old one. Instead,
// dispose its completed scene after termination, then collect BEFORE making
// the next map/menu/name scene. MZ's onSceneTerminate keeps a strong _previousScene
// reference until the next scene starts, so explicitly destroy/drop that owner.
// This does not clear ImageManager's live bitmap cache or any audio buffers.
// Provide off-DOM fallback for <canvas id="refresher"> declared in index.html
// (Look Outside's overlayBugFix 1 Hz timer clears it).
if (typeof document !== "undefined" && typeof document.getElementById === "function") {
    const origGetById = document.getElementById.bind(document);
    let refresherCanvas = null;
    document.getElementById = function(id) {
        const el = origGetById(id);
        if (!el && id === "refresher") {
            if (!refresherCanvas) {
                refresherCanvas = document.createElement("canvas");
                refresherCanvas.width = 1;
                refresherCanvas.height = 1;
            }
            return refresherCanvas;
        }
        return el;
    };
}

// Keep a bounded LRU of MZ ImageManager bitmaps across map transfers instead
// of nuking tilesets and Darkness/IconSet bitmaps on every room change.
if (typeof ImageManager !== "undefined" && typeof ImageManager.clear === "function") {
    const stockLoadBitmap = ImageManager.loadBitmap;
    let imgTick = 0;
    const IMG_LRU_MAX_PIXELS = 16 * 1000 * 1000;
    if (typeof stockLoadBitmap === "function") {
        ImageManager.loadBitmap = function() {
            const bm = stockLoadBitmap.apply(this, arguments);
            if (bm) bm.__vitaLastUse = ++imgTick;
            return bm;
        };
    }
    ImageManager.clear = function() {
        const cache = this._cache;
        if (!cache) return;
        const keys = Object.keys(cache);
        let totalPx = 0;
        const entries = [];
        for (let i = 0; i < keys.length; i++) {
            const k = keys[i];
            const bm = cache[k];
            if (!bm) { delete cache[k]; continue; }
            const px = (bm.width > 0 && bm.height > 0) ? (bm.width * bm.height) : 0;
            totalPx += px;
            entries.push({ key: k, bm: bm, px: px, use: bm.__vitaLastUse || 0 });
        }
        if (totalPx <= IMG_LRU_MAX_PIXELS) return;
        entries.sort((a, b) => a.use - b.use);
        let evicted = 0;
        for (let i = 0; i < entries.length && totalPx > IMG_LRU_MAX_PIXELS; i++) {
            const e = entries[i];
            // Prefer keeping tilesets and system sheets (IconSet/Window) hot.
            if (e.key.indexOf("img/system/") === 0) continue;
            const c = e.bm._canvas || e.bm.__canvas;
            try { e.bm.destroy(); } catch (_) {}
            if (c && typeof c.__hrpgRelease === "function") c.__hrpgRelease();
            delete cache[e.key];
            totalPx -= e.px;
            evicted++;
        }
        if (evicted > 0) log("ImageManager.clear LRU evicted=" + evicted + " kept_mpx=" + (totalPx / 1e6).toFixed(1));
    };
    log("ImageManager.clear := bounded LRU (" + (IMG_LRU_MAX_PIXELS / 1e6) + "Mpx)");
}

// Cache recent parsed Map JSON objects in memory so closing Pause or stepping
// back through a door skips SD card re-read and JSON re-parse.
if (typeof DataManager !== "undefined" && typeof DataManager.loadMapData === "function" &&
    !DataManager.__vitaMapCache) {
    DataManager.__vitaMapCache = true;
    const stockLoadMap = DataManager.loadMapData;
    const stockOnLoad = DataManager.onLoad;
    const mapCache = new Map();
    const MAP_CACHE_LIMIT = 4;
    let pendingMapId = 0;
    DataManager.loadMapData = function(mapId) {
        if (mapId > 0) {
            const cached = mapCache.get(mapId);
            if (cached) {
                mapCache.delete(mapId);
                mapCache.set(mapId, cached);
                window.$dataMap = cached;
                pendingMapId = 0;
                return;
            }
            pendingMapId = mapId;
        } else {
            pendingMapId = 0;
        }
        return stockLoadMap.apply(this, arguments);
    };
    if (typeof stockOnLoad === "function") {
        DataManager.onLoad = function(object) {
            const r = stockOnLoad.apply(this, arguments);
            if (object && object === window.$dataMap && pendingMapId > 0) {
                if (mapCache.has(pendingMapId)) mapCache.delete(pendingMapId);
                mapCache.set(pendingMapId, object);
                while (mapCache.size > MAP_CACHE_LIMIT) {
                    mapCache.delete(mapCache.keys().next().value);
                }
                pendingMapId = 0;
            }
            return r;
        };
    }
    log("DataManager.loadMapData := 4-map in-memory LRU cache");
}

function releaseMzSceneCanvases(node, depth) {
    if (!node || depth > 8 || node.__hrpgStashed) return;
    const relBm = (bm) => {
        if (!bm || bm._url) return;
        if (typeof SceneManager !== "undefined" && bm === SceneManager._backgroundBitmap) return;
        const c = bm._canvas || bm.__canvas;
        if (c && typeof c.__hrpgRelease === "function") c.__hrpgRelease();
    };
    if (node._isWindow) {
        relBm(node.contents);
        relBm(node.contentsBack);
        if (node._backSprite) relBm(node._backSprite.bitmap);
        if (node._frameSprite) relBm(node._frameSprite.bitmap);
        if (node._cursorSprite) relBm(node._cursorSprite.bitmap);
    }
    if (node._vitaTileCache && node._vitaTileCache.canvas) {
        const c = node._vitaTileCache.canvas;
        if (typeof c.__hrpgRelease === "function") c.__hrpgRelease();
    }
    if (node.bitmap && !node.bitmap._url) relBm(node.bitmap);
    const ch = node.children;
    if (ch && ch.length) {
        for (let i = 0; i < ch.length; i++) releaseMzSceneCanvases(ch[i], depth + 1);
    }
}

if (typeof SceneManager !== "undefined" &&
    typeof SceneManager.changeScene === "function") {
    const stockChangeScene = SceneManager.changeScene;
    SceneManager.changeScene = function() {
        if (this.__vitaSceneGcWaiting) return;
        if (this.isSceneChanging() && !this.isCurrentSceneBusy() && this._scene) {
            const oldName = this._scene.constructor && this._scene.constructor.name;
            const nextName = this._nextScene && this._nextScene.constructor &&
                             this._nextScene.constructor.name;
            this._scene.terminate();
            this.onSceneTerminate();
            if (this._previousScene) {
                releaseMzSceneCanvases(this._previousScene, 0);
                this._previousScene.destroy();
                this._previousScene = null;
            }
            this._scene = null;
            this.__vitaSceneGcWaiting = true;
            G.__vitaSceneGcPending = true;
            log("MZ scene-gc armed " + oldName + " -> " + nextName);
            return;
        }
        return stockChangeScene.call(this);
    };
    log("SceneManager.changeScene := native GC + immediate canvas release");
}

// Native Effekseer canvas renderer hook for Sprite_Animation.
if (hasNativeEfk && typeof Sprite_Animation !== "undefined") {
    Sprite_Animation.prototype._renderCanvas = function(renderer) {
        if (this._targets.length > 0 && this._handle && this._handle.exists && Graphics.effekseer) {
            if (G.__hrpgDrawFlush) G.__hrpgDrawFlush();
            const view = (renderer && renderer.view) || Graphics._canvas;
            if (!view) return;
            this.setProjectionMatrix(renderer);
            this.setCameraMatrix(renderer);
            const vw = this._viewportSize;
            const vh = this._viewportSize;
            const vx = this._animation.offsetX - vw / 2;
            const vy = this._animation.offsetY - vh / 2;
            const pos = this.targetPosition(renderer);
            Graphics.effekseer.drawHandleIntoCanvas(
                view, this._handle, vx + pos.x, vy + pos.y, vw, vh
            );
        }
    };
    log("Sprite_Animation._renderCanvas := native vitaGL Effekseer");
}
// Native C zlib save/load acceleration: replaces pure-JS pako.deflate/inflate
// (~2.5s post-battle autosave stall) with byte-compatible native zlib (~15ms).
if (typeof StorageManager !== "undefined" &&
    typeof G.__hrpgZlibDeflate === "function" &&
    typeof G.__hrpgZlibInflate === "function") {
    const stockJsonToZip = StorageManager.jsonToZip;
    const stockZipToJson = StorageManager.zipToJson;
    StorageManager.jsonToZip = function(json) {
        return new Promise((resolve, reject) => {
            try {
                const zip = G.__hrpgZlibDeflate(String(json), 1);
                if (typeof zip === "string" && zip.length > 0) {
                    resolve(zip);
                } else {
                    stockJsonToZip.call(this, json).then(resolve, reject);
                }
            } catch (e) {
                stockJsonToZip.call(this, json).then(resolve, reject);
            }
        });
    };
    StorageManager.zipToJson = function(zip) {
        return new Promise((resolve, reject) => {
            try {
                if (zip) {
                    const json = G.__hrpgZlibInflate(String(zip));
                    if (typeof json === "string") {
                        resolve(json);
                        return;
                    }
                }
                stockZipToJson.call(this, zip).then(resolve, reject);
            } catch (e) {
                stockZipToJson.call(this, zip).then(resolve, reject);
            }
        });
    };
    log("StorageManager.jsonToZip/zipToJson := native C zlib");
}

// Post-plugin hooks installed on Scene_Boot.start (after PluginManager loads
// FilterControllerMZ.js, TextPicture.js, etc. and after mv_logic_fast.js).
function installPostPluginMzHooks() {
    if (G.__vitaPostPluginMzInstalled) return;
    G.__vitaPostPluginMzInstalled = true;

    // 1. MZ dirty-map-refresh filter: games with per-frame parallel events that
    // write scratch variables (e.g. Look Outside CE 82 / CE 16 / shadow events)
    // otherwise force a full Game_Map.refresh() across all events 60 times/sec.
    if (typeof Game_Map !== "undefined" && typeof Game_Variables !== "undefined" &&
        typeof Game_Switches !== "undefined" && !G.__hrpgNoMzDirtyRefresh) {
        let watchedVars = null;
        let watchedSwitches = null;
        let disableVarFilter = false;
        let disableSwFilter = false;
        let suppressRefresh = false;

        function rebuildMapWatchSets(map) {
            watchedVars = new Set();
            watchedSwitches = new Set();
            disableVarFilter = false;
            disableSwFilter = false;
            if (typeof $dataCommonEvents !== "undefined" && Array.isArray($dataCommonEvents)) {
                for (let i = 0; i < $dataCommonEvents.length; i++) {
                    const ce = $dataCommonEvents[i];
                    if (ce && (ce.trigger === 1 || ce.trigger === 2) && ce.switchId > 0) {
                        watchedSwitches.add(ce.switchId);
                    }
                }
            }
            const evs = map && typeof map.events === "function" ? map.events() : null;
            if (!evs) { disableVarFilter = true; disableSwFilter = true; return; }
            for (let i = 0; i < evs.length; i++) {
                const ev = evs[i];
                if (!ev || typeof ev.event !== "function") continue;
                const data = ev.event();
                if (!data || !Array.isArray(data.pages)) continue;
                for (let p = 0; p < data.pages.length; p++) {
                    const page = data.pages[p];
                    if (!page) continue;
                    const c = page.conditions;
                    if (c) {
                        if (c.switch1Valid && c.switch1Id > 0) watchedSwitches.add(c.switch1Id);
                        if (c.switch2Valid && c.switch2Id > 0) watchedSwitches.add(c.switch2Id);
                        if (c.variableValid && c.variableId > 0) watchedVars.add(c.variableId);
                    }
                    const list = page.list;
                    if (Array.isArray(list)) {
                        for (let k = 0; k < list.length; k++) {
                            const cmd = list[k];
                            if (!cmd || (cmd.code !== 108 && cmd.code !== 408)) continue;
                            const txt = cmd.parameters && cmd.parameters[0];
                            if (typeof txt === "string" && txt.indexOf("\\TE{") >= 0) {
                                if (txt.indexOf("$gameVariables") >= 0 || /\\v\[/i.test(txt)) disableVarFilter = true;
                                if (txt.indexOf("$gameSwitches") >= 0 || /\\s\[/i.test(txt)) disableSwFilter = true;
                            }
                        }
                    }
                }
            }
        }

        const origMapSetup = Game_Map.prototype.setup;
        Game_Map.prototype.setup = function(mapId) {
            const r = origMapSetup.apply(this, arguments);
            rebuildMapWatchSets(this);
            return r;
        };
        if (typeof Scene_Map !== "undefined" && typeof Scene_Map.prototype.onMapLoaded === "function") {
            const origOnMapLoaded = Scene_Map.prototype.onMapLoaded;
            Scene_Map.prototype.onMapLoaded = function() {
                if (window.$gameMap) rebuildMapWatchSets(window.$gameMap);
                return origOnMapLoaded.apply(this, arguments);
            };
        }
        const origReqRefresh = Game_Map.prototype.requestRefresh;
        Game_Map.prototype.requestRefresh = function() {
            if (suppressRefresh) return;
            return origReqRefresh.apply(this, arguments);
        };
        const origVarSet = Game_Variables.prototype.setValue;
        Game_Variables.prototype.setValue = function(variableId, value) {
            if (disableVarFilter || watchedVars === null) {
                return origVarSet.call(this, variableId, value);
            }
            const prev = this._data[variableId];
            suppressRefresh = true;
            let r;
            try { r = origVarSet.call(this, variableId, value); }
            finally { suppressRefresh = false; }
            if (this._data[variableId] !== prev && watchedVars.has(variableId) && window.$gameMap) {
                $gameMap.requestRefresh();
            }
            return r;
        };
        const origSwSet = Game_Switches.prototype.setValue;
        Game_Switches.prototype.setValue = function(switchId, value) {
            if (disableSwFilter || watchedSwitches === null) {
                return origSwSet.call(this, switchId, value);
            }
            const prev = !!this._data[switchId];
            suppressRefresh = true;
            let r;
            try { r = origSwSet.call(this, switchId, value); }
            finally { suppressRefresh = false; }
            if (!!this._data[switchId] !== prev && watchedSwitches.has(switchId) && window.$gameMap) {
                $gameMap.requestRefresh();
            }
            return r;
        };
        if (typeof Game_SelfSwitches !== "undefined" &&
            typeof Game_SelfSwitches.prototype.setValue === "function") {
            const origSelfSwSet = Game_SelfSwitches.prototype.setValue;
            Game_SelfSwitches.prototype.setValue = function(key, value) {
                const prev = !!this._data[key];
                const next = !!value;
                if (prev === next) {
                    suppressRefresh = true;
                    try { return origSelfSwSet.call(this, key, value); }
                    finally { suppressRefresh = false; }
                }
                return origSelfSwSet.call(this, key, value);
            };
        }
        log("MZ dirty-map-refresh filter := on (post-plugin)");
    }

    // 2. TextPicture optimization: official MZ TextPicture.js sets
    // mzkp_textChanged=true on every Show Picture call even when resolved text
    // is identical, and allocates/destroys a full Window_Base + Bitmap on every
    // rebuild (e.g. Look Outside CE 146/145 running at 4 Hz for HUD meters).
    if (typeof Sprite_Picture !== "undefined" && typeof Window_Base !== "undefined" &&
        typeof Sprite_Picture.prototype.updateBitmap === "function" &&
        !G.__hrpgNoTextPictureFast) {
        let tpWin = null;
        let tpMeasureBm = null;
        function getTpWin() {
            if (!tpWin) {
                tpMeasureBm = new Bitmap(1, 1);
                tpWin = new Window_Base(new Rectangle(0, 0, 1, 1));
                tpWin.padding = 0;
                tpWin.contents = tpMeasureBm;
                tpWin.createContents = function() {
                    const w = Math.max(1, this.contentsWidth());
                    const h = Math.max(1, this.contentsHeight());
                    const bm = new Bitmap(w, h);
                    const cv = bm._canvas || bm.__canvas;
                    if (w * h <= 600000 && cv && typeof cv.__hrpgSetPreferCpu === "function") {
                        cv.__hrpgSetPreferCpu(true);
                    }
                    this.contents = bm;
                    this.resetFontSettings();
                };
            }
            if (!tpWin.contents) tpWin.contents = tpMeasureBm;
            return tpWin;
        }
        const origPicUpdateBitmap = Sprite_Picture.prototype.updateBitmap;
        Sprite_Picture.prototype.updateBitmap = function() {
            const picture = this.picture();
            if (picture && picture.name() === "" && picture.mzkp_text) {
                const text = picture.mzkp_text;
                const win = getTpWin();
                const resolved = win.convertEscapeCharacters(text);
                if (this._pictureName === "" && this.bitmap &&
                    this.bitmap.mzkp_isTextPicture &&
                    this.__vitaTpResolved === resolved) {
                    this.mzkp_text = text;
                    picture.mzkp_textChanged = false;
                    return origPicUpdateBitmap.call(this);
                }
                if (this.mzkp_text !== text || picture.mzkp_textChanged ||
                    !this.bitmap || !this.bitmap.mzkp_isTextPicture) {
                    if (this.bitmap && this.bitmap.mzkp_isTextPicture) {
                        const oldC = this.bitmap._canvas || this.bitmap.__canvas;
                        try { this.bitmap.destroy(); } catch (_) {}
                        if (oldC && typeof oldC.__hrpgRelease === "function") oldC.__hrpgRelease();
                    }
                    const size = win.textSizeEx(text);
                    win.padding = 0;
                    win.move(0, 0, Math.max(1, size.width), Math.max(1, size.height));
                    win.createContents();
                    win.drawTextEx(text, 0, 0, 0);
                    const bm = win.contents;
                    win.contents = tpMeasureBm;
                    bm.mzkp_isTextPicture = true;
                    this._pictureName = "";
                    this.visible = true;
                    this.bitmap = bm;
                    this.mzkp_text = text;
                    this.__vitaTpResolved = resolved;
                    picture.mzkp_textChanged = false;
                    return origPicUpdateBitmap.call(this);
                }
            } else {
                this.__vitaTpResolved = null;
            }
            return origPicUpdateBitmap.call(this);
        };
        log("TextPicture := reusable Window_Base + unchanged-text skip (post-plugin)");
    }

    // 3. Bake stock MZ Window._refreshBack (stretched base + tiled 96x96 pattern
    // + color tone) into a single preferCpu Bitmap, hiding the per-frame
    // TilingSprite child (~45 quads + 0.5 Mpx extra full-screen overdraw/window).
    if (typeof Window !== "undefined" && Window.prototype &&
        typeof Window.prototype._refreshBack === "function" && !G.__hrpgNoBakeMzBack) {
        const origRb = Window.prototype._refreshBack;
        const rbSrc = Function.prototype.toString.call(origRb).replace(/\s+/g, "");
        if (rbSrc.indexOf("tilingSprite.setFrame(0,96,96,96)") !== -1 &&
            rbSrc.indexOf("sprite.setColorTone(this._colorTone)") !== -1) {
            Window.prototype._refreshBack = function() {
                const m = this._margin;
                const w = Math.max(0, this._width - m * 2);
                const h = Math.max(0, this._height - m * 2);
                const sprite = this._backSprite;
                const tilingSprite = sprite && sprite.children && sprite.children[0];
                const skin = this._windowskin;
                if (!sprite || !tilingSprite || w <= 0 || h <= 0 || w * h > 600000 ||
                    !skin || !skin.isReady() || skin.width < 96 || skin.height < 192) {
                    if (tilingSprite) tilingSprite.visible = true;
                    return origRb.call(this);
                }
                const tone = this._colorTone;
                const t0 = tone ? (tone[0] | 0) : 0;
                const t1 = tone ? (tone[1] | 0) : 0;
                const t2 = tone ? (tone[2] | 0) : 0;
                const t3 = tone ? (tone[3] | 0) : 0;
                if (t3 !== 0) {
                    tilingSprite.visible = true;
                    return origRb.call(this);
                }
                const prev = sprite.bitmap;
                if (prev && prev.__hrpgBakedBack &&
                    prev.__hrpgBW === w && prev.__hrpgBH === h &&
                    prev.__hrpgBSkin === skin &&
                    prev.__hrpgBT0 === t0 && prev.__hrpgBT1 === t1 && prev.__hrpgBT2 === t2) {
                    sprite.setFrame(0, 0, w, h);
                    sprite.move(m, m);
                    sprite.scale.x = 1;
                    sprite.scale.y = 1;
                    tilingSprite.visible = false;
                    return;
                }
                const bm = new Bitmap(w, h);
                const cv = bm._canvas || bm.__canvas;
                if (cv && typeof cv.__hrpgSetPreferCpu === "function") cv.__hrpgSetPreferCpu(true);
                bm.blt(skin, 0, 0, 95, 95, 0, 0, w, h);
                for (let y = 0; y < h; y += 96) {
                    const dh = Math.min(96, h - y);
                    for (let x = 0; x < w; x += 96) {
                        const dw = Math.min(96, w - x);
                        bm.blt(skin, 0, 96, dw, dh, x, y, dw, dh);
                    }
                }
                let bakedTone = true;
                if (t0 !== 0 || t1 !== 0 || t2 !== 0) {
                    const bctx = bm._context;
                    if (bctx && typeof bctx.__hrpgAdjustTone === "function") {
                        bctx.__hrpgAdjustTone(t0, t1, t2);
                        if (bm._baseTexture && typeof bm._baseTexture.update === "function") {
                            bm._baseTexture.update();
                        }
                    } else if (typeof bm.adjustTone === "function") {
                        bm.adjustTone(t0, t1, t2);
                    } else {
                        bakedTone = false;
                    }
                }
                bm.__hrpgBakedBack = true;
                bm.__hrpgBW = w; bm.__hrpgBH = h; bm.__hrpgBSkin = skin;
                bm.__hrpgBT0 = t0; bm.__hrpgBT1 = t1; bm.__hrpgBT2 = t2;
                sprite.bitmap = bm;
                sprite.setFrame(0, 0, w, h);
                sprite.move(m, m);
                sprite.scale.x = 1;
                sprite.scale.y = 1;
                sprite.setColorTone(bakedTone ? [0, 0, 0, 0] : [t0, t1, t2, 0]);
                tilingSprite.visible = false;
                if (prev && prev.__hrpgBakedBack && prev !== bm) {
                    const pc = prev._canvas || prev.__canvas;
                    try { prev.destroy(); } catch (_) {}
                    if (pc && typeof pc.__hrpgRelease === "function") pc.__hrpgRelease();
                }
            };
            log("Window._refreshBack := baked preferCpu single-quad (post-plugin)");
        }
    }

    // 4. Deferred MZ Window._refreshAllParts / _refreshBack / _refreshFrame /
    // _refreshCursor: Window_Base.initialize triggers loadWindowskin -> move ->
    // updatePadding -> updateTone (2.5-4x full rebuilds per window, plus hidden
    // windows that never open). Coalesce to a single flush right before first
    // visible render, with __hrpgInWinSkin active so custom _refreshFrame
    // bitmaps use cached preferCpu RAM and superseded frame bitmaps release
    // immediately.
    if (typeof Window === "function" && Window.prototype &&
        typeof Window.prototype._refreshAllParts === "function" &&
        typeof Window.prototype.updateTransform === "function" &&
        !G.__hrpgNoLazyMzWindow) {
        const rapSrc = Function.prototype.toString.call(Window.prototype._refreshAllParts).replace(/\s+/g, "");
        if (rapSrc === "function(){this._refreshBack();this._refreshFrame();this._refreshCursor();this._refreshArrows();this._refreshPauseSign();}") {
            const origRefreshAll = Window.prototype._refreshAllParts;
            const origRefreshBack = Window.prototype._refreshBack;
            const origRefreshFrame = Window.prototype._refreshFrame;
            const origRefreshCursor = Window.prototype._refreshCursor;
            const origWinUT = Window.prototype.updateTransform;
            const flushMzWindowParts = function(win) {
                if (!win || win._hrpgFlushingWin || !win.visible || win._openness <= 0 ||
                    win._width <= 0 || win._height <= 0) return;
                if (!win._hrpgPartsDirty && !win._hrpgBackDirty &&
                    !win._hrpgFrameDirty && !win._hrpgCursorDirty) return;
                const doAll = !!win._hrpgPartsDirty;
                const doBack = !!win._hrpgBackDirty;
                const doFrame = !!win._hrpgFrameDirty;
                const doCursor = !!win._hrpgCursorDirty;
                win._hrpgPartsDirty = false;
                win._hrpgBackDirty = false;
                win._hrpgFrameDirty = false;
                win._hrpgCursorDirty = false;
                const prevFrameBm = win._frameSprite && win._frameSprite.bitmap;
                win._hrpgFlushingWin = true;
                G.__hrpgInWinSkin = (G.__hrpgInWinSkin || 0) + 1;
                try {
                    if (doAll) {
                        origRefreshAll.call(win);
                    } else {
                        if (doBack && typeof win._refreshBack === "function") win._refreshBack();
                        if (doFrame && typeof win._refreshFrame === "function") win._refreshFrame();
                        if (doCursor && typeof win._refreshCursor === "function") win._refreshCursor();
                    }
                } finally {
                    G.__hrpgInWinSkin--;
                    win._hrpgFlushingWin = false;
                    const curFrameBm = win._frameSprite && win._frameSprite.bitmap;
                    if (prevFrameBm && curFrameBm !== prevFrameBm && !prevFrameBm._url &&
                        prevFrameBm !== win._windowskin) {
                        const fc = prevFrameBm._canvas || prevFrameBm.__canvas;
                        try { prevFrameBm.destroy(); } catch (_) {}
                        if (fc && typeof fc.__hrpgRelease === "function") fc.__hrpgRelease();
                    }
                }
            };
            Window.prototype._hrpgFlushParts = function() {
                flushMzWindowParts(this);
            };
            Window.prototype._refreshAllParts = function() {
                if (!this._hrpgFlushingWin) {
                    this._hrpgPartsDirty = true;
                    return;
                }
                return origRefreshAll.call(this);
            };
            if (typeof origRefreshBack === "function") {
                Window.prototype._refreshBack = function() {
                    if (!this._hrpgFlushingWin) {
                        this._hrpgBackDirty = true;
                        return;
                    }
                    return origRefreshBack.call(this);
                };
            }
            if (typeof origRefreshFrame === "function") {
                Window.prototype._refreshFrame = function() {
                    if (!this._hrpgFlushingWin) {
                        this._hrpgFrameDirty = true;
                        return;
                    }
                    return origRefreshFrame.call(this);
                };
            }
            if (typeof origRefreshCursor === "function") {
                Window.prototype._refreshCursor = function() {
                    if (!this._hrpgFlushingWin) {
                        this._hrpgCursorDirty = true;
                        return;
                    }
                    return origRefreshCursor.call(this);
                };
            }
            Window.prototype.updateTransform = function() {
                flushMzWindowParts(this);
                return origWinUT.call(this);
            };
            log("Window._refreshAllParts := deferred flush before render (post-plugin)");
        }
    }

    // 5. Stock MZ Sprite_Gauge.updateTargetValue no-op animation fix:
    // Sprite_Gauge.setup() sets this._value = currentValue() before calling
    // updateBitmap(), so isNaN(this._value) is false and stock MZ starts a
    // 20-frame smoothness() animation from V to V — redrawing every gauge
    // 20 identical times on every menu open. Draw once immediately when
    // already at target value; keep full smooth animation on real value changes.
    if (typeof Sprite_Gauge === "function" && Sprite_Gauge.prototype &&
        typeof Sprite_Gauge.prototype.updateTargetValue === "function" &&
        !G.__hrpgNoGaugeFast) {
        const gSrc = Function.prototype.toString.call(Sprite_Gauge.prototype.updateTargetValue).replace(/\s+/g, "");
        if (gSrc === "function(value,maxValue){this._targetValue=value;this._targetMaxValue=maxValue;if(isNaN(this._value)){this._value=value;this._maxValue=maxValue;this.redraw();}else{this._duration=this.smoothness();}}") {
            Sprite_Gauge.prototype.updateTargetValue = function(value, maxValue) {
                this._targetValue = value;
                this._targetMaxValue = maxValue;
                if (isNaN(this._value) || (this._value === value && this._maxValue === maxValue)) {
                    this._value = value;
                    this._maxValue = maxValue;
                    this._duration = 0;
                    this.redraw();
                } else {
                    this._duration = this.smoothness();
                }
            };
            log("Sprite_Gauge.updateTargetValue := skip no-op same-value animation (post-plugin)");
        }
    }

    // 6. Stock MZ Window_Scrollable / Window_Selectable zero-alloc idle update:
    // Stock processWheelScroll allocates Point + Rectangle and inverts
    // worldTransform on every scrollable window every frame even when
    // TouchInput.wheelY === 0. Short-circuit idle wheel/touch checks and
    // empty CGMZ animatedRegions iterators.
    if (!G.__hrpgNoScrollFast) {
        let mzWinFastCount = 0;
        const normSrc = fn => fn ? Function.prototype.toString.call(fn).replace(/\b(?:const|let)\b/g, "var").replace(/\s+/g, "") : "";
        if (typeof Window_Scrollable === "function" && Window_Scrollable.prototype) {
            const ws = Window_Scrollable.prototype;
            if (normSrc(ws.processWheelScroll) === "function(){if(this.isWheelScrollEnabled()&&this.isTouchedInsideFrame()){varthreshold=20;if(TouchInput.wheelY>=threshold){this.smoothScrollDown(1);}if(TouchInput.wheelY<=-threshold){this.smoothScrollUp(1);}}}") {
                const origWheel = ws.processWheelScroll;
                ws.processWheelScroll = function() {
                    const wy = TouchInput.wheelY;
                    if (wy < 20 && wy > -20) return;
                    return origWheel.call(this);
                };
                mzWinFastCount++;
            }
            if (normSrc(ws.processTouchScroll) === "function(){if(this.isTouchScrollEnabled()){if(TouchInput.isTriggered()&&this.isTouchedInsideFrame()){this.onTouchScrollStart();}if(this._scrollTouching){if(TouchInput.isReleased()){this.onTouchScrollEnd();}elseif(TouchInput.isMoved()){this.onTouchScroll();}}}}") {
                const origTouchScroll = ws.processTouchScroll;
                ws.processTouchScroll = function() {
                    if (!this._scrollTouching && !TouchInput.isTriggered()) return;
                    return origTouchScroll.call(this);
                };
                mzWinFastCount++;
            }
        }
        if (typeof Window_Selectable === "function" && Window_Selectable.prototype) {
            const wsel = Window_Selectable.prototype;
            if (normSrc(wsel.processTouch) === "function(){if(this.isOpenAndActive()){if(this.isHoverEnabled()&&TouchInput.isHovered()){this.onTouchSelect(false);}elseif(TouchInput.isTriggered()){this.onTouchSelect(true);}if(TouchInput.isClicked()){this.onTouchOk();}elseif(TouchInput.isCancelled()){this.onTouchCancel();}}}") {
                const origPT = wsel.processTouch;
                wsel.processTouch = function() {
                    if (!this.active || !this.visible || this._openness < 255) return;
                    if (!TouchInput.isHovered() && !TouchInput.isTriggered() &&
                        !TouchInput.isClicked() && !TouchInput.isCancelled()) return;
                    return origPT.call(this);
                };
                mzWinFastCount++;
            }
            if (typeof Window_Scrollable === "function" &&
                normSrc(wsel.update) === "function(){this.processCursorMove();this.processHandling();this.processTouch();Window_Scrollable.prototype.update.call(this);}" &&
                normSrc(Window_Scrollable.prototype.update) === "function(){Window_Base.prototype.update.call(this);this.processWheelScroll();this.processTouchScroll();this.updateSmoothScroll();this.updateScrollAccel();this.updateArrows();this.updateOrigin();}") {
                const origSelUpd = wsel.update;
                wsel.update = function() {
                    if (!this.visible && this._openness <= 0 && !this._opening && !this._closing &&
                        !this.active && !this._scrollTouching && this._scrollDuration === 0 &&
                        this._scrollAccelX === 0 && this._scrollAccelY === 0 &&
                        this._scrollX === this._scrollBaseX && this._scrollY === this._scrollBaseY &&
                        (!this._dimmerSprite || this._dimmerSprite.opacity === 0) &&
                        (!this._innerChildren || this._innerChildren.length === 0) &&
                        (!this.cgmzOpts || !this.cgmzOpts.animatedRegions || this.cgmzOpts.animatedRegions.length === 0)) {
                        return;
                    }
                    return origSelUpd.call(this);
                };
                mzWinFastCount++;
            }
        }
        if (typeof Window_Base === "function" && Window_Base.prototype &&
            typeof Window_Base.prototype.CGMZ_updateAnimatedRegions === "function") {
            const cgmzSrc = normSrc(Window_Base.prototype.CGMZ_updateAnimatedRegions);
            if (cgmzSrc === "function(){for(varregionofthis.cgmzOpts.animatedRegions){this.CGMZ_updateAnimatedRegion(region);}}") {
                Window_Base.prototype.CGMZ_updateAnimatedRegions = function() {
                    const regs = this.cgmzOpts && this.cgmzOpts.animatedRegions;
                    if (!regs || regs.length === 0) return;
                    for (let i = 0; i < regs.length; i++) {
                        this.CGMZ_updateAnimatedRegion(regs[i]);
                    }
                };
                mzWinFastCount++;
            }
        }
        if (mzWinFastCount > 0) log("MZ Window_Scrollable/Selectable idle fast paths := on (" + mzWinFastCount + ")");
    }
    // Hold Scene_Map fade-in briefly while first-tick map visual pictures
    // (e.g. Look Outside Darkness.png) finish async decoding so dark rooms do
    // not flash brightly lit for ~1 s on entry.
    if (typeof Scene_Map === "function" && Scene_Map.prototype &&
        !Scene_Map.prototype.__hrpgFadeHoldWrapped) {
        Scene_Map.prototype.__hrpgFadeHoldWrapped = true;
        const origStartFadeIn = Scene_Map.prototype.startFadeIn;
        Scene_Map.prototype.startFadeIn = function(duration, white) {
            this._hrpgFadeHold = 0;
            return origStartFadeIn.apply(this, arguments);
        };
        const origUpdateFade = Scene_Map.prototype.updateFade;
        Scene_Map.prototype.updateFade = function() {
            if (this._fadeDuration > 0 && this._fadeSign > 0 && this._fadeOpacity >= 220 &&
                typeof ImageManager !== "undefined" && typeof ImageManager.isReady === "function" &&
                !ImageManager.isReady()) {
                this._hrpgFadeHold = (this._hrpgFadeHold || 0) + 1;
                if (this._hrpgFadeHold <= 60) {
                    return;
                }
            }
            return origUpdateFade.apply(this, arguments);
        };
        log("MZ Scene_Map fade-in image readiness hold := on");
    }
}

if (typeof Scene_Boot !== "undefined" && typeof Scene_Boot.prototype.start === "function") {
    const origBootStart = Scene_Boot.prototype.start;
    Scene_Boot.prototype.start = function() {
        installPostPluginMzHooks();
        return origBootStart.apply(this, arguments);
    };
} else {
    installPostPluginMzHooks();
}

// ---- Plugin source rewrites for MZ games ------------------------------------------
// Exact-text swaps applied by evalFile before a plugin runs (MV has its own list
// in mv_plugin_rewrites.js; that file is not loaded for MZ).
//
// PixiApngAndGif (Saihate Station's ApngPicture): apngResourceToTextures turns
// every frame into a full RGBA buffer plus its own canvas up front. op_2.png is
// 62 frames of 816x624, 126 MB of buffers: "Array buffer allocation failed"
// stopped the game loop after New Game (black screen, music still playing).
// __hrpgApngTextures composes frames on demand into one canvas instead.
//
// LL_StandingPicture: catheBootPicture preloads all 55 985x1202 portraits at
// boot and again on every map (about 17 s of the boot, 75 MB of video memory).
// They load when first shown instead.
(function (G) {
    function frameRect(f, W, H) {
        var r = f.rect || { x: 0, y: 0, width: W, height: H };
        return r;
    }
    // Native APNG frames. Short animations (most pictures loop 2-8 full
    // frames) are decoded once into one image texture per frame, so a frame
    // change is only a texture swap. Long ones stay compressed on a player
    // canvas that inflates/composites only the frames it is asked to show.
    G.__hrpgApngCacheBytes = G.__hrpgApngCacheBytes || 10 * 1024 * 1024;
    G.__hrpgApngNative = function (res) {
        if (G.__hrpgNoNativeApng) return null;
        var canvas = document.createElement('canvas');
        var ctx = canvas.getContext('2d');
        if (!ctx || typeof ctx.__hrpgApngLoad !== 'function') return null;
        var info = ctx.__hrpgApngLoad(res.data);
        if (!info) return null;
        var W = info.width, H = info.height, n = info.delays.length;
        canvas.width = W; canvas.height = H;
        var out = { delayTimes: info.delays.slice(), textures: [] };
        var t0 = Date.now();
        if (n * W * H * 2 <= G.__hrpgApngCacheBytes) {
            for (var k = 0; k < n; k++) {
                var fc = document.createElement('canvas');
                fc.width = W; fc.height = H;
                if (!ctx.__hrpgApngShow(k, fc)) { ctx.__hrpgApngForget(); return null; }
                out.textures.push(new PIXI.Texture(PIXI.BaseTexture.from(fc), new PIXI.Rectangle(0, 0, W, H)));
            }
            ctx.__hrpgApngForget();
            canvas.width = 0; canvas.height = 0;
            console.log('[apng] native frames ' + W + 'x' + H + ' n=' + n + ' decoded in ' + (Date.now() - t0) + ' ms');
            return out;
        }
        var base = null, shown = -1;
        function show(k) {
            if (k === shown) return;
            if (!ctx.__hrpgApngShow(k)) return;
            shown = k;
            if (base && typeof base.update === 'function') base.update();
        }
        show(0);
        base = PIXI.BaseTexture.from(canvas);
        info.delays.forEach(function (d, k) {
            var tex = new PIXI.Texture(base, new PIXI.Rectangle(0, 0, W, H));
            Object.defineProperty(out.textures, k, {
                enumerable: true, configurable: true,
                get: function () { show(k); return tex; }
            });
        });
        console.log('[apng] native player ' + W + 'x' + H + ' n=' + n);
        return out;
    };

    G.__hrpgApngTextures = function (U, res) {
        if (!res || !res.data || !U || typeof U.decode !== 'function' || !U.toRGBA8 ||
            typeof U.toRGBA8.decodeImage !== 'function' || typeof U._copyTile !== 'function' ||
            typeof PIXI === 'undefined')
            return null;
        var nat = G.__hrpgApngNative(res);
        if (nat) return nat;
        var img = U.decode(new Uint8Array(res.data));
        var frames = img.frames, W = img.width, H = img.height;
        if (!img.tabs || !img.tabs.acTL || !frames || frames.length < 2 || !(W > 0) || !(H > 0))
            return null;
        if (frames[0].data == null) frames[0].data = img.data;
        var canvas = document.createElement('canvas');
        canvas.width = W; canvas.height = H;
        var ctx = canvas.getContext('2d');
        var comp = new Uint8Array(W * H * 4);
        var put = { width: W, height: H, data: new Uint8ClampedArray(comp.buffer) };
        var anyRevert = false;
        for (var i = 0; i < frames.length; i++) if (frames[i].dispose === 2) anyRevert = true;
        var saved = null, zero = null, cur = -1, shown = -1;
        // The canvas shows frame `cur` as displayed; the previous frame's dispose
        // op is applied before the next frame is drawn over it (APNG order).
        function dispose(k) {
            var f = frames[k], r = frameRect(f, W, H);
            if (f.dispose === 1) {
                var n = r.width * r.height * 4;
                if (!zero || zero.length < n) zero = new Uint8Array(n);
                U._copyTile(zero, r.width, r.height, comp, W, H, r.x, r.y, 0);
            } else if (f.dispose === 2) {
                if (saved) comp.set(saved); else comp.fill(0);
            }
        }
        function step(o) {
            if (o === 0) comp.fill(0); else dispose(o - 1);
            var f = frames[o], r = frameRect(f, W, H);
            var px = U.toRGBA8.decodeImage(f.data, r.width, r.height, img);
            if (o === 0 && r.x === 0 && r.y === 0 && r.width === W && r.height === H) comp.set(px);
            else U._copyTile(px, r.width, r.height, comp, W, H, r.x, r.y, o === 0 ? 0 : f.blend);
            cur = o;
            if (anyRevert && f.dispose !== 2) {
                if (!saved) saved = new Uint8Array(W * H * 4);
                saved.set(comp);
            }
        }
        var base = PIXI.BaseTexture.from(canvas);
        function show(k) {
            if (k === shown) return;
            if (k <= cur) cur = -1;
            for (var o = cur + 1; o <= k; o++) step(o);
            ctx.putImageData(put, 0, 0);
            if (typeof base.update === 'function') base.update();
            shown = k;
        }
        var out = { delayTimes: [], textures: [] };
        frames.forEach(function (f, k) {
            out.delayTimes.push(f.delay);
            var tex = new PIXI.Texture(base, new PIXI.Rectangle(0, 0, W, H));
            Object.defineProperty(out.textures, k, {
                enumerable: true, configurable: true,
                get: function () { show(k); return tex; }
            });
        });
        if (G.__hrpgApngLogged === undefined) G.__hrpgApngLogged = 0;
        if (G.__hrpgApngLogged++ < 8)
            console.log('[apng] lazy frames ' + W + 'x' + H + ' n=' + frames.length);
        return out;
    };

    var rules = [
        {
            file: /(^|[\/\\])PixiApngAndGif\.js$/,
            swaps: [[
                't.prototype.apngResourceToTextures=function(e){var t,r,a,n,i={delayTimes:[],textures:[]},s=new Uint8Array(e.data),o=xi.decode(s),l=xi.toRGBA8(o)',
                't.prototype.apngResourceToTextures=function(e){var __hrpgA=window.__hrpgApngTextures&&window.__hrpgApngTextures(xi,e);if(__hrpgA)return __hrpgA;var t,r,a,n,i={delayTimes:[],textures:[]},s=new Uint8Array(e.data),o=xi.decode(s),l=xi.toRGBA8(o)'
            ]]
        },
        {
            file: /(^|[\/\\])LL_StandingPicture\.js$/,
            swaps: [[
                'const catheBootPicture = eval(parameters["catheBootPicture"] || "true");',
                'const catheBootPicture = window.__hrpgKeepLLBootCache ? eval(parameters["catheBootPicture"] || "true") : false;'
            ]]
        }
    ];
    var prevHas = G.__hrpgHasPluginRewrite, prevRewrite = G.__hrpgRewritePluginSource;
    G.__hrpgHasPluginRewrite = function (path) {
        for (var r = 0; r < rules.length; r++) if (rules[r].file.test(path)) return true;
        return typeof prevHas === 'function' ? prevHas(path) : false;
    };
    G.__hrpgRewritePluginSource = function (path, text) {
        if (typeof prevRewrite === 'function') text = prevRewrite(path, text);
        for (var r = 0; r < rules.length; r++) {
            var rule = rules[r];
            if (!rule.file.test(path)) continue;
            var ok = true;
            for (var i = 0; i < rule.swaps.length; i++)
                if (text.indexOf(rule.swaps[i][0]) < 0) { ok = false; break; }
            if (!ok) { console.log('[rewrite] ' + path + ' text differs, unchanged'); continue; }
            for (var j = 0; j < rule.swaps.length; j++)
                text = text.split(rule.swaps[j][0]).join(rule.swaps[j][1]);
            console.log('[rewrite] ' + path);
        }
        return text;
    };
})(typeof globalThis !== 'undefined' ? globalThis : this);

log("late adapter installed");
})();
