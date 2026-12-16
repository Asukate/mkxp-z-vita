// HardRPG: free MV window parts as soon as MV replaces them.
//
// Window._refreshBack/_refreshFrame/_refreshCursor build a new Bitmap every
// time a window moves, changes tone or loads its skin, and drop the old one.
// QuickJS freed the old canvas at once (refcount); V8 keeps it until its next
// full GC. While F&H builds a battle scene that is ~250 dead canvases (window
// sized textures) in one frame, enough to run the Vita out of GPU memory, so
// battlebacks and actors then fail to load.
//
// Only a bitmap this code saw the window make for that part is released, and
// only after the part already shows its replacement, so nothing still drawn
// loses its pixels. A plugin that assigns its own bitmap to a part is left
// alone. Applied at the first Scene_Boot start, after every plugin loaded.
(function() {
    if (typeof Window === 'undefined' || typeof Bitmap === 'undefined') return;
    var stats = window.__hrpgWindowRelease = { released: 0 };

    function preferCpu(bitmap) {
        if (!bitmap || bitmap._url) return;
        if (bitmap.width * bitmap.height > 600000) return;
        var canvas = bitmap.__canvas || bitmap._canvas;
        if (canvas && typeof canvas.__hrpgSetPreferCpu === 'function')
            canvas.__hrpgSetPreferCpu(true);
    }

    function release(bitmap) {
        if (!bitmap || bitmap._url || bitmap.__hrpgShared) return;
        if (typeof SceneManager !== 'undefined' && bitmap === SceneManager._backgroundBitmap) return;
        var canvas = bitmap.__canvas || bitmap._canvas;
        if (canvas && !canvas.__hrpgShared && typeof canvas.__hrpgRelease === 'function' && canvas.__hrpgRelease())
            stats.released++;
    }

    function releaseCanvasObj(canvas) {
        if (canvas && !canvas.__hrpgShared && typeof canvas.__hrpgRelease === 'function' && canvas.__hrpgRelease())
            stats.released++;
    }

    function wrapPart(method, spriteKey) {
        var original = Window.prototype[method];
        if (typeof original !== 'function') return;
        Window.prototype[method] = function() {
            var sprite = this[spriteKey];
            var before = sprite && sprite.bitmap;
            window.__hrpgInWinSkin = (window.__hrpgInWinSkin || 0) + 1;
            var result;
            try {
                result = original.apply(this, arguments);
            } finally {
                window.__hrpgInWinSkin--;
            }
            sprite = this[spriteKey];
            var after = sprite && sprite.bitmap;
            if (after && after !== before) {
                // The new bitmap is this part's own until the next refresh.
                if (!after.__hrpgShared) after.__hrpgWindowPart = this;
                if (before && !before.__hrpgShared && before.__hrpgWindowPart === this) {
                    before.__hrpgWindowPart = null;
                    release(before);
                }
            }
            return result;
        };
    }

    function releaseSceneTree(node, depth, seen) {
        if (!node || depth > 8 || node.__hrpgStashed) return;
        if (seen) {
            if (seen.indexOf(node) !== -1) return;
            seen.push(node);
        }
        if (node._isWindow) {
            if (node._windowBackSprite && node._windowBackSprite.bitmap) release(node._windowBackSprite.bitmap);
            if (node._windowFrameSprite && node._windowFrameSprite.bitmap) release(node._windowFrameSprite.bitmap);
            if (node._windowCursorSprite && node._windowCursorSprite.bitmap) release(node._windowCursorSprite.bitmap);
            if (node._backSprite && node._backSprite.bitmap) release(node._backSprite.bitmap);
            if (node._frameSprite && node._frameSprite.bitmap) release(node._frameSprite.bitmap);
            if (node._cursorSprite && node._cursorSprite.bitmap) release(node._cursorSprite.bitmap);
            if (node.contents) release(node.contents);
            if (node.contentsBack) release(node.contentsBack);
        }
        if (node._canvas && node._tintTexture) {
            releaseCanvasObj(node._canvas);
            node._canvas = null;
            node._context = null;
            node._tintTexture = null;
        }
        if (node._lowerBitmap) release(node._lowerBitmap);
        if (node._upperBitmap) release(node._upperBitmap);
        if (node._maskBitmap) release(node._maskBitmap);
        if (node._canvasPattern && node._canvasPattern.__patternSource) {
            releaseCanvasObj(node._canvasPattern.__patternSource);
            node._canvasPattern = null;
        }
        var ch = node.children;
        if (ch && ch.length) {
            for (var i = 0; i < ch.length; i++) releaseSceneTree(ch[i], depth + 1, seen);
        }
        // Scene_Map.terminate() calls removeChild() on _spriteset, _windowLayer,
        // _mapNameWindow, and _fadeSprite before detachReservation() runs, so
        // walking scene.children alone misses the largest Tilemap/Lightmask
        // canvases. Inspect scene-owned display-object fields at root depth too.
        if (depth === 0) {
            var keys = Object.keys(node);
            for (var k = 0; k < keys.length; k++) {
                var key = keys[k];
                if (key === 'parent' || key === '_parent' || key === 'children') continue;
                var val = node[key];
                if (!val || typeof val !== 'object') continue;
                if (val._isWindow || Array.isArray(val.children) ||
                    val._lowerBitmap || val._upperBitmap || val._maskBitmap) {
                    releaseSceneTree(val, 1, seen);
                }
            }
        }
    }

    function normSrc(fn) {
        return typeof fn === 'function' ? Function.prototype.toString.call(fn).replace(/\s+/g, '') : '';
    }

    var winBatchRec = new Float64Array(512 * 16);
    var winBatchSrcs = [];
    function ensureWinBatchCap(n) {
        if (n * 16 > winBatchRec.length) {
            var len = winBatchRec.length;
            while (len < n * 16) len *= 2;
            winBatchRec = new Float64Array(len);
        }
    }
    function pushWinBlit(idx, img, sx, sy, sw, sh, dx, dy, dw, dh) {
        var o = idx * 16;
        winBatchRec[o] = sx; winBatchRec[o + 1] = sy; winBatchRec[o + 2] = sw; winBatchRec[o + 3] = sh;
        winBatchRec[o + 4] = dx; winBatchRec[o + 5] = dy; winBatchRec[o + 6] = dw; winBatchRec[o + 7] = dh;
        winBatchRec[o + 8] = 1; winBatchRec[o + 9] = 0; winBatchRec[o + 10] = 0; winBatchRec[o + 11] = 1;
        winBatchRec[o + 12] = 0; winBatchRec[o + 13] = 0;
        winBatchRec[o + 14] = 1; winBatchRec[o + 15] = 0;
        winBatchSrcs[idx] = img;
        return idx + 1;
    }

    function installBatchedWindowParts() {
        var batchedBack = false, batchedFrame = false;
        var origBack = Window.prototype._refreshBack;
        var backSrc = normSrc(origBack);
        if (backSrc.indexOf('this._windowBackSprite.bitmap=bitmap;') !== -1 &&
            backSrc.indexOf('bitmap.blt(this._windowskin,0,p,p,p,x,y,p,p)') !== -1 &&
            backSrc.indexOf('bitmap.adjustTone(tone[0],tone[1],tone[2])') !== -1) {
            Window.prototype._refreshBack = function() {
                var m = this._margin;
                var w = this._width - m * 2;
                var h = this._height - m * 2;
                var skin = this._windowskin;
                var tone = this._colorTone;
                var t0 = tone ? (tone[0] || 0) : 0;
                var t1 = tone ? (tone[1] || 0) : 0;
                var t2 = tone ? (tone[2] || 0) : 0;
                var prev = this._windowBackSprite && this._windowBackSprite.bitmap;
                if (prev && prev.__hrpgBackKey &&
                    prev.__hrpgBackW === w && prev.__hrpgBackH === h &&
                    prev.__hrpgBackSkin === skin && prev.__hrpgBackReady === (!!skin && skin.isReady()) &&
                    prev.__hrpgBackT0 === t0 && prev.__hrpgBackT1 === t1 && prev.__hrpgBackT2 === t2) {
                    this._windowBackSprite.setFrame(0, 0, w, h);
                    this._windowBackSprite.move(m, m);
                    return;
                }
                var bitmap = new Bitmap(w, h);
                preferCpu(bitmap);
                this._windowBackSprite.bitmap = bitmap;
                this._windowBackSprite.setFrame(0, 0, w, h);
                this._windowBackSprite.move(m, m);
                var skinReady = !!(skin && skin.isReady());
                if (w > 0 && h > 0 && skinReady) {
                    var p = 96;
                    var srcImg = skin.__canvas || skin._image || skin._canvas;
                    var ctx = bitmap._context;
                    if (srcImg && ctx && typeof ctx.__hrpgDrawBatch === 'function' &&
                        skin.width >= p && skin.height >= p * 2) {
                        var cols = Math.ceil(w / p);
                        var rows = Math.ceil(h / p);
                        ensureWinBatchCap(1 + cols * rows);
                        var cnt = 0;
                        cnt = pushWinBlit(cnt, srcImg, 0, 0, p, p, 0, 0, w, h);
                        for (var y = 0; y < h; y += p) {
                            for (var x = 0; x < w; x += p) {
                                cnt = pushWinBlit(cnt, srcImg, 0, p, p, p, x, y, p, p);
                            }
                        }
                        ctx.__hrpgDrawBatch(winBatchSrcs, winBatchRec, cnt);
                        for (var i = 0; i < cnt; i++) winBatchSrcs[i] = null;
                        bitmap._setDirty();
                    } else {
                        bitmap.blt(skin, 0, 0, p, p, 0, 0, w, h);
                        for (var y2 = 0; y2 < h; y2 += p) {
                            for (var x2 = 0; x2 < w; x2 += p) {
                                bitmap.blt(skin, 0, p, p, p, x2, y2, p, p);
                            }
                        }
                    }
                    if (t0 !== 0 || t1 !== 0 || t2 !== 0) {
                        bitmap.adjustTone(t0, t1, t2);
                    }
                }
                bitmap.__hrpgBackKey = true;
                bitmap.__hrpgBackW = w;
                bitmap.__hrpgBackH = h;
                bitmap.__hrpgBackSkin = skin;
                bitmap.__hrpgBackReady = skinReady;
                bitmap.__hrpgBackT0 = t0;
                bitmap.__hrpgBackT1 = t1;
                bitmap.__hrpgBackT2 = t2;
            };
            batchedBack = true;
        }
        var origFrame = Window.prototype._refreshFrame;
        var frameSrc = normSrc(origFrame);
        if (frameSrc.indexOf('this._windowFrameSprite.bitmap=bitmap;') !== -1 &&
            frameSrc.indexOf('bitmap.blt(skin,p+m,0+0,p-m*2,m,m,0,w-m*2,m)') !== -1) {
            Window.prototype._refreshFrame = function() {
                var w = this._width;
                var h = this._height;
                var m = 24;
                var skin = this._windowskin;
                var prev = this._windowFrameSprite && this._windowFrameSprite.bitmap;
                var skinReady = !!(skin && skin.isReady());
                if (prev && prev.__hrpgFrameKey &&
                    prev.__hrpgFrameW === w && prev.__hrpgFrameH === h &&
                    prev.__hrpgFrameSkin === skin && prev.__hrpgFrameReady === skinReady) {
                    this._windowFrameSprite.setFrame(0, 0, w, h);
                    return;
                }
                var bitmap = new Bitmap(w, h);
                preferCpu(bitmap);
                this._windowFrameSprite.bitmap = bitmap;
                this._windowFrameSprite.setFrame(0, 0, w, h);
                if (w > 0 && h > 0 && skinReady) {
                    var p = 96, q = 96;
                    var srcImg = skin.__canvas || skin._image || skin._canvas;
                    var ctx = bitmap._context;
                    if (srcImg && ctx && typeof ctx.__hrpgDrawBatch === 'function' &&
                        skin.width >= p + q && skin.height >= q) {
                        ensureWinBatchCap(8);
                        var cnt = 0;
                        if (w - m * 2 > 0) {
                            cnt = pushWinBlit(cnt, srcImg, p + m, 0, p - m * 2, m, m, 0, w - m * 2, m);
                            cnt = pushWinBlit(cnt, srcImg, p + m, q - m, p - m * 2, m, m, h - m, w - m * 2, m);
                        }
                        if (h - m * 2 > 0) {
                            cnt = pushWinBlit(cnt, srcImg, p, m, m, p - m * 2, 0, m, m, h - m * 2);
                            cnt = pushWinBlit(cnt, srcImg, p + q - m, m, m, p - m * 2, w - m, m, m, h - m * 2);
                        }
                        cnt = pushWinBlit(cnt, srcImg, p, 0, m, m, 0, 0, m, m);
                        cnt = pushWinBlit(cnt, srcImg, p + q - m, 0, m, m, w - m, 0, m, m);
                        cnt = pushWinBlit(cnt, srcImg, p, q - m, m, m, 0, h - m, m, m);
                        cnt = pushWinBlit(cnt, srcImg, p + q - m, q - m, m, m, w - m, h - m, m, m);
                        ctx.__hrpgDrawBatch(winBatchSrcs, winBatchRec, cnt);
                        for (var i = 0; i < cnt; i++) winBatchSrcs[i] = null;
                        bitmap._setDirty();
                    } else {
                        bitmap.blt(skin, p + m, 0, p - m * 2, m, m, 0, w - m * 2, m);
                        bitmap.blt(skin, p + m, q - m, p - m * 2, m, m, h - m, w - m * 2, m);
                        bitmap.blt(skin, p, m, m, p - m * 2, 0, m, m, h - m * 2);
                        bitmap.blt(skin, p + q - m, m, m, p - m * 2, w - m, m, m, h - m * 2);
                        bitmap.blt(skin, p, 0, m, m, 0, 0, m, m);
                        bitmap.blt(skin, p + q - m, 0, m, m, w - m, 0, m, m);
                        bitmap.blt(skin, p, q - m, m, m, 0, h - m, m, m);
                        bitmap.blt(skin, p + q - m, q - m, m, m, w - m, h - m, m, m);
                    }
                }
                bitmap.__hrpgFrameKey = true;
                bitmap.__hrpgFrameW = w;
                bitmap.__hrpgFrameH = h;
                bitmap.__hrpgFrameSkin = skin;
                bitmap.__hrpgFrameReady = skinReady;
            };
            batchedFrame = true;
        }
        if (batchedBack || batchedFrame) {
            console.log('[win-release] batched window parts on (back=' + batchedBack + ' frame=' + batchedFrame + ')');
        }
    }

    function apply() {
        if (Window.__hrpgReleaseApplied) return;
        Window.__hrpgReleaseApplied = true;
        var isMz = (typeof Utils !== 'undefined' && Utils.RPGMAKER_NAME === 'MZ') ||
                   typeof Window.prototype._createBackSprite === 'function';
        if (!isMz) {
            installBatchedWindowParts();
            wrapPart('_refreshBack', '_windowBackSprite');
            wrapPart('_refreshFrame', '_windowFrameSprite');
            wrapPart('_refreshCursor', '_windowCursorSprite');
        } else {
            // MZ: leave _refreshBack unwrapped here so mz_adapter_late.js can
            // match stock Window.prototype._refreshBack and bake it into a
            // single preferCpu quad; wrap _frameSprite / _cursorSprite for
            // immediate release + preferCpu on stock/plugin frame bitmaps.
            wrapPart('_refreshFrame', '_frameSprite');
            wrapPart('_refreshCursor', '_cursorSprite');
        }
        if (typeof Window_Base !== 'undefined' && typeof Window_Base.prototype.createContents === 'function') {
            var origCreateContents = Window_Base.prototype.createContents;
            Window_Base.prototype.createContents = function() {
                var before = this.contents;
                var beforeCanvas = before && !before._url ? (before.__canvas || before._canvas) : null;
                var beforeBack = this.contentsBack;
                var beforeBackCanvas = beforeBack && !beforeBack._url ? (beforeBack.__canvas || beforeBack._canvas) : null;
                var r = origCreateContents.apply(this, arguments);
                var after = this.contents;
                if (after && after !== before) {
                    after.__hrpgWindowContents = this;
                    if (before && before.__hrpgWindowContents === this) {
                        before.__hrpgWindowContents = null;
                        if (beforeCanvas) releaseCanvasObj(beforeCanvas);
                        else release(before);
                    }
                }
                var afterBack = this.contentsBack;
                if (afterBack && afterBack !== beforeBack) {
                    preferCpu(afterBack);
                    afterBack.__hrpgWindowContentsBack = this;
                    if (beforeBack && beforeBack.__hrpgWindowContentsBack === this) {
                        beforeBack.__hrpgWindowContentsBack = null;
                        if (beforeBackCanvas) releaseCanvasObj(beforeBackCanvas);
                        else release(beforeBack);
                    }
                }
                return r;
            };
        }
        // Release scene canvases AFTER Scene_Base.terminate() completes (so
        // Scene_Map.terminate -> SceneManager.snapForBackground() captures the
        // intact Tilemap and Lightmask for the pause menu background), and
        // BEFORE the next scene's create() allocates new VRAM render targets.
        function releaseSceneOnce(scene) {
            if (!scene || scene.__hrpgSceneReleased) return;
            scene.__hrpgSceneReleased = true;
            releaseSceneTree(scene, 0, []);
        }
        // Mark any Bitmap created/resized inside Window._refreshBack/_refreshFrame/_refreshCursor
        // as preferCpu BEFORE the first blt() so write-once window skins never pay
        // a 40-58 ms sceGxmCreateRenderTarget stall (covers MV resize and MZ _createCanvas).
        if (typeof Bitmap !== 'undefined' && Bitmap.prototype) {
            if (typeof Bitmap.prototype.resize === 'function' && !Bitmap.prototype.__hrpgResizeHooked) {
                Bitmap.prototype.__hrpgResizeHooked = true;
                var origBmResize = Bitmap.prototype.resize;
                Bitmap.prototype.resize = function(w, h) {
                    var r = origBmResize.apply(this, arguments);
                    if (window.__hrpgInWinSkin > 0) preferCpu(this);
                    return r;
                };
            }
            if (typeof Bitmap.prototype._createCanvas === 'function' && !Bitmap.prototype.__hrpgCreateCanvasHooked) {
                Bitmap.prototype.__hrpgCreateCanvasHooked = true;
                var origBmCreateCanvas = Bitmap.prototype._createCanvas;
                Bitmap.prototype._createCanvas = function(w, h) {
                    var r = origBmCreateCanvas.apply(this, arguments);
                    if (window.__hrpgInWinSkin > 0) preferCpu(this);
                    return r;
                };
            }
        }
        if (typeof SceneManager !== 'undefined' && typeof SceneManager.snapForBackground === 'function') {
            var origSnapBg = SceneManager.snapForBackground;
            var inSnapForBg = 0;
            var reusableBg = null;
            var reusableRt = null;
            var hookedBitmapSnap = false;
            var snapProbe = Bitmap && Bitmap.snap ? (Bitmap.snap.__hrpgOrigSnap || Bitmap.snap) : null;
            if (typeof Bitmap !== 'undefined' && typeof Bitmap.snap === 'function' &&
                typeof Graphics !== 'undefined' && typeof Graphics.isWebGL === 'function' &&
                !Graphics.isWebGL() && normSrc(snapProbe).indexOf('PIXI.RenderTexture.create') >= 0) {
                var origBitmapSnap = Bitmap.snap;
                Bitmap.snap = function(stage) {
                    if (inSnapForBg > 0 && !window.__hrpgNoReuseBgSnap &&
                        Graphics._renderer && typeof Graphics._renderer.render === 'function' &&
                        Graphics.width > 0 && Graphics.height > 0) {
                        if (stage && stage === SceneManager._scene &&
                            typeof window.__hrpgFlushMapVisuals === 'function') {
                            window.__hrpgFlushMapVisuals();
                        }
                        var w = Graphics.width, h = Graphics.height;
                        if (!reusableBg || reusableBg.width !== w || reusableBg.height !== h) {
                            if (reusableBg) release(reusableBg);
                            reusableBg = new Bitmap(w, h);
                            reusableRt = {
                                width: w,
                                height: h,
                                _canvasRenderTarget: {
                                    canvas: reusableBg._canvas,
                                    context: reusableBg._context,
                                    resolution: 1
                                }
                            };
                        }
                        var ctx = reusableBg._context;
                        ctx.setTransform(1, 0, 0, 1, 0, 0);
                        ctx.clearRect(0, 0, w, h);
                        if (stage) {
                            Graphics._renderer.render(stage, reusableRt);
                            if (stage.worldTransform && typeof stage.worldTransform.identity === 'function') {
                                stage.worldTransform.identity();
                            }
                        }
                        reusableBg._setDirty();
                        return reusableBg;
                    }
                    return origBitmapSnap.apply(this, arguments);
                };
                hookedBitmapSnap = true;
                console.log('[win-release] persistent Bitmap.snap FBO reuse on');
            }
            SceneManager.snapForBackground = function() {
                var prevBg = this._backgroundBitmap;
                inSnapForBg++;
                var r;
                try {
                    r = origSnapBg.apply(this, arguments);
                } finally {
                    inSnapForBg--;
                }
                if (prevBg && prevBg !== this._backgroundBitmap && prevBg !== reusableBg) release(prevBg);
                return r;
            };
            if (!hookedBitmapSnap) console.log('[win-release] snapForBackground release hook on');
        }
        if (typeof Scene_Base !== 'undefined' && typeof Scene_Base.prototype.detachReservation === 'function') {
            var origDetach = Scene_Base.prototype.detachReservation;
            Scene_Base.prototype.detachReservation = function() {
                var r = origDetach.apply(this, arguments);
                releaseSceneOnce(this);
                return r;
            };
        }
        // Persistent Spriteset_Map stash across Scene_MenuBase transitions
        // (MV & MZ): avoids destroying and rebuilding Tilemap layers, character
        // sprites, picture sprites, and lighting on every pause/item/equip close.
        var stashedMap = null;
        window.__hrpgStashedMapSpriteset = function() { return stashedMap && stashedMap.spriteset; };
        function discardStashedMap() {
            if (!stashedMap) return;
            var s = stashedMap.spriteset;
            stashedMap = null;
            if (s) {
                s.__hrpgStashed = false;
                releaseSceneTree(s, 1, []);
                if (typeof s.destroy === 'function' && !s._destroyed) {
                    try { s.destroy(); } catch (e) {}
                }
            }
        }
        function isMenuStashTarget(nextScene) {
            if (!nextScene || typeof Scene_MenuBase !== 'function') return false;
            if (!(nextScene instanceof Scene_MenuBase)) return false;
            if (typeof Scene_Load === 'function' && nextScene instanceof Scene_Load) return false;
            return true;
        }
        if (typeof Scene_Map === 'function' && Scene_Map.prototype &&
            typeof Scene_Map.prototype.createSpriteset === 'function' &&
            typeof Scene_Map.prototype.terminate === 'function' &&
            !window.__hrpgNoMapStash) {
            var csSrc = normSrc(Scene_Map.prototype.createSpriteset);
            var csStockMv = 'function(){this._spriteset=newSpriteset_Map();this.addChild(this._spriteset);}';
            var csStockMz = 'function(){this._spriteset=newSpriteset_Map();this.addChild(this._spriteset);this._spriteset.update();}';
            if (csSrc === csStockMv || csSrc === csStockMz) {
                var origCreateSpriteset = Scene_Map.prototype.createSpriteset;
                var origMapTerminate = Scene_Map.prototype.terminate;
                Scene_Map.prototype.terminate = function() {
                    var sp = this._spriteset;
                    var shouldStash = sp && !sp._destroyed &&
                        typeof SceneManager !== 'undefined' && isMenuStashTarget(SceneManager._nextScene) &&
                        typeof $gameMap === 'object' && $gameMap && Array.isArray($gameMap._events);
                    var r = origMapTerminate.apply(this, arguments);
                    if (shouldStash && sp && !sp._destroyed) {
                        discardStashedMap();
                        if (typeof sp.__hrpgBaseChildren === 'number' && Array.isArray(sp.children)) {
                            while (sp.children.length > sp.__hrpgBaseChildren) {
                                var extra = sp.children[sp.children.length - 1];
                                sp.removeChild(extra);
                                releaseSceneTree(extra, 1, []);
                                if (extra && typeof extra.destroy === 'function' && !extra._destroyed) {
                                    try { extra.destroy(); } catch (e) {}
                                }
                            }
                        }
                        if (sp.parent === this) this.removeChild(sp);
                        sp.__hrpgStashed = true;
                        stashedMap = {
                            spriteset: sp,
                            mapRef: $gameMap,
                            mapId: $gameMap.mapId(),
                            tilesetId: $gameMap._tilesetId,
                            eventsLen: $gameMap._events.length
                        };
                    }
                    return r;
                };
                Scene_Map.prototype.createSpriteset = function() {
                    if (stashedMap) {
                        var st = stashedMap;
                        var ok = typeof $gameMap === 'object' && $gameMap &&
                            st.mapRef === $gameMap &&
                            st.mapId === $gameMap.mapId() &&
                            st.tilesetId === $gameMap._tilesetId &&
                            Array.isArray($gameMap._events) &&
                            st.eventsLen === $gameMap._events.length &&
                            st.spriteset && !st.spriteset._destroyed;
                        if (ok) {
                            stashedMap = null;
                            var s = st.spriteset;
                            s.__hrpgStashed = false;
                            this._spriteset = s;
                            this.addChild(s);
                            if (typeof s.update === 'function') s.update();
                            return;
                        }
                        discardStashedMap();
                    }
                    var out = origCreateSpriteset.call(this);
                    if (this._spriteset && Array.isArray(this._spriteset.children)) {
                        this._spriteset.__hrpgBaseChildren = this._spriteset.children.length;
                    }
                    return out;
                };
                console.log('[win-release] persistent Spriteset_Map menu stash on');
            }
        }
        if (typeof SceneManager !== 'undefined' && typeof SceneManager.changeScene === 'function') {
            var origChangeScene = SceneManager.changeScene;
            SceneManager.changeScene = function() {
                var prev = this._scene;
                var r = origChangeScene.apply(this, arguments);
                if (prev && this._scene !== prev) {
                    releaseSceneOnce(prev);
                    if (stashedMap && this._scene &&
                        !(typeof Scene_Map === 'function' && this._scene instanceof Scene_Map) &&
                        !isMenuStashTarget(this._scene)) {
                        discardStashedMap();
                    }
                }
                return r;
            };
        }
        console.log('[win-release] window + post-terminate scene canvas release on');
    }

    // ---- Battle images: load before the fight, free after it ----------------
    //
    // A skill animation sheet (F&H: 960x768 or 960x1152) stays in the image
    // cache after its battle. Over a long session they fill the Vita's
    // texture memory, and then every new sheet fails to get a texture: each
    // failed draw cost ~1.1 s (F&H2 fights at 5 fps after a map tour).
    //
    // So each fight loads what it can use while it starts (the loading wait
    // and the battle transition hide it, and the first attack then draws at
    // full speed), and every Scene_Map start frees the battle images nothing
    // on screen still draws: skill animations, enemies, battle backgrounds.
    // Map character sheets stay cached (the 24M pixel cache cap exists to
    // keep them across battles). A freed image simply loads again next time.
    var battleImg = window.__hrpgBattleImages = {
        flushes: 0, released: 0, releasedPx: 0, preloads: 0, preloaded: 0
    };
    var kFlushFolders = ['img/animations/', 'img/enemies/', 'img/sv_enemies/',
                         'img/battlebacks1/', 'img/battlebacks2/'];
    var kMaxPreloadSheets = 24, kFirstSheets = 8;

    function isFlushKey(key) {
        for (var i = 0; i < kFlushFolders.length; i++) {
            if (key.indexOf(kFlushFolders[i]) !== -1) return true;
        }
        return false;
    }

    // Every bitmap the given display tree (or a scene's own fields) draws.
    function collectInUse(node, depth, used, seen) {
        if (!node || typeof node !== 'object' || depth > 14) return;
        if (seen.indexOf(node) !== -1) return;
        seen.push(node);
        var b = node._bitmap;
        if (b) used.push(b);
        if (node._bitmap1) used.push(node._bitmap1);
        if (node._bitmap2) used.push(node._bitmap2);
        if (Array.isArray(node.bitmaps)) {
            for (var t = 0; t < node.bitmaps.length; t++) if (node.bitmaps[t]) used.push(node.bitmaps[t]);
        }
        var ch = node.children;
        if (ch && ch.length) {
            for (var i = 0; i < ch.length; i++) collectInUse(ch[i], depth + 1, used, seen);
        }
        if (depth === 0) {
            var keys = Object.keys(node);
            for (var k = 0; k < keys.length; k++) {
                var key = keys[k];
                if (key === 'parent' || key === '_parent' || key === 'children') continue;
                var val = node[key];
                if (val && typeof val === 'object' && Array.isArray(val.children))
                    collectInUse(val, 1, used, seen);
            }
        }
    }

    function releaseCachedBitmap(b) {
        if (!b || b.__hrpgShared) return 0;
        var px = (b.width * b.height) || 0;
        var cvs = [b.__canvas, b._canvas, b._image && b._image.__canvas];
        for (var i = 0; i < cvs.length; i++) {
            var cv = cvs[i];
            if (cv && !cv.__hrpgShared && typeof cv.__hrpgRelease === 'function') cv.__hrpgRelease();
        }
        return px;
    }

    // MV keeps ImageCache entries ({bitmap, reservationId}) keyed path:hue;
    // MZ keeps bitmaps in ImageManager._cache keyed by url.
    function cacheEntries() {
        var out = [];
        if (typeof ImageManager === 'undefined') return out;
        var mv = ImageManager._imageCache && ImageManager._imageCache._items;
        if (mv) {
            Object.keys(mv).forEach(function(k) {
                var it = mv[k];
                if (it && !it.reservationId) out.push({ store: mv, key: k, bitmap: it.bitmap });
            });
        } else if (ImageManager._cache && typeof ImageManager._cache === 'object') {
            var mz = ImageManager._cache;
            Object.keys(mz).forEach(function(k) { out.push({ store: mz, key: k, bitmap: mz[k] }); });
        }
        return out;
    }

    function flushBattleImages(scene, why) {
        if (window.__hrpgBattleImagesOff) return;
        var entries = cacheEntries().filter(function(e) { return isFlushKey(e.key); });
        if (!entries.length) return;
        var used = [];
        collectInUse(scene, 0, used, []);
        var stashed = typeof window.__hrpgStashedMapSpriteset === 'function' ? window.__hrpgStashedMapSpriteset() : null;
        if (stashed) collectInUse(stashed, 1, used, []);
        var n = 0, px = 0;
        for (var i = 0; i < entries.length; i++) {
            var e = entries[i], b = e.bitmap;
            if (b && used.indexOf(b) !== -1) continue;
            if (b && typeof b.isReady === 'function' && !b.isReady()) continue; // still loading
            delete e.store[e.key];
            px += releaseCachedBitmap(b);
            n++;
        }
        battleImg.flushes++;
        battleImg.released += n;
        battleImg.releasedPx += px;
        if (n) console.log('[battle-img] ' + why + ': freed ' + n + ' images (' +
                           (px / 1e6).toFixed(1) + 'M px), kept ' + (entries.length - n) + ' in use');
    }

    // Animation ids a fight can show, in two lists. "first": what the
    // opening turns use (the enemies' skills, also enemies a troop event turns
    // them into, troop "Show Battle Animation" commands, normal attacks). The
    // fight waits for these. "later": the rest of the party's skills and
    // battle items, loaded one at a time once the fight runs (Trench Face:
    // waiting for all of them froze the battle start 1.4 s).
    function battleAnimationIds() {
        var first = [], later = [], seenIds = {};
        function add(list, id) {
            if (id > 0 && !seenIds[id] && $dataAnimations[id]) { seenIds[id] = true; list.push(id); }
        }
        function addSkill(list, sid) { var s = $dataSkills[sid]; if (s) add(list, s.animationId); }
        var enemyIds = [];
        $gameTroop.members().forEach(function(m) { enemyIds.push(m.enemyId()); });
        var troop = $gameTroop.troop && $gameTroop.troop();
        if (troop && troop.pages) {
            troop.pages.forEach(function(p) {
                (p.list || []).forEach(function(c) {
                    if (c.code === 336 && c.parameters) enemyIds.push(c.parameters[1]);
                    if (c.code === 337 && c.parameters) add(first, c.parameters[1]);
                });
            });
        }
        enemyIds.forEach(function(eid) {
            var en = $dataEnemies[eid];
            if (en && en.actions) en.actions.forEach(function(a) { addSkill(first, a.skillId); });
        });
        var members = $gameParty.battleMembers();
        members.forEach(function(a) {
            if (typeof a.attackAnimationId1 === 'function') add(first, a.attackAnimationId1());
            if (typeof a.attackAnimationId2 === 'function') add(first, a.attackAnimationId2());
        });
        members.forEach(function(a) {
            a.skills().forEach(function(s) { if (s) add(later, s.animationId); });
        });
        $gameParty.items().forEach(function(it) {
            if (it && (it.occasion === 0 || it.occasion === 1)) add(later, it.animationId);
        });
        return { first: first, later: later };
    }

    var warmCanvas = null;
    // Draw one pixel of a loaded sheet so its texture is made now, during
    // the loading wait, not at the first frame the animation shows.
    function warmTexture(b) {
        try {
            if (!warmCanvas) {
                warmCanvas = document.createElement('canvas');
                warmCanvas.width = 1;
                warmCanvas.height = 1;
            }
            var src = b.__canvas || b._canvas || b._image;
            if (src && b.width > 0) warmCanvas.getContext('2d').drawImage(src, 0, 0, 1, 1, 0, 0, 1, 1);
        } catch (e) {}
    }

    // Only files that exist: a missing one would put MV's "Loading Error"
    // screen up for a sheet the fight might never have shown.
    function animationSheetExists(name) {
        var fe = window.__hrpgFileExists;
        var p = 'img/animations/' + name + '.png';
        if (fe(p) || fe(p + '_')) return true;
        if (typeof Decrypter !== 'undefined' && Decrypter.hasEncryptedImages &&
            typeof Decrypter.extToEncryptExt === 'function' && fe(Decrypter.extToEncryptExt(p))) return true;
        return false;
    }

    var laterSheets = [];
    function sheetNames(ids, out) {
        for (var i = 0; i < ids.length; i++) {
            var an = $dataAnimations[ids[i]];
            var names = [[an.animation1Name, an.animation1Hue], [an.animation2Name, an.animation2Hue]];
            for (var j = 0; j < 2; j++) {
                if (!names[j][0]) continue;
                var dup = false;
                for (var k = 0; k < out.length; k++) if (out[k][0] === names[j][0] && out[k][1] === (names[j][1] || 0)) dup = true;
                if (!dup) out.push([names[j][0], names[j][1] || 0]);
            }
        }
        return out;
    }
    function loadSheet(sheet) {
        if (!animationSheetExists(sheet[0])) return false;
        var b = ImageManager.loadAnimation(sheet[0], sheet[1]);
        if (b && typeof b.addLoadListener === 'function') b.addLoadListener(warmTexture);
        return true;
    }

    function preloadBattleAnimations() {
        laterSheets = [];
        if (window.__hrpgBattleImagesOff || typeof window.__hrpgFileExists !== 'function') return;
        if (typeof ImageManager === 'undefined' || typeof ImageManager.loadAnimation !== 'function') return;
        var ids;
        try { ids = battleAnimationIds(); } catch (e) { return; }
        var first = sheetNames(ids.first, []), sheets = 0;
        for (var i = 0; i < first.length; i++) {
            if (sheets < kFirstSheets) { if (loadSheet(first[i])) sheets++; }
            else laterSheets.push(first[i]);
        }
        var later = sheetNames(ids.later, first.slice());
        for (var j = first.length; j < later.length && laterSheets.length < kMaxPreloadSheets; j++)
            laterSheets.push(later[j]);
        battleImg.preloads++;
        battleImg.preloaded += sheets;
        console.log('[battle-img] preload ' + sheets + ' animation sheets now, ' + laterSheets.length + ' during the fight');
    }

    // One later sheet every 20 frames while the fight runs.
    if (typeof Scene_Battle !== 'undefined' && Scene_Battle.prototype &&
        typeof Scene_Battle.prototype.update === 'function') {
        var battleUpdate = Scene_Battle.prototype.update;
        var laterTick = 0;
        Scene_Battle.prototype.update = function() {
            var r = battleUpdate.apply(this, arguments);
            if (laterSheets.length && ++laterTick >= 20) {
                laterTick = 0;
                try { loadSheet(laterSheets.shift()); } catch (e) { laterSheets = []; }
            }
            return r;
        };
    }

    if (typeof BattleManager !== 'undefined' && typeof BattleManager.setup === 'function') {
        var origSetup = BattleManager.setup;
        BattleManager.setup = function() {
            var r = origSetup.apply(this, arguments);
            preloadBattleAnimations();
            return r;
        };
    }
    if (typeof Scene_Map !== 'undefined' && Scene_Map.prototype &&
        typeof Scene_Map.prototype.start === 'function') {
        var mapStartFlush = Scene_Map.prototype.start;
        Scene_Map.prototype.start = function() {
            var r = mapStartFlush.apply(this, arguments);
            try { flushBattleImages(this, 'map start'); } catch (e) {}
            return r;
        };
    }

    var bootStart = Scene_Boot.prototype.start;
    Scene_Boot.prototype.start = function() {
        apply();
        return bootStart.apply(this, arguments);
    };
    if (typeof Scene_Title !== 'undefined' && Scene_Title.prototype &&
        typeof Scene_Title.prototype.start === 'function') {
        var titleStart = Scene_Title.prototype.start;
        Scene_Title.prototype.start = function() {
            apply();
            return titleStart.apply(this, arguments);
        };
    }
    if (typeof Scene_Map !== 'undefined' && Scene_Map.prototype &&
        typeof Scene_Map.prototype.start === 'function') {
        var mapStart = Scene_Map.prototype.start;
        Scene_Map.prototype.start = function() {
            apply();
            return mapStart.apply(this, arguments);
        };
    }
})();
