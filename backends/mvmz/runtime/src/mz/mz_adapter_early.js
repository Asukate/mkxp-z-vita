// mz_adapter_early.js — QuickRPG runtime MZ compatibility (shipped in VPK).
// Loaded right AFTER pixi-legacy, BEFORE rmmz_*.js (Bitmap constructs a
// PIXI.BaseTexture at rmmz_managers.js eval time, so element classes must
// exist before the engine scripts evaluate).
//
// Purpose: make the runtime's C-opaque canvas/image objects pass pixi v5's
// `instanceof HTMLCanvasElement / HTMLImageElement / ...` resource detection
// by inserting real element prototypes into their proto chains. Opaque class
// ids (and native pixel access) are untouched.
(function() {
"use strict";
const G = globalThis;
G.__mzlog = G.__mzlog || [];
const log = m => G.__mzlog.push("[adapter-early] " + m);

// --- element classes -------------------------------------------------
const nativeCanvasProto = Object.getPrototypeOf(document.createElement("canvas"));
const OrigImage = G.Image;

function HTMLCanvasElement() { throw new TypeError("Illegal constructor"); }
Object.setPrototypeOf(HTMLCanvasElement.prototype, nativeCanvasProto);
HTMLCanvasElement.prototype.constructor = HTMLCanvasElement;

function HTMLImageElement() { throw new TypeError("Illegal constructor"); }
Object.setPrototypeOf(HTMLImageElement.prototype, OrigImage.prototype);
HTMLImageElement.prototype.constructor = HTMLImageElement;

function HTMLVideoElement() { throw new TypeError("Illegal constructor"); }
function HTMLAudioElement() { throw new TypeError("Illegal constructor"); }
function SVGElement() { throw new TypeError("Illegal constructor"); }

G.HTMLCanvasElement = HTMLCanvasElement;
G.HTMLImageElement = HTMLImageElement;
G.HTMLVideoElement = HTMLVideoElement;
G.HTMLAudioElement = HTMLAudioElement;
G.SVGElement = SVGElement;

// fix protos on already-created + future elements
function fixProto(el, tag) {
    const t = String(tag).toLowerCase();
    if (t === "canvas") Object.setPrototypeOf(el, HTMLCanvasElement.prototype);
    else if (t === "img" || t === "image") Object.setPrototypeOf(el, HTMLImageElement.prototype);
    else if (t === "video") {
        Object.setPrototypeOf(el, HTMLVideoElement.prototype);
        // Video._onUserGesture calls play().catch(): native play returns
        // undefined, so normalize to a promise (host plays no video).
        if (typeof el.play === "function" && !el.__mzPlayWrapped) {
            const _play = el.play.bind(el);
            el.play = function(...a) {
                const r = _play(...a);
                return r && typeof r.catch === "function" ? r : Promise.resolve();
            };
            el.__mzPlayWrapped = true;
        }
    }
    else if (t === "audio") Object.setPrototypeOf(el, HTMLAudioElement.prototype);
    return el;
}
const _createElement = document.createElement.bind(document);
document.createElement = function(tag, opts) {
    return fixProto(_createElement(tag, opts), tag);
};
G.Image = function(w, h) {
    const img = new OrigImage(w, h);
    Object.setPrototypeOf(img, HTMLImageElement.prototype);
    return img;
};
G.Image.prototype = HTMLImageElement.prototype;

// --- 2D color translation -----------------------------------------------
// canvas2d::parseColor only understands #rgb / #rrggbb / rgba(...); every
// other CSS color (named colors, rgb()) silently becomes opaque BLACK.
// Pixi ("black" clear, white texture) and MZ ("white"/"black" sprites)
// both use named colors, so every 2D context is wrapped: fillStyle /
// strokeStyle / gradient stops translate to hex before reaching native.
const NAMED_COLORS = {
    transparent: "rgba(0,0,0,0)", black: "#000000", white: "#ffffff",
    red: "#ff0000", green: "#008000", lime: "#00ff00", blue: "#0000ff",
    yellow: "#ffff00", cyan: "#00ffff", aqua: "#00ffff", magenta: "#ff00ff",
    fuchsia: "#ff00ff", gray: "#808080", grey: "#808080", silver: "#c0c0c0",
    maroon: "#800000", olive: "#808000", navy: "#000080", purple: "#800080",
    teal: "#008080", orange: "#ffa500", pink: "#ffc0cb", brown: "#a52a2a"
};
function toHexColor(spec) {
    if (typeof spec !== "string") return spec;
    const s = spec.trim().toLowerCase();
    if (NAMED_COLORS[s]) return NAMED_COLORS[s];
    let m = s.match(/^rgb\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)$/);
    if (m) {
        const hx = n => ("0" + Math.max(0, Math.min(255, +n)).toString(16)).slice(-2);
        return "#" + hx(m[1]) + hx(m[2]) + hx(m[3]);
    }
    m = s.match(/^#([0-9a-f]{8})$/);
    if (m) {
        const p = m[1];
        const a = (parseInt(p.slice(6, 8), 16) / 255).toFixed(3);
        return "rgba(" + parseInt(p.slice(0, 2), 16) + "," + parseInt(p.slice(2, 4), 16) +
            "," + parseInt(p.slice(4, 6), 16) + "," + a + ")";
    }
    return spec; // #rgb / #rrggbb / rgba(...) pass through to native
}
const _nativeGetContext = nativeCanvasProto.getContext;
function wrapGradient(grad) {
    if (!grad || grad.__mzWrapped) return grad;
    const _add = grad.addColorStop;
    grad.addColorStop = function(offset, color) { return _add.call(this, offset, toHexColor(color)); };
    grad.__mzWrapped = true;
    return grad;
}
function wrapCtx(ctx) {
    if (!ctx || ctx.__mzWrapped) return ctx;
    const proto = Object.getPrototypeOf(ctx);
    for (const prop of ["fillStyle", "strokeStyle"]) {
        const desc = Object.getOwnPropertyDescriptor(proto, prop) ||
            Object.getOwnPropertyDescriptor(ctx, prop);
        if (!desc || typeof desc.set !== "function") continue;
        Object.defineProperty(ctx, prop, {
            configurable: true, enumerable: desc.enumerable !== false,
            get: function() { return desc.get ? desc.get.call(this) : this.__mzRaw; },
            set: function(v) {
                this.__mzRaw = v;
                desc.set.call(this, toHexColor(v));
            }
        });
    }
    // strokeRect is absent natively (MV never used it; MZ windows do).
    // Approximate with 4 fills; production should implement it in canvas2d.
    if (typeof ctx.strokeRect !== "function") {
        ctx.strokeRect = function(x, y, w, h) {
            const lw = Math.max(1, Math.round(this.lineWidth || 1));
            const o = lw / 2;
            const prev = this.fillStyle;
            this.fillStyle = this.strokeStyle;
            this.fillRect(x - o, y - o, w + lw, lw);
            this.fillRect(x - o, y + h - o, w + lw, lw);
            this.fillRect(x - o, y + lw - o, lw, h - lw);
            this.fillRect(x + w - o, y + lw - o, lw, h - lw);
            this.fillStyle = prev;
        };
    }
    // Call through the receiver so the wrapper does not retain its own context.
    const _clg = ctx.createLinearGradient;
    if (_clg) ctx.createLinearGradient = function(...a) { return wrapGradient(_clg.apply(this, a)); };
    const _crg = ctx.createRadialGradient;
    if (_crg) ctx.createRadialGradient = function(...a) { return wrapGradient(_crg.apply(this, a)); };
    ctx.__mzWrapped = true;
    return ctx;
}
HTMLCanvasElement.prototype.getContext = function(kind, opts) {
    const ctx = _nativeGetContext.call(this, kind, opts);
    if (ctx && String(kind).toLowerCase() === "2d") wrapCtx(ctx);
    return ctx;
};
log("2D color translation installed (" + Object.keys(NAMED_COLORS).length + " named)");

// self-test (results harvested by the probe)
G.__mzProtoSelfTest = (function() {
    try {
        const c = document.createElement("canvas");
        const img = new G.Image();
        return "canvas-instanceof=" + (c instanceof HTMLCanvasElement) +
            " image-instanceof=" + (img instanceof HTMLImageElement) +
            " image-is-Image=" + (img instanceof G.Image) +
            " canvas-has-getContext=" + (typeof c.getContext === "function") +
            " img-has-addEventListener=" + (typeof img.addEventListener === "function");
    } catch (e) {
        return "SELFTEST-THREW: " + (e && e.message);
    }
})();

// --- Uint8Array.from/of restore ----------------------------------------
// polyfills.js replaces the global Uint8Array with a wrapper that drops
// statics; vorbisdecoder.js needs Uint8Array.from. Minimal adapter-local fix.
if (typeof Uint8Array.from !== "function") {
    Uint8Array.from = function(src, mapFn, thisArg) {
        if (src == null) throw new TypeError("undefined is not iterable");
        // mapFn gets the raw elements (spec): MZ builds call
        // Uint8Array.from(atob(s), c => c.charCodeAt(0)). Without mapFn,
        // string elements keep the old code-point conversion.
        const tmp = [];
        if (typeof src[Symbol.iterator] === "function") {
            for (const v of src) tmp.push(!mapFn && typeof v === "string" ? v.codePointAt(0) : v);
        } else {
            const len = src.length >>> 0;
            for (let i = 0; i < len; i++) tmp.push(src[i]);
        }
        const out = new Uint8Array(tmp.length);
        for (let i = 0; i < tmp.length; i++) {
            out[i] = mapFn ? mapFn.call(thisArg, tmp[i], i) : tmp[i];
        }
        return out;
    };
    log("Uint8Array.from restored (adapter-local)");
}
if (typeof Uint8Array.of !== "function") {
    Uint8Array.of = function() {
        const out = new Uint8Array(arguments.length);
        for (let i = 0; i < arguments.length; i++) out[i] = arguments[i];
        return out;
    };
}
// --- SpiderMonkey-ism neutralization ------------------------------------
// QuickJS puts getter-only fileName/lineNumber on Function.prototype. V8
// (browsers, nwjs) has no such properties, so plugins freely assign
// e.g. `this.fileName = ...` (Cyclone-Steam's patcher base class). In
// strict mode the inherited getter-only accessor throws "no setter for
// property". Redefine as writable data props: assignment then creates an
// own property, exactly like V8. Reads return undefined, also like V8.
for (const prop of ["fileName", "lineNumber"]) {
    const d = Object.getOwnPropertyDescriptor(Function.prototype, prop);
    if (d && typeof d.get === "function" && typeof d.set !== "function") {
        try {
            Object.defineProperty(Function.prototype, prop, {
                value: undefined, writable: true,
                enumerable: false, configurable: true
            });
            log("Function.prototype." + prop + " := writable (V8 parity)");
        } catch (e) { /* leave as-is */ }
    }
}
log("early adapter installed");
})();
