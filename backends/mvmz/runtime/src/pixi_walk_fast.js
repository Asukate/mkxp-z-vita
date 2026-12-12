// HardRPG: same-result Pixi display-tree walk for the canvas renderer.
//
// Every frame Pixi visits the whole scene twice: updateTransform() on every
// visible node, then renderCanvas() on every child. On a map most of those
// nodes draw nothing (100 hidden picture sprites, events with no image), and
// on the Vita each visit is a full JS call. These versions do the same work
// but check the cheap "nothing to do" cases in the parent's loop instead of
// calling into the child:
//  - renderCanvas: a hidden / transparent / non-renderable child is skipped;
//    a leaf child (no children, no mask) runs only its _renderCanvas; an MV
//    Sprite leaf with an unready bitmap or an empty frame is skipped.
//  - updateTransform: a leaf child's transform is updated in the loop.
// Only stock Pixi 4 (MV) and Pixi 5 (MZ) versions are replaced, and a child
// takes the fast path only while its method is the replaced stock one, so
// plugin overrides run exactly as before.
(function() {
    if (typeof PIXI === 'undefined' || !PIXI.Container) return;
    var C = PIXI.Container.prototype;
    function norm(f) {
        return String(f).replace(/\/\/[^\n]*/g, '').replace(/\/\*[\s\S]*?\*\//g, '').replace(/\s+/g, '');
    }
    var RC4 = 'functionrenderCanvas(renderer){if(!this.visible||this.worldAlpha<=0||!this.renderable){return;}if(this._mask){renderer.maskManager.pushMask(this._mask);}this._renderCanvas(renderer);for(vari=0,j=this.children.length;i<j;++i){this.children[i].renderCanvas(renderer);}if(this._mask){renderer.maskManager.popMask(renderer);}}';
    var RC5 = 'function(t){if(this.visible&&!(this.worldAlpha<=0)&&this.renderable){this._mask&&t.maskManager.pushMask(this._mask),this._renderCanvas(t);for(vare=0,r=this.children.length;e<r;++e)this.children[e].renderCanvas(t);this._mask&&t.maskManager.popMask(t)}}';
    var UT4 = 'functionupdateTransform(){this._boundsID++;this.transform.updateTransform(this.parent.transform);this.worldAlpha=this.alpha*this.parent.worldAlpha;for(vari=0,j=this.children.length;i<j;++i){varchild=this.children[i];if(child.visible){child.updateTransform();}}}';
    var UT5 = 'function(){this.sortableChildren&&this.sortDirty&&this.sortChildren(),this._boundsID++,this.transform.updateTransform(this.parent.transform),this.worldAlpha=this.alpha*this.parent.worldAlpha;for(vart=0,e=this.children.length;t<e;++t){varr=this.children[t];r.visible&&r.updateTransform()}}';
    var MVSPRITE = 'function(renderer){if(this.bitmap){this.bitmap.touch();}if(this.bitmap&&!this.bitmap.isReady()){return;}if(this.texture.frame.width>0&&this.texture.frame.height>0){this._renderCanvas_PIXI(renderer);}}';

    var stats = window.__hrpgWalkFast = { renderCanvas: false, updateTransform: false, mvSprite: false };
    var rcSrc = norm(C.renderCanvas), utSrc = norm(C.updateTransform);
    var mvSpriteRC = null;
    if (typeof Sprite === 'function' && Sprite.prototype && Sprite.prototype._renderCanvas &&
        norm(Sprite.prototype._renderCanvas) === MVSPRITE && Sprite.prototype._renderCanvas_PIXI)
        mvSpriteRC = Sprite.prototype._renderCanvas;

    // ---- Batched sprite draws ---------------------------------------------
    // Each plain sprite draw is setTransform + globalAlpha + composite +
    // drawImage: four calls into native code, and on the GPU path a separate
    // target bind and draw call. Instead the stock sprite renderer runs
    // against a small JS recorder standing in for renderer.context, so Pixi's
    // own math decides every value; the recorded draws go to native code in
    // one ctx.__hrpgDrawBatch call, which merges same-texture neighbours into
    // one GPU draw. The queue is sent before anything else touches the real
    // context (masks, tilemaps, graphics, plugin renderers, the end of the
    // walk), so the drawing order and final context state are unchanged.
    var CSR4 = 3986696674, CSR5 = 3115471391;
    function hash(t) { var x = 5381; for (var i = 0; i < t.length; i++) x = ((x * 33) ^ t.charCodeAt(i)) | 0; return x >>> 0; }
    var PS = PIXI.Sprite && PIXI.Sprite.prototype;
    // Pixi 4 draws through plugins[this.pluginName]; Pixi 5 always through
    // plugins.sprite (its pluginName is 'batch', the WebGL one).
    var pixiSpriteRC = null, emptyRC = null, byPluginName = false;
    if (PS && PS._renderCanvas) {
        var ps = norm(PS._renderCanvas);
        if (ps === 'function_renderCanvas(renderer){renderer.plugins[this.pluginName].render(this);}') { pixiSpriteRC = PS._renderCanvas; byPluginName = true; }
        else if (ps === 'function(t){t.plugins.sprite.render(this)}' ||
                 ps === 'function(t){t.plugins.sprite.render(this);}') pixiSpriteRC = PS._renderCanvas;
    }
    if (C._renderCanvas && /^function(_renderCanvas)?\(\w*\)\{\}$/.test(norm(C._renderCanvas))) emptyRC = C._renderCanvas;
    var OUTER = PIXI.BLEND_MODES ? [PIXI.BLEND_MODES.SRC_IN, PIXI.BLEND_MODES.SRC_OUT,
        PIXI.BLEND_MODES.DST_IN, PIXI.BLEND_MODES.DST_ATOP].filter(function(m) { return m !== undefined; }) : [];
    var GCO = { 'source-over': 0, 'lighter': 1, 'multiply': 2, 'screen': 3, 'difference': 4,
        'darken': 5, 'darker': 5, 'copy': 6, 'source-atop': 7, 'destination-in': 8 };
    var GCO_NAMES = ['source-over', 'lighter', 'multiply', 'screen'];
    var B = {
        on: !window.__hrpgNoDrawBatch && !!pixiSpriteRC,
        depth: 0, paused: 0, n: 0, real: null, vw: 0, vh: 0, srcs: [], rec: new Float64Array(256 * 16),
        csr: null, csrOk: false, bmStd: false, bmRef: null, used: false, gco0: '', lastAlpha: 1, tAfter: false, sent: 0, flushes: 0, culled: 0, inlined: 0
    };
    stats.drawBatch = B;
    var hasNativePixi = typeof window.__hrpgPixiRender === 'function' && !!window.__hrpgNativeRender;
    stats.nativeRender = hasNativePixi && B.on && !!emptyRC && !!pixiSpriteRC;
    window.__hrpgDrawFlush = function() {
        if (typeof window.__hrpgPixiFlush === 'function') window.__hrpgPixiFlush();
        if (B.on) flush();
    };
    // Stand-in context: holds state like a real one and records drawImage.
    var REC = {
        globalAlpha: 1, globalCompositeOperation: 'source-over',
        imageSmoothingEnabled: true, webkitImageSmoothingEnabled: true, mozImageSmoothingEnabled: true,
        msImageSmoothingEnabled: true, oImageSmoothingEnabled: true,
        a: 1, b: 0, c: 0, d: 1, e: 0, f: 0,
        setTransform: function(a, b, c, d, e, f) {
            this.a = a; this.b = b; this.c = c; this.d = d; this.e = e; this.f = f; B.tAfter = true;
        },
        drawImage: function(img, sx, sy, sw, sh, dx, dy, dw, dh) {
            if (arguments.length !== 9) {
                // Not the stock sprite call: send the queue, then draw directly.
                flush();
                var r = B.real;
                r.setTransform(this.a, this.b, this.c, this.d, this.e, this.f);
                r.globalAlpha = this.globalAlpha;
                r.globalCompositeOperation = this.globalCompositeOperation;
                r.drawImage.apply(r, arguments);
                return;
            }
            var n = B.n, rec = B.rec;
            if ((n + 1) * 16 > rec.length) {
                var bigger = new Float64Array(rec.length * 2);
                bigger.set(rec);
                rec = B.rec = bigger;
            }
            var o = n * 16, g = GCO[this.globalCompositeOperation];
            rec[o] = sx; rec[o + 1] = sy; rec[o + 2] = sw; rec[o + 3] = sh;
            rec[o + 4] = dx; rec[o + 5] = dy; rec[o + 6] = dw; rec[o + 7] = dh;
            rec[o + 8] = this.a; rec[o + 9] = this.b; rec[o + 10] = this.c;
            rec[o + 11] = this.d; rec[o + 12] = this.e; rec[o + 13] = this.f;
            rec[o + 14] = this.globalAlpha; rec[o + 15] = g === undefined ? 9 : g;
            B.srcs[n] = img;
            B.n = n + 1;
            B.lastAlpha = this.globalAlpha;
            B.tAfter = false;
        }
    };
    function flush() {
        if (!B.used) return;
        var n = B.n, r = B.real;
        B.used = false;
        B.n = 0;
        if (n === 0) {
            // Stock code changed state but drew nothing (an invalid texture):
            // the real context still gets that state, as it would have.
            if (REC.globalCompositeOperation !== B.gco0) r.globalCompositeOperation = REC.globalCompositeOperation;
            if (REC.globalAlpha !== B.lastAlpha) r.globalAlpha = REC.globalAlpha;
            if (B.tAfter) r.setTransform(REC.a, REC.b, REC.c, REC.d, REC.e, REC.f);
            return;
        }
        r.__hrpgDrawBatch(B.srcs, B.rec, n);
        // The native side leaves the last draw's transform, alpha and
        // composite; bring the rest of the real state up to the recorder's.
        r.globalCompositeOperation = REC.globalCompositeOperation;
        if (REC.globalAlpha !== B.lastAlpha) r.globalAlpha = REC.globalAlpha;
        if (B.tAfter) r.setTransform(REC.a, REC.b, REC.c, REC.d, REC.e, REC.f);
        for (var i = 0; i < n; i++) B.srcs[i] = null;
        B.sent += n;
        B.flushes++;
    }
    // A sprite can be queued when the stock sprite renderer will draw it with
    // nothing but transform, alpha, composite and one drawImage.
    function queueable(c, renderer) {
        if (B.paused !== 0 || (byPluginName && c.pluginName !== 'sprite')) return false;
        var p = renderer.plugins.sprite;
        if (!p) return false;
        if (B.csr !== p.render) {
            var h = hash(norm(p.render));
            B.csr = p.render;
            B.csrOk = (h === CSR4 || h === CSR5 || !!p.__hrpgCanvasSprite);
        }
        if (!B.csrOk) return false;
        if (renderer._outerBlend || (c.blendMode > 3 && OUTER.indexOf(c.blendMode) >= 0)) return false;
        var real = renderer.context;
        if (!real || !real.__hrpgDrawBatch) return false;
        return true;
    }
    // Draws one sprite whose _renderCanvas is the stock Pixi one.
    function drawSprite(c, renderer) {
        if (!queueable(c, renderer)) { flush(); pixiSpriteRC.call(c, renderer); return; }
        var real = renderer.context;
        if (real !== B.real) {
            flush();
            B.real = real;
            var cv = real.canvas || real.__canvasOwner;
            B.vw = cv ? (cv.width | 0) : 0;
            B.vh = cv ? (cv.height | 0) : 0;
        }
        var vw = B.vw, vh = B.vh;
        var tex = c._texture;
        var bm = c.blendMode;
        if (!renderer._projTransform && bm >= 0 && bm <= 3) {
            if (!tex || !tex.valid) return;
            var orig = tex.orig;
            if (!orig || orig.width <= 0 || orig.height <= 0) return;
            var bt = tex.baseTexture;
            var src = bt && (bt.source || (bt.resource && bt.resource.source));
            if (!src) return;
            var tr = c.transform, wt = tr ? tr.worldTransform : c.worldTransform;
            var anc = c._anchor || c.anchor;
            var ax = anc ? (anc._x !== undefined ? anc._x : anc.x) : 0;
            var ay = anc ? (anc._y !== undefined ? anc._y : anc.y) : 0;
            var trim = tex.trim;
            var rRes = renderer.resolution || 1;
            if (vw > 0 && vh > 0 && wt && !tex.rotate && wt.b === 0 && wt.c === 0) {
                var x0 = trim ? (trim.x - ax * orig.width) : (-ax * orig.width);
                var y0 = trim ? (trim.y - ay * orig.height) : (-ay * orig.height);
                var cw = trim ? trim.width : orig.width;
                var ch = trim ? trim.height : orig.height;
                var dx0 = (wt.a * x0 + wt.tx) * rRes, dx1 = (wt.a * (x0 + cw) + wt.tx) * rRes;
                if ((dx0 < -2 && dx1 < -2) || (dx0 > vw + 2 && dx1 > vw + 2)) { B.culled++; return; }
                var dy0 = (wt.d * y0 + wt.ty) * rRes, dy1 = (wt.d * (y0 + ch) + wt.ty) * rRes;
                if ((dy0 < -2 && dy1 < -2) || (dy0 > vh + 2 && dy1 > vh + 2)) { B.culled++; return; }
            }
            // Fast inline path for untinted unrotated sprites (99% of MV/MZ sprites):
            // writes directly to the draw batch without try/finally or CanvasSpriteRenderer.render.
            if (wt && !tex.rotate && c.tint === 0xFFFFFF) {
                var rbm = renderer.blendModes;
                if (rbm !== B.bmRef) {
                    B.bmRef = rbm;
                    B.bmStd = !!rbm && rbm[0] === 'source-over' && rbm[1] === 'lighter' &&
                              rbm[2] === 'multiply' && rbm[3] === 'screen';
                }
                if (B.bmStd) {
                    var fr = tex._frame;
                    var fw = fr.width, fh = fr.height;
                    var dx = trim ? (trim.width * 0.5 + trim.x - ax * orig.width) : ((0.5 - ax) * orig.width);
                    var dy = trim ? (trim.height * 0.5 + trim.y - ay * orig.height) : ((0.5 - ay) * orig.height);
                    dx -= fw * 0.5;
                    dy -= fh * 0.5;
                    var tx = wt.tx * rRes, ty = wt.ty * rRes;
                    if (renderer.roundPixels) {
                        tx = tx | 0; ty = ty | 0;
                        dx = dx | 0; dy = dy | 0;
                    }
                    var bRes = bt.resolution || 1;
                    if (!B.used) {
                        B.gco0 = real.globalCompositeOperation;
                        B.used = true;
                    }
                    var n = B.n, rec = B.rec;
                    if ((n + 1) * 16 > rec.length) {
                        var bigger = new Float64Array(rec.length * 2);
                        bigger.set(rec);
                        rec = B.rec = bigger;
                    }
                    var o = n * 16, wa = c.worldAlpha;
                    rec[o] = fr.x * bRes; rec[o + 1] = fr.y * bRes;
                    rec[o + 2] = fw * bRes; rec[o + 3] = fh * bRes;
                    rec[o + 4] = dx * rRes; rec[o + 5] = dy * rRes;
                    rec[o + 6] = fw * rRes; rec[o + 7] = fh * rRes;
                    rec[o + 8] = wt.a; rec[o + 9] = wt.b;
                    rec[o + 10] = wt.c; rec[o + 11] = wt.d;
                    rec[o + 12] = tx; rec[o + 13] = ty;
                    rec[o + 14] = wa; rec[o + 15] = bm;
                    B.srcs[n] = src;
                    B.n = n + 1;
                    REC.globalAlpha = B.lastAlpha = wa;
                    REC.globalCompositeOperation = GCO_NAMES[bm];
                    if (typeof renderer._activeBlendMode === 'number')
                        renderer._activeBlendMode = bm;
                    B.tAfter = false;
                    B.inlined++;
                    return;
                }
            }
        }
        if (!B.used) {
            REC.globalAlpha = real.globalAlpha;
            REC.globalCompositeOperation = B.gco0 = real.globalCompositeOperation;
            B.lastAlpha = REC.globalAlpha;
            B.tAfter = false;
            B.used = true;
        }
        renderer.context = REC;
        try { pixiSpriteRC.call(c, renderer); } finally { renderer.context = real; }
    }
    var emptyBmCache = null;
    function isEmptyBitmap(bm) {
        if (!bm) return true;
        if (bm === emptyBmCache) return true;
        if (bm.width === 0 && bm.height === 0) return true;
        if (bm.width <= 1 && bm.height <= 1 && bm._url === '') {
            if (!emptyBmCache && typeof ImageManager === 'function' &&
                ImageManager._imageCache && ImageManager._imageCache.get) {
                emptyBmCache = ImageManager._imageCache.get('empty') || null;
            }
            return true;
        }
        return false;
    }
    // MV's Sprite._renderCanvas: skip an unready bitmap or empty frame,
    // then the Pixi sprite draw.
    function drawMV(c, renderer) {
        var b = c._bitmap !== undefined ? c._bitmap : c.bitmap;
        if (b) {
            if (b === emptyBmCache && c._frame && !(c._frame.width > 0 && c._frame.height > 0)) return;
            var fc = typeof Graphics !== 'undefined' ? Graphics.frameCount : -1;
            if (b._hrpgTouchFrame !== fc) {
                b._hrpgTouchFrame = fc;
                b.touch();
            }
            if (b._loadingState !== 'loaded' && b._loadingState !== 'none' && !b.isReady()) return;
        }
        var tex = c._texture || c.texture;
        var fr = tex._frame || tex.frame;
        if (!(fr.width > 0 && fr.height > 0)) return;
        if (B.on && c._renderCanvas_PIXI === pixiSpriteRC) drawSprite(c, renderer);
        else { if (B.on) flush(); c._renderCanvas_PIXI(renderer); }
    }
    // Batched TilingSprite draw (both MV Pixi 4 & MZ Pixi 5):
    // Untinted full-frame tiling sprites (parallaxes, fog layers, battlebacks)
    // emit their 1-32 repeated quads straight into B.rec (__hrpgDrawBatch) with
    // zero batch flushes, zero createPattern, and zero temp canvases.
    var tsPixiProto = (PIXI.TilingSprite && PIXI.TilingSprite.prototype) ||
                      (PIXI.extras && PIXI.extras.TilingSprite && PIXI.extras.TilingSprite.prototype) || null;
    var tsPixiRC = tsPixiProto && typeof tsPixiProto._renderCanvas === 'function' ? tsPixiProto._renderCanvas : null;
    var tsMvRC = (typeof TilingSprite === 'function' && TilingSprite.prototype &&
                  typeof TilingSprite.prototype._renderCanvas === 'function' &&
                  TilingSprite.prototype._renderCanvas !== tsPixiRC &&
                  norm(TilingSprite.prototype._renderCanvas) === 'function(renderer){if(this._bitmap){this._bitmap.touch();}if(this.texture.frame.width>0&&this.texture.frame.height>0){this._renderCanvas_PIXI(renderer);}}')
                 ? TilingSprite.prototype._renderCanvas : null;
    var tsPixiStockRef = tsPixiRC;
    B.tilingBatched = 0;
    function drawTilingBatched(c, renderer, isMvWrap) {
        if (window.__hrpgNoBatchTiling || B.paused !== 0 || renderer._projTransform || renderer._outerBlend) return false;
        if (isMvWrap) {
            var bm0 = c._bitmap;
            if (bm0) {
                var fc0 = typeof Graphics !== 'undefined' ? Graphics.frameCount : -1;
                if (bm0._hrpgTouchFrame !== fc0) { bm0._hrpgTouchFrame = fc0; bm0.touch(); }
            }
            var frCheck = c.texture && c.texture.frame;
            if (!frCheck || !(frCheck.width > 0 && frCheck.height > 0)) return true;
            if (c._renderCanvas_PIXI !== tsPixiStockRef &&
                (!c._renderCanvas_PIXI || !c._renderCanvas_PIXI.__hrpgStockTiling)) return false;
        }
        var tex = c._texture;
        if (!tex || !tex.baseTexture) return false;
        var bt = tex.baseTexture;
        if (!(bt.valid !== undefined ? bt.valid : bt.hasLoaded)) return true;
        var sw = c._width, sh = c._height;
        if (sw <= 0 || sh <= 0) return true;
        if (c.tint !== 0xFFFFFF) return false;
        var bm = c.blendMode;
        if (bm < 0 || bm > 3) return false;
        var fr = tex._frame;
        if (!fr || fr.width <= 0 || fr.height <= 0 || fr.x < 0 || fr.y < 0) return false;
        var bRes = bt.resolution || 1;
        if (bRes !== 1) return false;
        var src = (bt.resource && bt.resource.source) || bt.source;
        var fx = fr.x, fy = fr.y, fw = fr.width, fh = fr.height;
        if (!src || fx + fw > src.width || fy + fh > src.height) return false;
        var ts = c.tileScale, tp = c.tilePosition;
        if (!ts || !tp) return false;
        var sx = ts._x !== undefined ? ts._x : ts.x;
        var sy = ts._y !== undefined ? ts._y : ts.y;
        if (!(sx > 0 && sy > 0)) return false;
        var rbm = renderer.blendModes;
        if (rbm !== B.bmRef) {
            B.bmRef = rbm;
            B.bmStd = !!rbm && rbm[0] === 'source-over' && rbm[1] === 'lighter' &&
                      rbm[2] === 'multiply' && rbm[3] === 'screen';
        }
        if (!B.bmStd) return false;
        var real = renderer.context;
        if (!real || !real.__hrpgDrawBatch) return false;
        var wt = c.worldTransform || (c.transform && c.transform.worldTransform);
        if (!wt) return false;
        var px = tp._x !== undefined ? tp._x : tp.x;
        var py = tp._y !== undefined ? tp._y : tp.y;
        var modX = (px / sx) % fw, modY = (py / sy) % fh;
        var anc = c._anchor || c.anchor;
        var ax = (anc ? (anc._x !== undefined ? anc._x : anc.x) : 0) * -sw;
        var ay = (anc ? (anc._y !== undefined ? anc._y : anc.y) : 0) * -sh;
        var W = sw / sx, H = sh / sy;
        var u0, v0, txOff, tyOff;
        if (c.uvRespectAnchor) {
            txOff = modX; tyOff = modY;
            u0 = -modX + ax; v0 = -modY + ay;
        } else {
            txOff = modX + ax; tyOff = modY + ay;
            u0 = -modX; v0 = -modY;
        }
        var x0 = Math.floor(u0), y0 = Math.floor(v0);
        var x1 = Math.ceil(u0 + W), y1 = Math.ceil(v0 + H);
        var txStart = Math.floor(x0 / fw) * fw, tyStart = Math.floor(y0 / fh) * fh;
        var cols = Math.ceil((x1 - txStart) / fw), rows = Math.ceil((y1 - tyStart) / fh);
        if (cols <= 0 || rows <= 0 || cols * rows > 64) return false;
        if (real !== B.real) {
            flush();
            B.real = real;
            var cv = real.canvas || real.__canvasOwner;
            B.vw = cv ? (cv.width | 0) : 0;
            B.vh = cv ? (cv.height | 0) : 0;
        }
        if (!B.used) {
            B.gco0 = real.globalCompositeOperation;
            B.used = true;
        }
        var rRes = renderer.resolution || 1;
        var a0 = wt.a * rRes, b0 = wt.b * rRes, c0 = wt.c * rRes, d0 = wt.d * rRes;
        var e0 = wt.tx * rRes, f0 = wt.ty * rRes;
        var a1 = a0 * sx, b1 = b0 * sx, c1 = c0 * sy, d1 = d0 * sy;
        var e1 = e0 + a1 * txOff + c1 * tyOff;
        var f1 = f0 + b1 * txOff + d1 * tyOff;
        var wa = c.worldAlpha;
        for (var ty = tyStart; ty < y1; ty += fh) {
            var iy0 = ty > y0 ? ty : y0;
            var iy1 = (ty + fh) < y1 ? (ty + fh) : y1;
            if (iy1 <= iy0) continue;
            for (var tx = txStart; tx < x1; tx += fw) {
                var ix0 = tx > x0 ? tx : x0;
                var ix1 = (tx + fw) < x1 ? (tx + fw) : x1;
                if (ix1 <= ix0) continue;
                var n = B.n, rec = B.rec;
                if ((n + 1) * 16 > rec.length) {
                    var bigger = new Float64Array(rec.length * 2);
                    bigger.set(rec);
                    rec = B.rec = bigger;
                }
                var o = n * 16, qw = ix1 - ix0, qh = iy1 - iy0;
                rec[o] = fx + (ix0 - tx); rec[o + 1] = fy + (iy0 - ty);
                rec[o + 2] = qw; rec[o + 3] = qh;
                rec[o + 4] = ix0; rec[o + 5] = iy0;
                rec[o + 6] = qw; rec[o + 7] = qh;
                rec[o + 8] = a1; rec[o + 9] = b1;
                rec[o + 10] = c1; rec[o + 11] = d1;
                rec[o + 12] = e1; rec[o + 13] = f1;
                rec[o + 14] = wa; rec[o + 15] = bm;
                B.srcs[n] = src;
                B.n = n + 1;
            }
        }
        REC.globalAlpha = B.lastAlpha = wa;
        REC.globalCompositeOperation = GCO_NAMES[bm];
        if (typeof renderer._activeBlendMode === 'number')
            renderer._activeBlendMode = bm;
        B.tAfter = false;
        B.tilingBatched++;
        return true;
    }
    // A node's own draw (its _renderCanvas) while batching is on.
    function drawOwn(c, renderer) {
        var rc = c._renderCanvas;
        if (rc === emptyRC) return;
        if (rc === pixiSpriteRC) { drawSprite(c, renderer); return; }
        if (rc === mvSpriteRC) { drawMV(c, renderer); return; }
        if (rc === tsMvRC && drawTilingBatched(c, renderer, true)) return;
        if (rc === tsPixiRC && drawTilingBatched(c, renderer, false)) return;
        flush();
        rc.call(c, renderer);
    }

    if (rcSrc === RC4 || rcSrc === RC5 || (C.renderCanvas && C.renderCanvas.__hrpgPixi7)) {
        var useNativeRender = hasNativePixi && B.on && !!emptyRC && !!pixiSpriteRC;
        var renderCanvas = function(renderer) {
            if (useNativeRender && !window.__hrpgNoNativeRender) {
                if (!emptyBmCache && typeof ImageManager === 'function' &&
                    ImageManager._imageCache && ImageManager._imageCache.get) {
                    emptyBmCache = ImageManager._imageCache.get('empty') || null;
                }
                var fc = typeof Graphics !== 'undefined' ? (Graphics.frameCount | 0) : -1;
                window.__hrpgPixiRender(this, renderer, renderCanvas, emptyRC, pixiSpriteRC,
                                        mvSpriteRC, emptyBmCache, fc, byPluginName,
                                        tsMvRC, tsPixiRC, tsPixiStockRef);
                return;
            }
            if (!this.visible || this.worldAlpha <= 0 || !this.renderable) return;
            var tr0 = this.transform, wt = tr0 ? tr0.worldTransform : this.worldTransform;
            if (wt && (!(wt.a || wt.b) || !(wt.c || wt.d))) return;
            if (!B.on) return walk(this, renderer);
            if (B.depth !== 0) { B.depth++; try { walk(this, renderer); } finally { B.depth--; } return; }
            B.depth = 1;
            B.real = null;
            try { walk(this, renderer); flush(); }
            finally { B.depth = 0; B.paused = 0; B.n = 0; B.used = false; B.real = null; }
        };
        var walk = function(self, renderer) {
            var on = B.on;
            if (self._mask) { if (on) flush(); renderer.maskManager.pushMask(self._mask); }
            if (on) drawOwn(self, renderer); else self._renderCanvas(renderer);
            var chs = self.children;
            for (var i = 0, j = chs.length; i < j; ++i) {
                var c = chs[i];
                if (c.renderCanvas !== renderCanvas) {
                    // Our own overrides that flush before using the context
                    // (mz_canvas_screen.js) keep batching in their subtree.
                    if (on && !c.renderCanvas.__hrpgBatchSafe) { flush(); B.paused++; try { c.renderCanvas(renderer); } finally { B.paused--; } }
                    else c.renderCanvas(renderer);
                    continue;
                }
                if (!c.visible || c.worldAlpha <= 0 || !c.renderable) continue;
                if (c.children.length !== 0 || c._mask) { c.renderCanvas(renderer); continue; }
                var crc = c._renderCanvas;
                if (crc === mvSpriteRC) {
                    if (c._bitmap && c._bitmap === emptyBmCache && c._frame && !(c._frame.width > 0 && c._frame.height > 0)) continue;
                    var ctr = c.transform, cwt = ctr ? ctr.worldTransform : c.worldTransform;
                    if (cwt && (!(cwt.a || cwt.b) || !(cwt.c || cwt.d))) continue;
                    drawMV(c, renderer);
                } else {
                    var ctr2 = c.transform, cwt2 = ctr2 ? ctr2.worldTransform : c.worldTransform;
                    if (cwt2 && (!(cwt2.a || cwt2.b) || !(cwt2.c || cwt2.d))) continue;
                    if (on) drawOwn(c, renderer);
                    else crc.call(c, renderer);
                }
            }
            if (self._mask) { if (on) flush(); renderer.maskManager.popMask(renderer); }
        };
        C.renderCanvas = renderCanvas;
        stats.renderCanvas = true;
        stats.mvSprite = !!mvSpriteRC;
    }

    var isUt7 = utSrc.indexOf('updateTransform(){this.sortableChildren&&this.sortDirty&&this.sortChildren(),this._boundsID++,this.transform.updateTransform(this.parent.transform),this.worldAlpha=this.alpha*this.parent.worldAlpha;for(') === 0 &&
                utSrc.indexOf('.visible&&') !== -1 && utSrc.indexOf('.updateTransform();}}') !== -1;
    if (utSrc === UT4 || utSrc === UT5 || isUt7) {
        var v5 = utSrc === UT5 || isUt7;
        var tsProto = (!v5 && PIXI.TransformStatic) ? PIXI.TransformStatic.prototype
                    : (v5 && PIXI.Transform ? PIXI.Transform.prototype : null);
        var tsUtSrc = tsProto && tsProto.updateTransform ? norm(tsProto.updateTransform) : '';
        var tsStockUT = tsUtSrc &&
            tsUtSrc.indexOf('this._localID!==this._currentLocalID') !== -1 &&
            tsUtSrc.indexOf('this._parentID!==parentTransform._worldID') !== -1
            ? tsProto.updateTransform : null;
        var useNativeUT = typeof window.__hrpgPixiUpdateTransform === 'function' && !!window.__hrpgNativeRender;
        var updateTransform = function() {
            if (useNativeUT && !window.__hrpgNoNativeRender) {
                if (!emptyBmCache && typeof ImageManager === 'function' &&
                    ImageManager._imageCache && ImageManager._imageCache.get) {
                    emptyBmCache = ImageManager._imageCache.get('empty') || null;
                }
                window.__hrpgPixiUpdateTransform(this, updateTransform, tsStockUT,
                                                 mvSpriteRC, pixiSpriteRC, emptyBmCache, v5);
                return;
            }
            if (v5 && this.sortableChildren && this.sortDirty) this.sortChildren();
            this._boundsID++;
            var pTr = this.transform;
            pTr.updateTransform(this.parent.transform);
            this.worldAlpha = this.alpha * this.parent.worldAlpha;
            var chs = this.children;
            var pWid = pTr._worldID;
            var pt = pTr.worldTransform;
            var pta = pt.a, ptb = pt.b, ptc = pt.c, ptd = pt.d, pttx = pt.tx, ptty = pt.ty;
            var translated = pta === 1 && ptb === 0 && ptc === 0 && ptd === 1;
            for (var i = 0, j = chs.length; i < j; ++i) {
                var c = chs[i];
                if (!c.visible) continue;
                if (c.updateTransform !== updateTransform || c.children.length !== 0) { c.updateTransform(); continue; }
                if (v5 && c.sortableChildren && c.sortDirty) c.sortChildren();
                c._boundsID++;
                c.worldAlpha = c.alpha * this.worldAlpha;
                // A clean TransformStatic would do nothing. Check the IDs
                // before invoking MV's bitmap dimensions (native accessors).
                var ct = c.transform;
                var stock = tsStockUT && ct.updateTransform === tsStockUT;
                if (stock && ct._parentID === pWid && ct._localID === ct._currentLocalID) continue;
                if (c._renderCanvas === mvSpriteRC || (c._renderCanvas === pixiSpriteRC && c._frame !== undefined)) {
                    var fr = c._frame;
                    if ((!fr || !(fr.width > 1 && fr.height > 1)) && isEmptyBitmap(c._bitmap)) continue;
                }
                if (stock) {
                    var lt = ct.localTransform;
                    if (ct._localID !== ct._currentLocalID) {
                        var sx = ct.scale._x, sy = ct.scale._y;
                        lt.a = ct._cx * sx;
                        lt.b = ct._sx * sx;
                        lt.c = ct._cy * sy;
                        lt.d = ct._sy * sy;
                        lt.tx = ct.position._x - (ct.pivot._x * lt.a + ct.pivot._y * lt.c);
                        lt.ty = ct.position._y - (ct.pivot._x * lt.b + ct.pivot._y * lt.d);
                        ct._currentLocalID = ct._localID;
                        ct._parentID = -1;
                    }
                    if (ct._parentID !== pWid) {
                        var wt = ct.worldTransform;
                        if (translated) {
                            wt.a = lt.a; wt.b = lt.b;
                            wt.c = lt.c; wt.d = lt.d;
                            wt.tx = lt.tx + pttx;
                            wt.ty = lt.ty + ptty;
                        } else {
                            wt.a = lt.a * pta + lt.b * ptc;
                            wt.b = lt.a * ptb + lt.b * ptd;
                            wt.c = lt.c * pta + lt.d * ptc;
                            wt.d = lt.c * ptb + lt.d * ptd;
                            wt.tx = lt.tx * pta + lt.ty * ptc + pttx;
                            wt.ty = lt.tx * ptb + lt.ty * ptd + ptty;
                        }
                        ct._parentID = pWid;
                        ct._worldID++;
                    }
                } else {
                    ct.updateTransform(pTr);
                }
            }
        };
        C.updateTransform = updateTransform;
        stats.updateTransform = true;
    }
    // ---- Off-screen character sprites ------------------------------------
    // Sprite_Character.update re-reads the character's image, frame, opacity,
    // blend and bush depth every tick. For an event well outside the screen
    // none of that is visible, so only the parts that keep game state or the
    // sprite's place right run: the base update (children, visibility,
    // animation list) and the position. As soon as the sprite is within the
    // margin of the screen (or its image changes, or it has an animation,
    // balloon or child sprites) the full stock update runs again, before it
    // can be drawn on screen.
    function installOffscreenSkip() {
        if (typeof Sprite_Character !== 'function' || typeof Graphics === 'undefined') return false;
        var SC = Sprite_Character.prototype, mz = !SC.updateAnimation;
        var want = mz ? {
            update: 'function(){Sprite.prototype.update.call(this);this.updateBitmap();this.updateFrame();this.updatePosition();this.updateOther();this.updateVisibility();}'
        } : {
            update: 'function(){Sprite_Base.prototype.update.call(this);this.updateBitmap();this.updateFrame();this.updatePosition();this.updateAnimation();this.updateBalloon();this.updateOther();}',
            updateAnimation: 'function(){this.setupAnimation();if(!this.isAnimationPlaying()){this._character.endAnimation();}if(!this.isBalloonPlaying()){this._character.endBalloon();}}',
            updateBalloon: 'function(){this.setupBalloon();if(this._balloonSprite){this._balloonSprite.x=this.x;this._balloonSprite.y=this.y-this.height;if(!this._balloonSprite.isPlaying()){this.endBalloon();}}}'
        };
        var stockUb = 'function(){if(this.isImageChanged()){this._tilesetId=$gameMap.tilesetId();this._tileId=this._character.tileId();this._characterName=this._character.characterName();this._characterIndex=this._character.characterIndex();if(this._tileId>0){this.setTileBitmap();}else{this.setCharacterBitmap();}}}';
        var grbUb = 'function(){Sprite_Character_updateBitmap.call(this);if(this.bitmap){this.bitmap.smooth=false;}}';
        var ubNorm = norm(SC.updateBitmap);
        if (ubNorm !== stockUb && ubNorm !== grbUb) { stats.offscreenRefused = 'updateBitmap'; return false; }
        var stockIic = 'function(){return(this._tilesetId!==$gameMap.tilesetId()||this._tileId!==this._character.tileId()||this._characterName!==this._character.characterName()||this._characterIndex!==this._character.characterIndex());}';
        var veDiagIic = 'function(){return(this._isDiagonal!==this._character.isDiagonal()||VictorEngine.DiagonalMovement.isImageChanged.call(this));}';
        var iicNorm = norm(SC.isImageChanged);
        var hasVeDiag = iicNorm === veDiagIic && typeof VictorEngine === 'object' && VictorEngine &&
            VictorEngine.DiagonalMovement && typeof VictorEngine.DiagonalMovement.isImageChanged === 'function' &&
            norm(VictorEngine.DiagonalMovement.isImageChanged) === stockIic;
        if (iicNorm !== stockIic && !hasVeDiag) { stats.offscreenRefused = 'isImageChanged'; return false; }
        // VE Diagonal Movement tracks _isDiagonal when setting a character
        // sheet, but never when setting a tile. Its comparison can stay true
        // forever for a tile even though MV would reassign the same bitmap.
        var veTile = hasVeDiag && !mz && ubNorm === stockUb &&
            norm(SC.setTileBitmap) === 'function(){this.bitmap=this.tilesetBitmap(this._tileId);}' &&
            norm(SC.tilesetBitmap) === 'function(tileId){vartileset=$gameMap.tileset();varsetNumber=5+Math.floor(tileId/256);returnImageManager.loadTileset(tileset.tilesetNames[setNumber]);}';
        var setTile = SC.setTileBitmap, getTile = SC.tilesetBitmap;
        var imageChanged = hasVeDiag && VictorEngine.DiagonalMovement.isImageChanged;
        // VE can ask for the same tile sheet for every tile every frame.
        // Cache the key, never the bitmap. Each hit still goes through the
        // current image cache to renew its age and respect eviction.
        var manager = veTile && typeof ImageManager !== 'undefined' && ImageManager;
        var loadTile = manager && manager.loadTileset;
        var loadBm = manager && manager.loadBitmap;
        var loadNormal = manager && manager.loadNormalBitmap;
        var makeKey = manager && manager._generateCacheKey;
        var cacheGet = manager && manager._imageCache && manager._imageCache.get;
        var stockLookup = manager &&
            norm(loadTile) === "function(filename,hue){returnthis.loadBitmap('img/tilesets/',filename,hue,false);}" &&
            norm(loadBm) === "function(folder,filename,hue,smooth){if(filename){varpath=folder+encodeURIComponent(filename)+'.png';varbitmap=this.loadNormalBitmap(path,hue||0);bitmap.smooth=smooth;returnbitmap;}else{returnthis.loadEmptyBitmap();}}" &&
            norm(loadNormal) === "function(path,hue){varkey=this._generateCacheKey(path,hue);varbitmap=this._imageCache.get(key);if(!bitmap){bitmap=Bitmap.load(path);bitmap.addLoadListener(function(){bitmap.rotateHue(hue);});this._imageCache.add(key,bitmap);}elseif(!bitmap.isReady()){bitmap.decode();}returnbitmap;}" &&
            norm(makeKey) === "function(path,hue){returnpath+':'+hue;}" &&
            norm(cacheGet) === "function(key){if(this._items[key]){varitem=this._items[key];item.touch=Date.now();returnitem.bitmap;}returnnull;}";
        var tileName = null, tileKey;
        function currentTile(s, gm, bm) {
            if (stockLookup && ImageManager === manager && manager.loadTileset === loadTile &&
                manager.loadBitmap === loadBm && manager.loadNormalBitmap === loadNormal &&
                manager._generateCacheKey === makeKey && manager._imageCache && manager._imageCache.get === cacheGet) {
                var name = gm.tileset().tilesetNames[5 + Math.floor(s._tileId / 256)];
                if (name && typeof name === 'string') {
                    if (name !== tileName) {
                        tileKey = makeKey.call(manager, 'img/tilesets/' + encodeURIComponent(name) + '.png', 0);
                        tileName = name;
                    }
                    var hit = manager._imageCache.get(tileKey);
                    if (hit === bm && hit.isReady()) {
                        hit.smooth = false;
                        return true;
                    }
                    return false; // stock update handles eviction, loading and replacements
                }
            }
            return s.tilesetBitmap(s._tileId) === bm;
        }
        want.updateFrame = 'function(){if(this._tileId>0){this.updateTileFrame();}else{this.updateCharacterFrame();}}';
        want.updateOther = 'function(){this.opacity=this._character.opacity();this.blendMode=this._character.blendMode();this._bushDepth=this._character.bushDepth();}';
        want.updatePosition = 'function(){this.x=this._character.screenX();this.y=this._character.screenY();this.z=this._character.screenZ();}';
        for (var k in want) if (norm(SC[k]) !== want[k]) { stats.offscreenRefused = k; return false; }
        var stock = SC.update;
        var skipped = stats.offscreenSkipped = { n: 0 };
        var full = stats.offscreenFull = { n: 0, empty: 0 };
        // Monomorphic per-Sprite_Character cache object so we never flip
        // this._hrpgPos between {} and null or add ad-hoc properties after
        // construction (which caused V8 Maglev eager deopts & 38ms recompiles).
        function makeScCache() {
            return {
                valid: 0, ch: null, rx: 0, ry: 0, io: false, jp: 0, jc: 0, pt: 0,
                gm: null, dx: 0, dy: 0, dm: null, st: 0, mw: 0, mh: 0,
                gw: 0, gh: 0, ts: 0, fw: 0, fh: 0, x: 0, y: 0, z: 0,
                frmBm: null, frmPat: -1, frmDir: -1, frmIdx: -1
            };
        }
        function fullUpdate(s) {
            full.n++;
            if (!s._characterName && !s._tileId) full.empty++;
            var r = stock.call(s);
            var st = s._hrpgPos;
            if (!st) st = s._hrpgPos = makeScCache();
            if (!s._tileId && s._bitmap &&
                (s._bitmap._loadingState === 'loaded' || s._bitmap._loadingState === 'none' || s._bitmap.isReady()) &&
                s._bushDepth === 0 && !s._upperBody && s._character) {
                var fch = s._character;
                st.frmBm = s._bitmap;
                st.frmPat = fch._pattern < 3 ? fch._pattern : 1;
                st.frmDir = fch._direction;
                st.frmIdx = fch._characterIndex;
            } else {
                st.frmBm = null;
            }
            return r;
        }
        // Recheck at call time: a plugin loaded later may replace a step.
        // Unrolled monomorphic checks avoid megamorphic keyed lookups per character.
        var st_ub = SC.updateBitmap, st_uf = SC.updateFrame, st_uo = SC.updateOther,
            st_up = SC.updatePosition, st_iic = SC.isImageChanged,
            st_ua = mz ? null : SC.updateAnimation, st_ubal = mz ? null : SC.updateBalloon;
        function stepsStock(s) {
            var ub = s.updateBitmap;
            return (ub === st_ub || !!(ub && ub.__hrpgSwapHold)) && s.updateFrame === st_uf &&
                s.updateOther === st_uo && s.updatePosition === st_up &&
                s.isImageChanged === st_iic &&
                (mz || (s.updateAnimation === st_ua && s.updateBalloon === st_ubal));
        }
        // Position reuse for sprites that stay off screen: screenX/Y/Z
        // depend only on the character's real position, jump state, object
        // flag and priority, the map's scroll position, size and loop type,
        // and the screen size. When all of those, the sprite's frame size
        // (it sets the margin) and the sprite's own x/y/z are as they were
        // last tick, stock would compute the same place and decide the same
        // off-screen result again, so that work is skipped.
        var posOn = false, screenZStock = false, pos = stats.offscreenPos = { hits: 0, sets: 0 };
        var CB = typeof Game_CharacterBase === 'function' ? Game_CharacterBase.prototype : null;
        var GMp = typeof Game_Map === 'function' ? Game_Map.prototype : null;
        var chFns = ['screenX', 'screenY', 'scrolledX', 'scrolledY', 'shiftY', 'jumpHeight', 'isObjectCharacter'];
        var mapFns = ['adjustX', 'adjustY', 'displayX', 'displayY', 'isLoopHorizontal', 'isLoopVertical', 'screenTileX', 'screenTileY', 'tileWidth', 'tileHeight', 'width', 'height'];
        function normLet(f) {
            return String(f).replace(/\/\/[^\n]*/g, '').replace(/\/\*[\s\S]*?\*\//g, '').replace(/\b(?:const|let)\b/g, 'var').replace(/\s+/g, '');
        }
        function matchOne(s, want) {
            if (typeof want === 'string') return s === want;
            for (var i = 0; i < want.length; i++) if (s === want[i]) return true;
            return false;
        }
        if (CB && GMp && !window.__hrpgNoPosReuse) {
            screenZStock = matchOne(normLet(CB.screenZ), 'function(){returnthis._priorityType*2+1;}');
            var posWant = {
                screenX: mz ? 'function(){vartw=$gameMap.tileWidth();returnMath.floor(this.scrolledX()*tw+tw/2);}'
                            : 'function(){vartw=$gameMap.tileWidth();returnMath.round(this.scrolledX()*tw+tw/2);}',
                screenY: mz ? 'function(){varth=$gameMap.tileHeight();returnMath.floor(this.scrolledY()*th+th-this.shiftY()-this.jumpHeight());}'
                            : 'function(){varth=$gameMap.tileHeight();returnMath.round(this.scrolledY()*th+th-this.shiftY()-this.jumpHeight());}',
                scrolledX: 'function(){return$gameMap.adjustX(this._realX);}',
                scrolledY: 'function(){return$gameMap.adjustY(this._realY);}',
                shiftY: 'function(){returnthis.isObjectCharacter()?0:6;}',
                jumpHeight: [
                    'function(){return(this._jumpPeak*this._jumpPeak-Math.pow(Math.abs(this._jumpCount-this._jumpPeak),2))/2;}',
                    'function(){return((this._jumpPeak*this._jumpPeak-Math.pow(Math.abs(this._jumpCount-this._jumpPeak),2))/2);}'
                ],
                isObjectCharacter: 'function(){returnthis._isObjectCharacter;}'
            };
            var mapWant = {
                adjustX: [
                    'function(x){if(this.isLoopHorizontal()&&x<this._displayX-(this.width()-this.screenTileX())/2){returnx-this._displayX+$dataMap.width;}else{returnx-this._displayX;}}',
                    'function(x){if(this.isLoopHorizontal()&&x<this.displayX()-(this.width()-this.screenTileX())/2){returnx-this.displayX()+$dataMap.width;}else{returnx-this.displayX();}}'
                ],
                adjustY: [
                    'function(y){if(this.isLoopVertical()&&y<this._displayY-(this.height()-this.screenTileY())/2){returny-this._displayY+$dataMap.height;}else{returny-this._displayY;}}',
                    'function(y){if(this.isLoopVertical()&&y<this.displayY()-(this.height()-this.screenTileY())/2){returny-this.displayY()+$dataMap.height;}else{returny-this.displayY();}}'
                ],
                displayX: [
                    'function(){returnthis._displayX;}',
                    'function(){returnparseFloat(Math.floor(this._displayX*this.tileWidth()))/this.tileWidth();}'
                ],
                displayY: [
                    'function(){returnthis._displayY;}',
                    'function(){returnparseFloat(Math.floor(this._displayY*this.tileHeight()))/this.tileHeight();}'
                ],
                isLoopHorizontal: 'function(){return$dataMap.scrollType===2||$dataMap.scrollType===3;}',
                isLoopVertical: 'function(){return$dataMap.scrollType===1||$dataMap.scrollType===3;}',
                screenTileX: [
                    'function(){returnGraphics.width/this.tileWidth();}',
                    'function(){returnMath.round((Graphics.width/this.tileWidth())*16)/16;}'
                ],
                screenTileY: [
                    'function(){returnGraphics.height/this.tileHeight();}',
                    'function(){returnMath.round((Graphics.height/this.tileHeight())*16)/16;}'
                ],
                tileWidth: [
                    'function(){return48;}',
                    'function(){if("tileSize"in$dataSystem){return$dataSystem.tileSize;}else{return48;}}'
                ],
                tileHeight: [
                    'function(){return48;}',
                    'function(){returnthis.tileWidth();}'
                ],
                width: 'function(){return$dataMap.width;}',
                height: 'function(){return$dataMap.height;}'
            };
            var badPos = [];
            for (var bi = 0; bi < chFns.length; bi++) if (!matchOne(normLet(CB[chFns[bi]]), posWant[chFns[bi]])) badPos.push('ch.' + chFns[bi]);
            for (bi = 0; bi < mapFns.length; bi++) if (!matchOne(normLet(GMp[mapFns[bi]]), mapWant[mapFns[bi]])) badPos.push('gm.' + mapFns[bi]);
            posOn = badPos.length === 0;
            if (!posOn) stats.offscreenPosRefused = badPos.join(',');
        }
        var c_sx = CB && CB.screenX, c_sy = CB && CB.screenY, c_sz = CB && CB.screenZ,
            c_scx = CB && CB.scrolledX, c_scy = CB && CB.scrolledY, c_shy = CB && CB.shiftY,
            c_jh = CB && CB.jumpHeight, c_ioc = CB && CB.isObjectCharacter;
        var m_ax = GMp && GMp.adjustX, m_ay = GMp && GMp.adjustY,
            m_dx = GMp && GMp.displayX, m_dy = GMp && GMp.displayY,
            m_lh = GMp && GMp.isLoopHorizontal, m_lv = GMp && GMp.isLoopVertical,
            m_stx = GMp && GMp.screenTileX, m_sty = GMp && GMp.screenTileY,
            m_tw = GMp && GMp.tileWidth, m_th = GMp && GMp.tileHeight,
            m_w = GMp && GMp.width, m_h = GMp && GMp.height,
            m_tid = GMp && GMp.tilesetId;
        var gmCacheFrame = -1, gmCacheObj = null, gmCachePosOk = false, gmCacheTidOk = false, gmCacheTileSize = undefined;
        var scProtoOk = false, geProtoOk = false, geZStock = false, sbProtoOk = false;
        var GEp = typeof Game_Event === 'function' ? Game_Event.prototype : null;
        function refreshGmCache(gm) {
            var fc = Graphics.frameCount;
            if (gmCacheFrame === fc && gmCacheObj === gm) return;
            gmCacheFrame = fc;
            gmCacheObj = gm;
            gmCachePosOk = gm.adjustX === m_ax && gm.adjustY === m_ay &&
                gm.displayX === m_dx && gm.displayY === m_dy &&
                gm.isLoopHorizontal === m_lh && gm.isLoopVertical === m_lv &&
                gm.screenTileX === m_stx && gm.screenTileY === m_sty &&
                gm.tileWidth === m_tw && gm.tileHeight === m_th &&
                gm.width === m_w && gm.height === m_h;
            gmCacheTidOk = gm.tilesetId === m_tid;
            gmCacheTileSize = typeof $dataSystem === 'object' && $dataSystem ? $dataSystem.tileSize : undefined;
            var scUb = SC.updateBitmap;
            scProtoOk = (scUb === st_ub || !!(scUb && scUb.__hrpgSwapHold)) && SC.updateFrame === st_uf &&
                SC.updateOther === st_uo && SC.updatePosition === st_up &&
                SC.isImageChanged === st_iic &&
                (mz || (SC.updateAnimation === st_ua && SC.updateBalloon === st_ubal));
            sbProtoOk = sbVisStock && stockOtherInline && SC.updateVisibility === stockScVis &&
                Sprite_Base.prototype.update === stockSbUpdate;
            geZStock = screenZStock && !!GEp && GEp.screenZ === c_sz;
            geProtoOk = !!GEp &&
                GEp.screenX === c_sx && GEp.screenY === c_sy &&
                GEp.scrolledX === c_scx && GEp.scrolledY === c_scy && GEp.shiftY === c_shy &&
                GEp.jumpHeight === c_jh && GEp.isObjectCharacter === c_ioc &&
                (!animIdStock || (GEp.animationId === c_aid && GEp.balloonId === c_bid)) &&
                (!imgGettersStock || (GEp.tileId === c_tid && GEp.characterName === c_cn && GEp.characterIndex === c_ci)) &&
                (!stockOtherInline || (GEp.opacity === c_op && GEp.blendMode === c_bm && GEp.bushDepth === c_bd && GEp.isTransparent === c_tr));
        }
        function fnsStock(ch, gm) {
            return gmCachePosOk &&
                ch.screenX === c_sx && ch.screenY === c_sy &&
                ch.scrolledX === c_scx && ch.scrolledY === c_scy && ch.shiftY === c_shy &&
                ch.jumpHeight === c_jh && ch.isObjectCharacter === c_ioc;
        }
        function posSame(s, ch, m, gm, dm, fr, zStock) {
            return m.valid === 1 && m.ch === ch && m.rx === ch._realX && m.ry === ch._realY && m.io === ch._isObjectCharacter &&
                m.jp === ch._jumpPeak && m.jc === ch._jumpCount && m.pt === ch._priorityType &&
                m.gm === gm && m.dx === gm._displayX && m.dy === gm._displayY &&
                m.dm === dm && m.st === dm.scrollType && m.mw === dm.width && m.mh === dm.height &&
                m.gw === Graphics.width && m.gh === Graphics.height && m.ts === (gmCacheTileSize || 0) &&
                m.fw === (fr ? fr.width : 0) && m.fh === (fr ? fr.height : 0) &&
                m.x === s.x && m.y === s.y && m.z === s.z && (zStock || ch.screenZ() === m.z);
        }
        var sbVisStock = !mz && typeof Sprite_Base === 'function' &&
            norm(Sprite_Base.prototype.update) === 'function(){Sprite.prototype.update.call(this);this.updateVisibility();this.updateAnimationSprites();}' &&
            norm(Sprite_Base.prototype.updateVisibility) === 'function(){this.visible=!this._hiding;}' &&
            norm(SC.updateVisibility) === 'function(){Sprite_Base.prototype.updateVisibility.call(this);if(this._character.isTransparent()){this.visible=false;}}';
        var stockSbUpdate = !mz && typeof Sprite_Base === 'function' ? Sprite_Base.prototype.update : null;
        var stockScVis = SC.updateVisibility;
        var stockOtherInline = CB &&
            normLet(CB.opacity) === 'function(){returnthis._opacity;}' &&
            normLet(CB.blendMode) === 'function(){returnthis._blendMode;}' &&
            normLet(CB.bushDepth) === 'function(){returnthis._bushDepth;}' &&
            normLet(CB.isTransparent) === 'function(){returnthis._transparent;}';
        var c_op = CB && CB.opacity, c_bm = CB && CB.blendMode, c_bd = CB && CB.bushDepth, c_tr = CB && CB.isTransparent;
        var animIdStock = !mz && CB &&
            normLet(CB.animationId) === 'function(){returnthis._animationId;}' &&
            normLet(CB.balloonId) === 'function(){returnthis._balloonId;}';
        var c_aid = CB && CB.animationId, c_bid = CB && CB.balloonId;
        var imgGettersStock = CB && GMp &&
            normLet(GMp.tilesetId) === 'function(){returnthis._tilesetId;}' &&
            normLet(CB.tileId) === 'function(){returnthis._tileId;}' &&
            normLet(CB.characterName) === 'function(){returnthis._characterName;}' &&
            normLet(CB.characterIndex) === 'function(){returnthis._characterIndex;}';
        var c_tid = CB && CB.tileId, c_cn = CB && CB.characterName, c_ci = CB && CB.characterIndex;
        var hasOliviaHorror = typeof Olivia === 'object' && Olivia && !!Olivia.HorrorEffects;
        // Olivia attaches a source to every character even when there is
        // nothing to synchronize. Only recognize the runtime-rewritten
        // Sprite.update, the matching sync function, and MV's child loop.
        var olivia = hasOliviaHorror && Olivia.HorrorEffects;
        var horrorUpdate = olivia && Sprite.prototype.update;
        var horrorSync = olivia && Sprite.prototype.synchronizeHorrorFiltersWithSource;
        var horrorBase = olivia && olivia.___Sprite_update___;
        var knownSync = !mz && olivia && hash(norm(horrorUpdate)) === 3036810928 &&
            hash(norm(horrorSync)) === 853441472 && hash(norm(horrorBase)) === 673510278;
        function spriteNoHorror(s) {
            if (!hasOliviaHorror) return true;
            var hf = s._horrorFilters;
            if (hf && (hf.noiseFilter || hf.glitchFilter || hf.tvFilter)) return false;
            var source = s._horrorFiltersSource;
            if (!source) return true;
            if (!knownSync || source !== s._character || s._picture ||
                Sprite.prototype.update !== horrorUpdate ||
                s.synchronizeHorrorFiltersWithSource !== horrorSync ||
                olivia.___Sprite_update___ !== horrorBase) return false;
            hf = source._horrorFilters;
            return !hf || (!hf.noiseFilter && !hf.glitchFilter && !hf.tvFilter);
        }
        var FL = window.__hrpgFlags || (window.__hrpgFlags = {});
        SC.update = function() {
            if (FL.skipScUpdate) return;
            var ch = this._character;
            if (FL.noOffscreen) return stock.call(this);
            var gm = $gameMap, dm = $dataMap;
            if (gm) refreshGmCache(gm);
            var fastSc = this.constructor === Sprite_Character && scProtoOk;
            if (!ch || this.children.length !== 0 || !(fastSc || stepsStock(this))) return fullUpdate(this);
            var fastGe = GEp && ch.constructor === Game_Event && geProtoOk;
            if (!mz) {
                if (this._balloonSprite || this._animationSprites.length !== 0 || ch._animationPlaying || ch._balloonPlaying ||
                    ((animIdStock && (fastGe || (ch.animationId === c_aid && ch.balloonId === c_bid)))
                        ? (ch._animationId > 0 || ch._balloonId > 0)
                        : (ch.animationId() > 0 || ch.balloonId() > 0))) return fullUpdate(this);
            }
            var bm = this._bitmap, fr0 = this._frame;
            // Fast path for empty character sprites (no tile, no character sheet), even when on-screen:
            // MV's ImageManager.loadEmptyBitmap() returns a 1x1 blank Bitmap, MZ returns 0x0.
            if (!ch._tileId && !ch._characterName && !this._tileId && !this._characterName &&
                (bm === emptyBmCache || isEmptyBitmap(bm)) &&
                this._tilesetId === gm._tilesetId && this._characterIndex === ch._characterIndex &&
                (!fr0 || (fr0.width <= 1 && fr0.height <= 1)) && !this._upperBody &&
                ((imgGettersStock && gmCacheTidOk && this._tileId === ch._tileId &&
                  this._characterName === ch._characterName &&
                  (fastGe || (ch.tileId === c_tid && ch.characterName === c_cn && ch.characterIndex === c_ci))) ||
                 !this.isImageChanged())) {
                var m0 = this._hrpgPos;
                var canPos0 = posOn && dm && !FL.noPos && (fastGe ? gmCachePosOk : fnsStock(ch, gm));
                var zStock0 = fastGe ? geZStock : (screenZStock && ch.screenZ === c_sz);
                if (mz) {
                    Sprite.prototype.update.call(this);
                } else if (sbProtoOk && spriteNoHorror(this) && (fastSc || this.updateVisibility === stockScVis) &&
                           (fastGe || ch.isTransparent === c_tr)) {
                    this.visible = !this._hiding && !ch._transparent;
                } else {
                    Sprite_Base.prototype.update.call(this);
                }
                if (canPos0 && m0 && posSame(this, ch, m0, gm, dm, fr0, zStock0)) {
                    pos.hits++;
                } else {
                    this.updatePosition();
                    if (canPos0) {
                        if (!m0) m0 = this._hrpgPos = makeScCache();
                        m0.valid = 1;
                        m0.ch = ch; m0.rx = ch._realX; m0.ry = ch._realY; m0.io = ch._isObjectCharacter;
                        m0.jp = ch._jumpPeak; m0.jc = ch._jumpCount; m0.pt = ch._priorityType;
                        m0.gm = gm; m0.dx = gm._displayX; m0.dy = gm._displayY;
                        m0.dm = dm; m0.st = dm.scrollType; m0.mw = dm.width; m0.mh = dm.height;
                        m0.gw = Graphics.width; m0.gh = Graphics.height;
                        m0.ts = gmCacheTileSize || 0;
                        m0.fw = fr0 ? fr0.width : 0; m0.fh = fr0 ? fr0.height : 0;
                        m0.x = this.x; m0.y = this.y; m0.z = this.z;
                        pos.sets++;
                    }
                }
                if (stockOtherInline && (fastGe || (ch.opacity === c_op && ch.blendMode === c_bm && ch.bushDepth === c_bd))) {
                    this.opacity = ch._opacity;
                    this.blendMode = ch._blendMode;
                    this._bushDepth = ch._bushDepth;
                } else {
                    this.updateOther();
                }
                if (mz) this.updateVisibility();
                skipped.n++;
                return;
            }
            if (imgGettersStock && gmCacheTidOk && fastGe && !hasVeDiag) {
                if (this._tilesetId !== gm._tilesetId || this._tileId !== ch._tileId ||
                    this._characterName !== ch._characterName || this._characterIndex !== ch._characterIndex)
                    return fullUpdate(this);
            } else if (this.isImageChanged()) {
                // Preserve ImageManager's lookup and cache touch. A real
                // tileset, character, bitmap or plugin change uses stock.
                if (!(veTile && fastSc && fastGe && this._tileId > 0 && !this._hrpgPendingCharBmp &&
                      this.setTileBitmap === setTile && this.tilesetBitmap === getTile &&
                      VictorEngine.DiagonalMovement.isImageChanged === imageChanged && !imageChanged.call(this) &&
                      bm && bm._loadingState === 'loaded' && currentTile(this, gm, bm)))
                    return fullUpdate(this);
            }
            var zStock = fastGe ? geZStock : (screenZStock && ch.screenZ === c_sz);
            var m = this._hrpgPos;
            var reuse = posOn && m && dm && !FL.noPos && (fastGe ? gmCachePosOk : fnsStock(ch, gm));
            if (reuse && posSame(this, ch, m, gm, dm, this._frame, zStock)) {
                if (mz) Sprite.prototype.update.call(this);
                else if (sbProtoOk && spriteNoHorror(this) && (fastSc || this.updateVisibility === stockScVis) &&
                         (fastGe || ch.isTransparent === c_tr)) {
                    this.visible = !this._hiding && !ch._transparent;
                } else Sprite_Base.prototype.update.call(this);
                if (mz) this.updateVisibility();
                skipped.n++; pos.hits++;
                return;
            }
            // Where it will be this tick; the frame is the last one set.
            var fr = this._frame;
            var w = fr ? fr.width : 0, h = fr ? fr.height : 0;
            var x, y, tw, th;
            var canInlinePos = posOn && fastGe && gmCachePosOk && dm && dm.scrollType === 0;
            if (canInlinePos) {
                tw = gmCacheTileSize !== undefined ? gmCacheTileSize : 48;
                th = tw;
                var sx0 = (ch._realX - gm._displayX) * tw + tw * 0.5;
                var jh = ch._jumpCount > 0 ? ((ch._jumpPeak * ch._jumpPeak - Math.pow(Math.abs(ch._jumpCount - ch._jumpPeak), 2)) / 2) : 0;
                var sy0 = (ch._realY - gm._displayY) * th + th - (ch._isObjectCharacter ? 0 : 6) - jh;
                x = mz ? Math.floor(sx0) : Math.round(sx0);
                y = mz ? Math.floor(sy0) : Math.round(sy0);
            } else {
                x = ch.screenX();
                y = ch.screenY();
                tw = gm.tileWidth();
                th = gm.tileHeight();
            }
            var mx = 2 * tw + w, my = 2 * th + h;
            if (x > -mx && x < Graphics.width + mx && y > -2 * th && y < Graphics.height + my) {
                if (m) m.valid = 0;
                if (canInlinePos && stockOtherInline && spriteNoHorror(this) && this._bitmap && !this._upperBody &&
                    this._bushDepth === 0 && ch._bushDepth === 0 &&
                    ((!mz && sbProtoOk && (fastSc || this.updateVisibility === stockScVis)) ||
                     (mz && (fastSc || this.updateVisibility === stockScVis))) &&
                    (fastGe || (ch.isTransparent === c_tr && ch.opacity === c_op &&
                                ch.blendMode === c_bm && ch.bushDepth === c_bd))) {
                    var tileOk = this._tileId > 0 && this._tileId === ch._tileId &&
                        (this._bitmap._loadingState === 'loaded' || this._bitmap._loadingState === 'none');
                    var curPat = ch._pattern < 3 ? ch._pattern : 1;
                    var charSameSheet = !this._tileId && !ch._tileId && !!m &&
                        this._bitmap === m.frmBm &&
                        ch._characterIndex === m.frmIdx &&
                        (!hasVeDiag || this._isDiagonal === ch.isDiagonal());
                    var charOk = charSameSheet &&
                        curPat === m.frmPat &&
                        ch._direction === m.frmDir;
                    if (!tileOk && !charOk && charSameSheet) {
                        this.updateCharacterFrame();
                        if (!this._upperBody && this._bushDepth === 0) {
                            m.frmPat = curPat;
                            m.frmDir = ch._direction;
                        } else {
                            m.frmBm = null;
                        }
                        charOk = true;
                    }
                    if (tileOk || charOk) {
                        this.visible = mz ? (!ch._transparent) : (!this._hiding && !ch._transparent);
                        this.x = x;
                        this.y = y;
                        this.z = zStock ? (ch._priorityType * 2 + 1) : ch.screenZ();
                        this.opacity = ch._opacity;
                        this.blendMode = ch._blendMode;
                        skipped.n++;
                        return;
                    }
                }
                return fullUpdate(this);
            }
            if (mz) {
                Sprite.prototype.update.call(this);
            } else if (sbProtoOk && spriteNoHorror(this) && (fastSc || this.updateVisibility === stockScVis) &&
                       (fastGe || ch.isTransparent === c_tr)) {
                this.visible = !this._hiding && !ch._transparent;
            } else {
                Sprite_Base.prototype.update.call(this);
            }
            this.x = x;
            this.y = y;
            this.z = (canInlinePos && zStock) ? (ch._priorityType * 2 + 1) : ch.screenZ();
            if (mz) this.updateVisibility();
            skipped.n++;
            if (posOn && dm && (fastGe ? gmCachePosOk : fnsStock(ch, gm))) {
                if (!m) m = this._hrpgPos = makeScCache();
                m.valid = 1;
                m.ch = ch; m.rx = ch._realX; m.ry = ch._realY; m.io = ch._isObjectCharacter;
                m.jp = ch._jumpPeak; m.jc = ch._jumpCount; m.pt = ch._priorityType;
                m.gm = gm; m.dx = gm._displayX; m.dy = gm._displayY;
                m.dm = dm; m.st = dm.scrollType; m.mw = dm.width; m.mh = dm.height;
                m.gw = Graphics.width; m.gh = Graphics.height;
                m.ts = gmCacheTileSize || 0;
                m.fw = fr ? fr.width : 0; m.fh = fr ? fr.height : 0;
                m.x = this.x; m.y = this.y; m.z = this.z;
                pos.sets++;
            }
        };
        SC.update.__hrpgSupportsSkip = true;
        return true;
    }
    stats.offscreen = !window.__hrpgNoOffscreenSkip && installOffscreenSkip();

    // MV (Pixi 4) TilingSprite: skip 0x0 draws and reuse the source texture directly
    // for untinted full-frame tiling sprites instead of allocating a duplicate FBO.
    if (PIXI.extras && PIXI.extras.TilingSprite && PIXI.extras.TilingSprite.prototype &&
        typeof PIXI.extras.TilingSprite.prototype._renderCanvas === 'function') {
        var tsProto = PIXI.extras.TilingSprite.prototype;
        var origTsRC = tsProto._renderCanvas;
        // Sources over 2048 are stored as GPU tiles, which a native pattern cannot
        // sample, and Pixi's fallback copies the whole frame into a second canvas
        // first (23 MB for Felvidek's 2400x2400 parallaxes, up to 48 MB; that copy
        // ran the game out of memory). Draw the repeat with drawImage instead:
        // the same user-space maths as Pixi's pattern fill, a few sub-rects of
        // the source, no copy. Edges are rounded out to whole pixels.
        var bigTiles = window.__hrpgBigTilingStats = { draws: 0 };
        function bigRepeatSource(sprite) {
            var tex = sprite._texture;
            if (sprite._canvasPattern || sprite.tint !== 0xFFFFFF || !tex || !tex.baseTexture ||
                !tex.baseTexture.hasLoaded || sprite._width <= 0 || sprite._height <= 0) return null;
            var bt = tex.baseTexture, fr = tex._frame, src = bt.source;
            if (!fr || fr.x !== 0 || fr.y !== 0 || (bt.resolution || 1) !== 1 || !src) return null;
            if (src.width <= 2048 && src.height <= 2048) return null;
            if (fr.width !== src.width || fr.height !== src.height) return null;
            return src;
        }
        function drawBigRepeat(sprite, renderer, src) {
            var ctx = renderer.context, t = sprite.worldTransform, r = renderer.resolution;
            var fw = src.width, fh = src.height;
            var sx = sprite.tileScale.x, sy = sprite.tileScale.y;
            if (!sx || !sy) return;
            var modX = sprite.tilePosition.x / sx % fw, modY = sprite.tilePosition.y / sy % fh;
            ctx.globalAlpha = sprite.worldAlpha;
            ctx.setTransform(t.a * r, t.b * r, t.c * r, t.d * r, t.tx * r, t.ty * r);
            renderer.setBlendMode(sprite.blendMode);
            ctx.scale(sx, sy);
            var ax = sprite.anchor.x * -sprite._width, ay = sprite.anchor.y * -sprite._height;
            var W = sprite._width / sx, H = sprite._height / sy, u0, v0;
            if (sprite.uvRespectAnchor) {
                ctx.translate(modX, modY); u0 = -modX + ax; v0 = -modY + ay;
            } else {
                ctx.translate(modX + ax, modY + ay); u0 = -modX; v0 = -modY;
            }
            var x0 = Math.floor(u0), y0 = Math.floor(v0);
            var x1 = Math.ceil(u0 + W), y1 = Math.ceil(v0 + H);
            for (var ty = Math.floor(y0 / fh) * fh; ty < y1; ty += fh) {
                var iy0 = Math.max(ty, y0), iy1 = Math.min(ty + fh, y1);
                if (iy1 <= iy0) continue;
                for (var tx = Math.floor(x0 / fw) * fw; tx < x1; tx += fw) {
                    var ix0 = Math.max(tx, x0), ix1 = Math.min(tx + fw, x1);
                    if (ix1 <= ix0) continue;
                    ctx.drawImage(src, ix0 - tx, iy0 - ty, ix1 - ix0, iy1 - iy0,
                                  ix0, iy0, ix1 - ix0, iy1 - iy0);
                    bigTiles.draws++;
                }
            }
        }
        // rpg_core.js keeps its own reference to Pixi's original as
        // TilingSprite.prototype._renderCanvas_PIXI and calls that; give that
        // route only the large-source path and leave the rest stock.
        if (window.TilingSprite && TilingSprite.prototype._renderCanvas_PIXI === origTsRC) {
            TilingSprite.prototype._renderCanvas_PIXI = function(renderer) {
                var big = bigRepeatSource(this);
                if (big) { drawBigRepeat(this, renderer, big); return; }
                return origTsRC.call(this, renderer);
            };
            TilingSprite.prototype._renderCanvas_PIXI.__hrpgStockTiling = true;
        }
        tsProto._renderCanvas = function(renderer) {
            var tex = this._texture;
            var bt0 = tex && tex.baseTexture;
            if (!bt0 || !(bt0.valid !== undefined ? bt0.valid : bt0.hasLoaded) ||
                this._width <= 0 || this._height <= 0) return;
            var bt = bt0, fr = tex._frame, res = bt.resolution || 1;
            if (!fr || fr.width <= 0 || fr.height <= 0) return;
            var big = bigRepeatSource(this);
            if (big) { drawBigRepeat(this, renderer, big); return; }
            if (!this._canvasPattern && this.tint === 0xFFFFFF && fr.x === 0 && fr.y === 0) {
                var src = (bt.resource && bt.resource.source) || bt.source;
                if (src && src.width > 0 && src.height > 0 &&
                    src.width <= 2048 && src.height <= 2048 &&
                    fr.width * res === src.width && fr.height * res === src.height) {
                    var pat = renderer.context.createPattern(src, 'repeat');
                    if (pat) {
                        pat.__hrpgDirectSource = true;
                        this._canvasPattern = pat;
                    }
                }
            }
            return origTsRC.call(this, renderer);
        };
        tsPixiRC = tsProto._renderCanvas;
    }

    console.log('[walk-fast] renderCanvas=' + stats.renderCanvas + ' updateTransform=' + stats.updateTransform +
        ' mvSprite=' + stats.mvSprite + ' offscreen=' + stats.offscreen + ' drawBatch=' + B.on +
        ' nativeRender=' + stats.nativeRender +
        (stats.offscreenRefused ? ' (not stock: ' + stats.offscreenRefused + ')' : ''));
})();
