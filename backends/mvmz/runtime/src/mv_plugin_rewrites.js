// HardRPG plugin source rewrites: exact-text swaps in popular plugins that
// redo the same pure work every tick. jsbridge passes each plugin file through
// __hrpgRewritePluginSource before evaluating it. A rule applies only when all
// of its texts are found; otherwise the plugin loads unchanged.
(function() {
    'use strict';
    // Pure helpers with caches. The callers mutate split results (shift), so
    // the split cache hands out copies.
    var splitCache = new Map();
    window.__hrpgSplitSpace = function(s) {
        if (typeof s !== 'string') return s.split(' ');
        var a = splitCache.get(s);
        if (a === undefined) {
            if (splitCache.size > 4096) splitCache.clear();
            a = s.split(' ');
            splitCache.set(s, a);
        }
        return a.slice();
    };
    // A read-only stand-in for a split note that the caller only shift()s:
    // same words in the same order, undefined past the end, no array copy.
    function NoteCursor(a) { this.a = a; this.i = 0; }
    NoteCursor.prototype.shift = function() { return this.i < this.a.length ? this.a[this.i++] : undefined; };
    var sharedCursor = new NoteCursor(null);
    window.__hrpgNoteArgs = function(s) {
        if (typeof s !== 'string') return s.split(' ');
        var a = splitCache.get(s);
        if (a === undefined) {
            if (splitCache.size > 4096) splitCache.clear();
            a = s.split(' ');
            splitCache.set(s, a);
        }
        sharedCursor.a = a;
        sharedCursor.i = 0;
        return sharedCursor;
    };
    var lowerCache = new Map();
    window.__hrpgShiftLower = function(args) {
        var w = args.shift();
        if (typeof w !== 'string') return w.toLowerCase();
        var l = lowerCache.get(w);
        if (l === undefined) {
            if (lowerCache.size > 4096) lowerCache.clear();
            l = w.toLowerCase();
            lowerCache.set(w, l);
        }
        return l;
    };
    var lcIn = null, lcOut = null;
    window.__hrpgLowerCase = function(s) {
        if (s === lcIn && lcIn !== null) return lcOut;
        var out = s.toLowerCase();
        lcIn = s; lcOut = out;
        return out;
    };
    var seIn = null, sePat = null, seOut = -1;
    window.__hrpgSearch = function(s, pat) {
        if (typeof pat !== 'string') return s.search(pat);
        if (s === seIn && pat === sePat && seIn !== null) return seOut;
        var out = s.search(pat);
        seIn = s; sePat = pat; seOut = out;
        return out;
    };

    // QM+CollisionMap: Bitmap.getColor reads the whole collision bitmap with
    // one getImageData (23 MB for a 2400x2400 map; Felvidek ran out of
    // memory at its first walk). ctx.__hrpgPixel answers one exact pixel
    // from the image's compressed copy; -1 means it cannot, and the stock
    // path runs. Same '#rrggbb' / '#00000000' strings as the plugin.
    var exactHex = new Map();
    window.__hrpgExactColor = function(b, x, y) {
        if (b.__hrpgNoExact) return null;
        // Read the loaded image's own canvas while the bitmap has none yet,
        // so the lookup never makes the bitmap copy the image.
        var img = b.__canvas ? null : b._image;
        var ctx = img && img.__canvas && img.__canvas.width === b.width && img.__canvas.height === b.height
            ? img.__canvas.getContext('2d') : b._context;
        if (!ctx || typeof ctx.__hrpgPixel !== 'function') { b.__hrpgNoExact = true; return null; }
        x = Math.floor(x);
        y = Math.floor(y);
        if (x >= b.width || x < 0 || y >= b.height || y < 0) return '#00000000';
        var v = ctx.__hrpgPixel(x, y);
        if (v < 0) { b.__hrpgNoExact = true; return null; }
        if ((v & 255) === 0) return '#00000000';
        var rgb = Math.floor(v / 256);
        var hex = exactHex.get(rgb);
        if (hex === undefined) {
            hex = '#' + (0x1000000 + rgb).toString(16).slice(1);
            exactHex.set(rgb, hex);
        }
        return hex;
    };

    var txDm = null, txEvs = null, txLen = -1, txIdx = [], txAll = [], txCalls = 0;
    window.__hrpgTerraxEvents = function(dm) {
        var evs = dm && dm.events;
        if (!evs) return [];
        if (dm === txDm && evs === txEvs && evs.length === txLen) {
            return ++txCalls <= 4 ? txAll : txIdx;
        }
        var out = [], all = [], firstAdded = false;
        for (var i = 0; i < evs.length; i++) {
            all.push(i);
            var ev = evs[i];
            if (!ev) continue;
            var note = ev.note;
            var isLight = false;
            if (typeof note === 'string' && note.length >= 4) {
                var sp = note.indexOf(' ');
                var cmd = (sp >= 0 ? note.slice(0, sp) : note).toLowerCase();
                isLight = (cmd === 'light' || cmd === 'fire' || cmd === 'daynight' || cmd === 'flashlight');
            }
            if (isLight || !firstAdded) {
                out.push(i);
                firstAdded = true;
            }
        }
        txDm = dm; txEvs = evs; txLen = evs.length; txIdx = out; txAll = all; txCalls = 1;
        return all;
    };

    var hexValidCache = new Map();
    var hexValidRe = /(^#[0-9A-F]{6}$)|(^#[0-9A-F]{3}$)/i;
    window.__hrpgIsHexColor = function(s) {
        if (typeof s !== 'string') return false;
        var v = hexValidCache.get(s);
        if (v === undefined) {
            if (hexValidCache.size > 1024) hexValidCache.clear();
            v = hexValidRe.test(s);
            hexValidCache.set(s, v);
        }
        return v;
    };
    var hexRgbCache = new Map();
    var hexRgbRe = /^#?([a-f\d]{2})([a-f\d]{2})([a-f\d]{2})$/i;
    window.__hrpgHexToRgb = function(hex) {
        if (typeof hex !== 'string') return null;
        var v = hexRgbCache.get(hex);
        if (v === undefined) {
            if (hexRgbCache.size > 1024) hexRgbCache.clear();
            var m = hexRgbRe.exec(hex);
            v = m ? { r: parseInt(m[1], 16), g: parseInt(m[2], 16), b: parseInt(m[3], 16) } : null;
            hexRgbCache.set(hex, v);
        }
        return v;
    };

    // Galv_ImageCache boot deferral: keep system/title images synchronous at
    // boot, and trickle pictures/characters/enemies after Scene_Boot finishes
    // so large flat img/ folders do not stall boot for 25-30s or pin VRAM.
    var galvQueue = [];
    var galvTickArmed = false;
    var galvTickPhase = 0;
    function armGalvTrickle() {
        if (galvTickArmed || typeof SceneManager === 'undefined' || !SceneManager.updateScene) return;
        galvTickArmed = true;
        var origUpdateScene = SceneManager.updateScene;
        SceneManager.updateScene = function() {
            origUpdateScene.call(this);
            if (galvQueue.length === 0) return;
            var sc = this._scene;
            // Only trickle while idling on Scene_Title after it has started
            // and no scene transition is pending. Loading during !sceneStarted
            // keeps ImageManager.isReady() false across Scene_PretitleMap, and
            // loading unused pictures during Scene_Map stalls gameplay frames.
            if (!sc || !this._sceneStarted || this._nextScene) return;
            if (typeof Scene_Title === 'undefined' || !(sc instanceof Scene_Title)) return;
            if (typeof ImageManager === 'undefined' || !ImageManager.isReady || !ImageManager.isReady()) return;
            if ((++galvTickPhase & 7) !== 0) return; // 1 image every 8 frames (~7.5/s)
            var item = galvQueue.shift();
            if (item && ImageManager.loadBitmap) {
                try {
                    ImageManager.loadBitmap('img/' + item[0] + '/', item[1], 0, false);
                } catch (e) {}
            }
        };
    }
    window.__hrpgDeferGalvCache = function(folder, img) {
        if (!img) return;
        if (folder === 'system' || folder === 'titles1' || folder === 'titles2') {
            if (typeof Galv !== 'undefined' && Galv.CACHE && Galv.CACHE.load)
                Galv.CACHE.load(folder, img);
            return;
        }
        galvQueue.push([folder, img]);
        armGalvTrickle();
    };

    // Batched native radial-light renderer for TerraxLighting:
    // accumulates all per-frame lights into a Float32Array and submits one
    // ctx.__hrpgDrawRadialLights() call (1 GXM render target pass, pre-baked
    // radial texture for grayscale lights, zero per-light createRadialGradient).
    var lightBuf = new Float32Array(128 * 12);
    window.__hrpgLightBatchBegin = function(bmp) {
        bmp.__hrpgBatch = true;
        bmp.__hrpgBatchN = 0;
        bmp.__hrpgBgR = 0;
        bmp.__hrpgBgG = 0;
        bmp.__hrpgBgB = 0;
    };
    window.__hrpgLightBatchFlush = function(bmp) {
        if (!bmp || !bmp.__hrpgBatch) return;
        bmp.__hrpgBatch = false;
        var n = bmp.__hrpgBatchN || 0;
        bmp.__hrpgBatchN = 0;
        var ctx = bmp._context;
        if (ctx && typeof ctx.__hrpgDrawRadialLights === 'function' &&
            ctx.__hrpgDrawRadialLights(bmp.__hrpgBgR || 0, bmp.__hrpgBgG || 0, bmp.__hrpgBgB || 0, lightBuf, n)) {
            bmp._setDirty();
            return;
        }
        // Fallback if backend refused (e.g. tiny canvas)
        bmp.fillRect(0, 0, bmp.width, bmp.height, 'black');
    };
    window.__hrpgLightBatchTint = function(bmp, x1, y1, color1) {
        if (!bmp || !bmp.__hrpgBatch) return false;
        var ctx = bmp._context;
        if (x1 !== 0 || y1 !== 0 || (ctx && ctx.globalCompositeOperation !== 'lighter')) {
            window.__hrpgLightBatchFlush(bmp);
            return false;
        }
        if (!color1 || color1 === 'black' || color1 === '#000000') return true;
        var rgb = window.__hrpgHexToRgb(color1);
        if (!rgb) {
            window.__hrpgLightBatchFlush(bmp);
            return false;
        }
        bmp.__hrpgBgR = Math.min(1, (bmp.__hrpgBgR || 0) + rgb.r / 255);
        bmp.__hrpgBgG = Math.min(1, (bmp.__hrpgBgG || 0) + rgb.g / 255);
        bmp.__hrpgBgB = Math.min(1, (bmp.__hrpgBgB || 0) + rgb.b / 255);
        return true;
    };
    window.__hrpgLightBatchPush = function(bmp, x1, y1, r1, r2, color1, color2, flicker, brightness, direction, fRadShift, fColShift) {
        if (!bmp || !bmp.__hrpgBatch) return false;
        if (color2 !== 'black' && color2 !== '#000000') {
            window.__hrpgLightBatchFlush(bmp);
            return false;
        }
        var rgb = (color1 === '#FFFFFF' || color1 === '#ffffff') ? { r: 255, g: 255, b: 255 } :
                  (color1 === 'black' || color1 === '#000000') ? { r: 0, g: 0, b: 0 } :
                  window.__hrpgHexToRgb(color1);
        if (!rgb) {
            window.__hrpgLightBatchFlush(bmp);
            return false;
        }
        var r = rgb.r, g = rgb.g, b = rgb.b;
        if (flicker === true) {
            var wait = Math.floor(Math.random() * 8 + 1);
            if (wait === 1) {
                var gradrnd = Math.floor(Math.random() * (fRadShift || 7) + 1);
                var fcs = fColShift || 10;
                var colorrnd = Math.floor(Math.random() * fcs - fcs * 0.5);
                g += colorrnd;
                if (g < 0) g = 0; else if (g > 255) g = 255;
                r2 = r2 - gradrnd;
                if (r2 < 0) r2 = 0;
            }
        }
        if (r2 <= 0) return true;
        var s = bmp.__hrpgScale || 1;
        var dir = Number(direction || 0);
        var qx0, qy0, qx1, qy1;
        if (dir === 0) {
            qx0 = (x1 - r2) * s; qy0 = (y1 - r2) * s;
            qx1 = (x1 + r2) * s; qy1 = (y1 + r2) * s;
        } else {
            var pw = $gameMap.tileWidth() * 0.5, ph = $gameMap.tileHeight() * 0.5;
            if (dir === 1) { qx0 = (x1 - r2) * s; qy0 = (y1 - ph) * s; qx1 = (x1 + r2) * s; qy1 = (y1 - ph + r2 * 2) * s; }
            else if (dir === 2) { qx0 = (x1 - r2) * s; qy0 = (y1 - r2) * s; qx1 = (x1 + pw) * s; qy1 = (y1 + r2) * s; }
            else if (dir === 3) { qx0 = (x1 - r2) * s; qy0 = (y1 - r2) * s; qx1 = (x1 + r2) * s; qy1 = (y1 + ph) * s; }
            else if (dir === 4) { qx0 = (x1 - pw) * s; qy0 = (y1 - r2) * s; qx1 = (x1 - pw + r2 * 2) * s; qy1 = (y1 + r2) * s; }
            else return true;
        }
        if (qx0 < 0) qx0 = 0;
        if (qy0 < 0) qy0 = 0;
        if (qx1 > bmp.width) qx1 = bmp.width;
        if (qy1 > bmp.height) qy1 = bmp.height;
        if (qx1 <= qx0 || qy1 <= qy0) return true;

        var n = bmp.__hrpgBatchN || 0;
        if ((n + 1) * 12 > lightBuf.length) {
            var bigger = new Float32Array(lightBuf.length * 2);
            bigger.set(lightBuf);
            lightBuf = bigger;
        }
        var o = n * 12;
        lightBuf[o]     = x1 * s;
        lightBuf[o + 1] = y1 * s;
        lightBuf[o + 2] = r1 * s;
        lightBuf[o + 3] = r2 * s;
        lightBuf[o + 4] = r / 255;
        lightBuf[o + 5] = g / 255;
        lightBuf[o + 6] = b / 255;
        lightBuf[o + 7] = brightness ? Number(brightness) : 0;
        lightBuf[o + 8]  = qx0;
        lightBuf[o + 9]  = qy0;
        lightBuf[o + 10] = qx1;
        lightBuf[o + 11] = qy1;
        bmp.__hrpgBatchN = n + 1;
        return true;
    };

    // Pre-parsed per-map static TerraxLighting event table. Avoids re-splitting
    // event notes, regex-validating hex colors, and hex->RGB parsing every frame.
    var tpDm = null, tpEvs = null, tpLen = -1, tpCache = null;
    window.__hrpgTerraxParsed = function(dm) {
        var evs = dm && dm.events;
        if (!evs) return { hasLight: false, hasDaynight: false, lights: [] };
        if (dm === tpDm && evs === tpEvs && evs.length === tpLen && tpCache) return tpCache;
        var lights = [], hasLight = false, hasDaynight = false;
        for (var i = 0; i < evs.length; i++) {
            var ev = evs[i];
            if (!ev || typeof ev.note !== 'string' || ev.note.length < 4) continue;
            var args = ev.note.split(' ');
            var cmd = args.shift().toLowerCase();
            if (cmd === 'daynight') {
                hasLight = true;
                hasDaynight = true;
                continue;
            }
            if (cmd !== 'light' && cmd !== 'fire' && cmd !== 'flashlight') continue;
            hasLight = true;
            var isFire = (cmd === 'fire');
            var isFlash = (cmd === 'flashlight');
            var radius = 1, flashLen = 8, flashW = 12;
            if (isFlash) {
                flashLen = Number(args.shift());
                flashW = Number(args.shift());
            } else {
                radius = Number(args.shift());
            }
            if (!(radius >= 0)) continue;
            var colorHex = args.shift();
            if (!window.__hrpgIsHexColor(colorHex)) colorHex = '#FFFFFF';
            var rgb = (colorHex === '#FFFFFF' || colorHex === '#ffffff') ? { r: 255, g: 255, b: 255 } :
                      (window.__hrpgHexToRgb(colorHex) || { r: 255, g: 255, b: 255 });
            var brightness = 0.0, dir = 0;
            var nextArg = args.shift();
            if (nextArg !== undefined) {
                var k0 = nextArg.charCodeAt(0);
                if (k0 === 98 || k0 === 66) { // 'b'/'B'
                    brightness = Number(nextArg.substring(1)) / 100;
                    nextArg = args.shift();
                    k0 = nextArg !== undefined ? nextArg.charCodeAt(0) : 0;
                }
                if (k0 === 100 || k0 === 68) { // 'd'/'D'
                    dir = Number(nextArg.substring(1)) || 0;
                    nextArg = args.shift();
                }
            }
            var lightid = nextArg !== undefined ? nextArg : 0;
            var flashDir = 4;
            if (isFlash) {
                var tldir = Number(args.shift());
                if (!isNaN(tldir)) {
                    if (tldir == 1) flashDir = 8;
                    else if (tldir == 2) flashDir = 6;
                    else if (tldir == 3) flashDir = 2;
                    else if (tldir == 4) flashDir = 4;
                }
            }
            lights.push({
                id: ev.id, x: ev.x, y: ev.y,
                isFire: isFire, isFlash: isFlash,
                r: radius, cr: rgb.r, cg: rgb.g, cb: rgb.b, colorHex: colorHex,
                brightness: brightness, dir: dir, lightid: lightid,
                flashLen: flashLen, flashW: flashW, flashDir: flashDir
            });
        }
        tpDm = dm; tpEvs = evs; tpLen = evs.length;
        tpCache = { hasLight: hasLight, hasDaynight: hasDaynight, lights: lights };
        return tpCache;
    };

    window.__hrpgTerraxEmitLights = function(bmp, dm, dx, dy, pw, ph, killswitch, lightIds, lightStates, moveIds, moveX, moveY, moveDir, fRadShift, fColShift) {
        var parsed = window.__hrpgTerraxParsed(dm);
        var lights = parsed.lights, nLights = lights.length;
        var hasKill = (killswitch === 'A' || killswitch === 'B' || killswitch === 'C' || killswitch === 'D');
        var mapId = $gameMap.mapId();
        var scrollType = dm.scrollType;
        var loopX = (scrollType === 2 || scrollType === 3);
        var loopY = (scrollType === 1 || scrollType === 3);
        var mapW = loopX ? $gameMap.width() : 0;
        var mapH = loopY ? $gameMap.height() : 0;
        var moveLen = moveIds ? moveIds.length : 0;
        var lidLen = lightIds ? lightIds.length : 0;
        var s = bmp.__hrpgScale || 1;
        var bw = bmp.width, bh = bmp.height;
        var halfPw = pw * 0.5, halfPh = ph * 0.5;
        var useBatch = !!bmp.__hrpgBatch;
        for (var i = 0; i < nLights; i++) {
            var L = lights[i];
            var state = true;
            if (L.lightid > 0) {
                state = false;
                for (var j = 0; j < lidLen; j++) {
                    if (lightIds[j] == L.lightid) {
                        state = lightStates[j];
                        var dkey = mapId + ',' + L.id + ',D';
                        if (state == true) {
                            if (!$gameSelfSwitches.value(dkey)) $gameSelfSwitches.setValue(dkey, true);
                        } else {
                            if ($gameSelfSwitches.value(dkey)) $gameSelfSwitches.setValue(dkey, false);
                        }
                    }
                }
            }
            if (hasKill) {
                var kkey = mapId + ',' + L.id + ',' + killswitch;
                if ($gameSelfSwitches.value(kkey) == true) state = false;
            }
            if (!state) continue;
            var lpx = L.x, lpy = L.y, ldir = L.flashDir;
            for (var m = 0; m < moveLen; m++) {
                if (moveIds[m] == L.id) {
                    lpx = moveX[m]; lpy = moveY[m]; ldir = moveDir[m];
                }
            }
            var lx1 = halfPw + (lpx - dx) * pw;
            var ly1 = halfPh + (lpy - dy) * ph;
            if (loopX && dx - 10 > lpx) lx1 = halfPw + (mapW - (dx - lpx)) * pw;
            if (loopY && dy - 10 > lpy) ly1 = halfPh + (mapH - (dy - lpy)) * ph;
            if (L.isFlash) {
                bmp.radialgradientFillRect2(lx1, ly1, 0, L.r, L.colorHex, 'black', ldir, L.flashLen, L.flashW);
                continue;
            }
            var r2 = L.r;
            if ((lx1 + r2) * s <= 0 || (lx1 - r2) * s >= bw || (ly1 + r2) * s <= 0 || (ly1 - r2) * s >= bh) continue;
            if (!useBatch) {
                bmp.radialgradientFillRect(lx1, ly1, 0, r2, L.colorHex, 'black', L.isFire, L.brightness, L.dir);
                continue;
            }
            var r = L.cr, g = L.cg, b = L.cb;
            if (L.isFire) {
                var wait = Math.floor(Math.random() * 8 + 1);
                if (wait === 1) {
                    var gradrnd = Math.floor(Math.random() * (fRadShift || 7) + 1);
                    var fcs = fColShift || 10;
                    var colorrnd = Math.floor(Math.random() * fcs - fcs * 0.5);
                    g += colorrnd;
                    if (g < 0) g = 0; else if (g > 255) g = 255;
                    r2 -= gradrnd;
                    if (r2 <= 0) continue;
                }
            }
            var dir = L.dir;
            var qx0, qy0, qx1, qy1;
            if (dir === 0) {
                qx0 = (lx1 - r2) * s; qy0 = (ly1 - r2) * s;
                qx1 = (lx1 + r2) * s; qy1 = (ly1 + r2) * s;
            } else if (dir === 1) {
                qx0 = (lx1 - r2) * s; qy0 = (ly1 - halfPh) * s; qx1 = (lx1 + r2) * s; qy1 = (ly1 - halfPh + r2 * 2) * s;
            } else if (dir === 2) {
                qx0 = (lx1 - r2) * s; qy0 = (ly1 - r2) * s; qx1 = (lx1 + halfPw) * s; qy1 = (ly1 + r2) * s;
            } else if (dir === 3) {
                qx0 = (lx1 - r2) * s; qy0 = (ly1 - r2) * s; qx1 = (lx1 + r2) * s; qy1 = (ly1 + halfPh) * s;
            } else if (dir === 4) {
                qx0 = (lx1 - halfPw) * s; qy0 = (ly1 - r2) * s; qx1 = (lx1 - halfPw + r2 * 2) * s; qy1 = (ly1 + r2) * s;
            } else continue;
            if (qx0 < 0) qx0 = 0;
            if (qy0 < 0) qy0 = 0;
            if (qx1 > bw) qx1 = bw;
            if (qy1 > bh) qy1 = bh;
            if (qx1 <= qx0 || qy1 <= qy0) continue;
            var n = bmp.__hrpgBatchN || 0;
            if ((n + 1) * 12 > lightBuf.length) {
                var bigger = new Float32Array(lightBuf.length * 2);
                bigger.set(lightBuf);
                lightBuf = bigger;
            }
            var o = n * 12;
            lightBuf[o]     = lx1 * s;
            lightBuf[o + 1] = ly1 * s;
            lightBuf[o + 2] = 0;
            lightBuf[o + 3] = r2 * s;
            lightBuf[o + 4] = r / 255;
            lightBuf[o + 5] = g / 255;
            lightBuf[o + 6] = b / 255;
            lightBuf[o + 7] = L.brightness;
            lightBuf[o + 8]  = qx0;
            lightBuf[o + 9]  = qy0;
            lightBuf[o + 10] = qx1;
            lightBuf[o + 11] = qy1;
            bmp.__hrpgBatchN = n + 1;
        }
        return parsed.hasDaynight;
    };

    // Scratch CPU-only Bitmap for PrettySleekGauges: avoids 22 ms full-window
    // GPU readbacks when drawTrap() uses Canvas path fill/stroke on large
    // GPU-backed window contents canvases.
    var psgScratch = null, psgSlots = [], psgUse = 0;
    var checkedTrap = null, stockTrap = false;
    function isStockTrap(fn) {
        if (checkedTrap !== fn) {
            checkedTrap = fn;
            var body = Function.prototype.toString.call(fn).replace(/\s+/g, '');
            var hash = 5381;
            for (var i = 0; i < body.length; ++i) hash = ((hash * 33) ^ body.charCodeAt(i)) | 0;
            stockTrap = body.length === 1809 && (hash >>> 0) === 3506442394;
        }
        return stockTrap;
    }
    window.__hrpgDrawSleekGauge = function(dest, x, y, w, h, fillW, backColor, c1, c2, outColor, left, right) {
        if (!dest || typeof Bitmap !== 'function') return false;
        if (!(w > 0) || !(h > 0)) return true;
        var pad = 4;
        var ix = Math.floor(x), iy = Math.floor(y);
        var sw = Math.ceil(w) + pad * 2, sh = Math.ceil(h) + pad * 2;
        if (sw * sh >= 32768) return false;
        var ox = pad + (x - ix), oy = pad + (y - iy);
        // Gauges often redraw the same integer fill several times between
        // damage ticks. Shapes may change per actor, resource or enemy.
        // Bound the four CPU canvases to 96 KiB of pixels in total.
        var slot = null, scratch;
        if (sw <= 256 && sh <= 24 && typeof fillW === 'number' &&
            typeof left === 'string' && typeof right === 'string' &&
            typeof backColor === 'string' && typeof c1 === 'string' &&
            typeof c2 === 'string' && typeof outColor === 'string' &&
            isStockTrap(Bitmap.prototype.drawTrap)) {
            for (var i = 0; i < psgSlots.length; ++i) {
                var v = psgSlots[i];
                if (v.w === w && v.h === h && v.fill === fillW && v.x === ox && v.y === oy &&
                    v.left === left && v.right === right && v.back === backColor &&
                    v.c1 === c1 && v.c2 === c2 && v.out === outColor) {
                    v.used = ++psgUse;
                    dest.blt(v.bitmap, 0, 0, sw, sh, ix - pad, iy - pad);
                    return true;
                }
                if (!slot || v.used < slot.used) slot = v;
            }
            if (psgSlots.length < 4) {
                slot = { bitmap: new Bitmap(256, 24) };
                psgSlots.push(slot);
            }
            slot.w = 0;
            scratch = slot.bitmap;
        } else {
            if (!psgScratch || psgScratch.width < sw || psgScratch.height < sh) {
                var nw = psgScratch ? Math.max(psgScratch.width, sw) : Math.max(256, sw);
                var nh = psgScratch ? Math.max(psgScratch.height, sh) : Math.max(24, sh);
                if (nw * nh >= 32768) { nw = sw; nh = sh; }
                psgScratch = new Bitmap(nw, nh);
            }
            scratch = psgScratch;
        }
        scratch.clearRect(0, 0, sw, sh);
        scratch.drawTrap(ox, oy, w, h, backColor, true);
        scratch.drawTrap(ox, oy, fillW, h, c1, c2, 'atop');
        scratch.drawTrap(ox, oy, w, h, outColor);
        if (slot) {
            slot.w = w; slot.h = h; slot.fill = fillW; slot.x = ox; slot.y = oy;
            slot.left = left; slot.right = right; slot.back = backColor;
            slot.c1 = c1; slot.c2 = c2; slot.out = outColor; slot.used = ++psgUse;
        }
        dest.blt(scratch, 0, 0, sw, sh, ix - pad, iy - pad);
        return true;
    };

    var rules = [
        {
            // QM+CollisionMap: exact single-pixel lookups instead of one
            // full-bitmap getImageData (see __hrpgExactColor).
            file: /(^|[\/\\])QM\+CollisionMap\.js$/,
            check: function(text) { return text.indexOf('this._pixelData = this._context.getImageData(0, 0, this.width, this.height).data;') >= 0; },
            swaps: [
                [
                    'Bitmap.prototype.getColor = function(x, y) {',
                    'Bitmap.prototype.getColor = function(x, y) { var __hrpgC = __hrpgExactColor(this, x, y); if (__hrpgC !== null) return __hrpgC;'
                ]
            ]
        },
        {
            // TerraxLighting: every tick it lowercases the map note and searches
            // it once per event, and splits and lowercases every event note.
            file: /(^|[\/\\])TerraxLighting\.js$/,
            // Only when every use of note_args is its declaration or a shift().
            check: function(text) {
                var uses = text.match(/note_args\b[^;]?/g) || [];
                return uses.every(function(u) { return u === 'note_args ' || u === 'note_args.'; }) &&
                    (text.match(/note_args\./g) || []).length === (text.match(/note_args\.shift\(\)/g) || []).length;
            },
            swaps: [
                // note_args is only ever shift()ed in this plugin.
                ['var note_args = note.split(" ");', 'var note_args = __hrpgNoteArgs(note);'],
                ['note_args.shift().toLowerCase()', '__hrpgShiftLower(note_args)'],
                ['var mapnote = $dataMap.note.toLowerCase()', 'var mapnote = __hrpgLowerCase($dataMap.note)'],
                ['mapnote.search("daynight")', '__hrpgSearch(mapnote, "daynight")']
            ]
        },
        {
            // TerraxLighting: skip non-lighting events in the two per-frame
            // _updateMask scans and reuse the mask Sprite instead of allocating
            // a new Sprite every frame.
            file: /(^|[\/\\])TerraxLighting\.js$/,
            swaps: [
                [
                    'for (var i = 0; i < $dataMap.events.length; i++) {',
                    'for (var __hi = 0, __hev = __hrpgTerraxEvents($dataMap), i = __hev[0]; __hi < __hev.length; i = __hev[++__hi]) {'
                ],
                [
                    'var sprite = new Sprite(this.viewport);',
                    'var sprite = (this._hrpgPool && this._hrpgPool.pop()) || new Sprite(this.viewport);'
                ],
                [
                    [
                        'this.removeChild(this._sprites.pop());',
                        'this.removeChild(this._sprites.pop())?.destroy({children: true});'
                    ],
                    'var __sp = this._sprites.pop(); this.removeChild(__sp); (this._hrpgPool || (this._hrpgPool = [])).push(__sp);'
                ],
                [
                    'this._maskBitmap.FillRect(0,0,maxX,maxY,color1);',
                    'if (color1 !== "#000000" && color1 !== "black") this._maskBitmap.FillRect(0,0,maxX,maxY,color1);'
                ],
                [
                    'Bitmap.prototype.radialgradientFillRect = function(x1, y1, r1, r2, color1, color2, flicker, brightness, direction) {',
                    'Bitmap.prototype.radialgradientFillRect = function(x1, y1, r1, r2, color1, color2, flicker, brightness, direction) { x1 = +x1; y1 = +y1; r1 = +r1; r2 = +r2; var __s0 = this.__hrpgScale || 1; if ((x1 + r2) * __s0 <= 0 || (x1 - r2) * __s0 >= this.width || (y1 + r2) * __s0 <= 0 || (y1 - r2) * __s0 >= this.height) return;'
                ]
            ]
        },
        {
            // TerraxLighting: emit static event lights from a pre-parsed table
            // instead of splitting event notes every frame.
            file: /(^|[\/\\])TerraxLighting\.js$/,
            swaps: [
                [
                    'var daynightset = false;\r\n\t\t\tfor (var __hi = 0, __hev = __hrpgTerraxEvents($dataMap), i = __hev[0]; __hi < __hev.length; i = __hev[++__hi]) {',
                    'var daynightset = false;\r\n\t\t\tif (true) {\r\n\t\t\t\tvar __dnEv = __hrpgTerraxEmitLights(this._maskBitmap, $dataMap, dx, dy, pw, ph, killswitch, lightarray_id, lightarray_state, move_event_id, move_event_x, move_event_y, move_event_dir, flickerradiusshift, flickercolorshift);\r\n\t\t\t\tif (__dnEv || __hrpgSearch(__hrpgLowerCase($dataMap.note), "daynight") >= 0) { daynightset = true; $gameVariables.setDayNightColorArray(daynightcolors); }\r\n\t\t\t} else for (var __hi = 0, __hev = __hrpgTerraxEvents($dataMap), i = __hev[0]; __hi < __hev.length; i = __hev[++__hi]) {'
                ]
            ]
        },
        {
            // TerraxLighting: LF variant of pre-parsed event lights.
            file: /(^|[\/\\])TerraxLighting\.js$/,
            swaps: [
                [
                    'var daynightset = false;\n\t\t\tfor (var __hi = 0, __hev = __hrpgTerraxEvents($dataMap), i = __hev[0]; __hi < __hev.length; i = __hev[++__hi]) {',
                    'var daynightset = false;\n\t\t\tif (true) {\n\t\t\t\tvar __dnEv = __hrpgTerraxEmitLights(this._maskBitmap, $dataMap, dx, dy, pw, ph, killswitch, lightarray_id, lightarray_state, move_event_id, move_event_x, move_event_y, move_event_dir, flickerradiusshift, flickercolorshift);\n\t\t\t\tif (__dnEv || __hrpgSearch(__hrpgLowerCase($dataMap.note), "daynight") >= 0) { daynightset = true; $gameVariables.setDayNightColorArray(daynightcolors); }\n\t\t\t} else for (var __hi = 0, __hev = __hrpgTerraxEvents($dataMap), i = __hev[0]; __hi < __hev.length; i = __hev[++__hi]) {'
                ]
            ]
        },
        {
            // TerraxLighting: cache per-frame hex color regexes, skip redundant
            // self-switch writes, render the soft lightmask at ~0.7x resolution
            // (staying >=262144 px on the GPU path, upscaled smoothly) and clamp
            // radial gradient quads to the canvas viewport.
            // Single-line targets so both LF and CRLF files match.
            file: /(^|[\/\\])TerraxLighting\.js$/,
            swaps: [
                [
                    '/(^#[0-9A-F]{6}$)|(^#[0-9A-F]{3}$)/i.test(colorvalue)',
                    '__hrpgIsHexColor(colorvalue)'
                ],
                [
                    'function hexToRgb(hex) {',
                    'function hexToRgb(hex) { return __hrpgHexToRgb(hex); } function __hrpgUnusedHexToRgb(hex) {'
                ],
                [
                    '$gameSelfSwitches.setValue(key, true);',
                    'if (!$gameSelfSwitches.value(key)) $gameSelfSwitches.setValue(key, true);'
                ],
                [
                    '$gameSelfSwitches.setValue(key, false);',
                    'if ($gameSelfSwitches.value(key)) $gameSelfSwitches.setValue(key, false);'
                ],
                [
                    'this._maskBitmap = new Bitmap(maxX,maxY);',
                    'var __ls = (maxX * maxY > 300000) ? Math.max(0.5, Math.sqrt(268000 / (maxX * maxY))) : 1; this._maskBitmap = new Bitmap(Math.ceil(maxX * __ls), Math.ceil(maxY * __ls)); this._maskBitmap.__hrpgScale = __ls; this._maskBitmap.smooth = true;'
                ],
                [
                    'sprite.bitmap = selectedbitmap;',
                    'sprite.bitmap = selectedbitmap; if (selectedbitmap && selectedbitmap.__hrpgScale && selectedbitmap.__hrpgScale !== 1) { var __inv = 1 / selectedbitmap.__hrpgScale; sprite.scale.x = __inv; sprite.scale.y = __inv; } else { sprite.scale.x = 1; sprite.scale.y = 1; }'
                ],
                [
                    'grad = context.createRadialGradient(x1, y1, r1, x1, y1, r2);',
                    '{ var __gs = this.__hrpgScale || 1; grad = context.createRadialGradient(x1 * __gs, y1 * __gs, r1 * __gs, x1 * __gs, y1 * __gs, r2 * __gs); }'
                ],
                [
                    'context.fillRect(x1-r2, y1-r2, r2*2, r2*2);',
                    '{ var __rs = this.__hrpgScale || 1, __nx = +x1, __ny = +y1, __nr = +r2, __x0 = (__nx - __nr) * __rs, __y0 = (__ny - __nr) * __rs, __x1 = (__nx + __nr) * __rs, __y1 = (__ny + __nr) * __rs; if (__x0 < 0) __x0 = 0; if (__y0 < 0) __y0 = 0; if (__x1 > this.width) __x1 = this.width; if (__y1 > this.height) __y1 = this.height; if (__x1 > __x0 && __y1 > __y0) context.fillRect(__x0, __y0, __x1 - __x0, __y1 - __y0); }'
                ],
                [
                    'context.fillRect(x1-r2, y1-ph, r2*2, r2*2);',
                    '{ var __rs = this.__hrpgScale || 1; context.fillRect((x1-r2)*__rs, (y1-ph)*__rs, r2*2*__rs, r2*2*__rs); }'
                ],
                [
                    'context.fillRect(x1-r2, y1-r2, r2*1+pw, r2*2);',
                    '{ var __rs = this.__hrpgScale || 1; context.fillRect((x1-r2)*__rs, (y1-r2)*__rs, (r2+pw)*__rs, r2*2*__rs); }'
                ],
                [
                    'context.fillRect(x1-r2, y1-r2, r2*2, r2*1+ph);',
                    '{ var __rs = this.__hrpgScale || 1; context.fillRect((x1-r2)*__rs, (y1-r2)*__rs, r2*2*__rs, (r2+ph)*__rs); }'
                ],
                [
                    'context.fillRect(x1-pw, y1-r2, r2*2, r2*2);',
                    '{ var __rs = this.__hrpgScale || 1; context.fillRect((x1-pw)*__rs, (y1-r2)*__rs, r2*2*__rs, r2*2*__rs); }'
                ],
                [
                    'Bitmap.prototype.FillRect = function(x1, y1, x2, y2, color1) {',
                    'Bitmap.prototype.FillRect = function(x1, y1, x2, y2, color1) { if (this.__hrpgBatch && __hrpgLightBatchTint(this, x1, y1, color1)) return; if (this.__hrpgScale && this.__hrpgScale !== 1) { var __fs = this.__hrpgScale; x1 *= __fs; y1 *= __fs; x2 *= __fs; y2 *= __fs; }'
                ]
            ]
        },
        {
            // TerraxLighting: keep the Lightmask sprite attached instead of
            // removing/re-adding every frame, and batch all radial lights into
            // one native GPU pass (__hrpgDrawRadialLights).
            file: /(^|[\/\\])TerraxLighting\.js$/,
            swaps: [
                [
                    'for (var i = 0; i < this._sprites.length; i++) {',
                    'if (!scriptactive || this.__hrpgLightMap !== $dataMap || this._sprites.length !== 1) for (var i = 0; i < this._sprites.length; i++) {'
                ],
                [
                    'var searchdaynight = $dataMap.note.toLowerCase();',
                    'var searchdaynight = __hrpgLowerCase($dataMap.note);'
                ],
                [
                    "if (searchdaynight.search('daynight') >= 0) {",
                    "if (__hrpgSearch(searchdaynight, 'daynight') >= 0) {"
                ],
                [
                    'key = [$gameMap.mapId(),$dataMap.events[i].id,killswitch];',
                    "key = $gameMap.mapId() + ',' + $dataMap.events[i].id + ',' + killswitch;"
                ],
                [
                    "key = [mapid,eventid,'D'];",
                    "key = mapid + ',' + eventid + ',D';"
                ],
                [
                    'Lightmask.prototype._addSprite = function(x1,y1,selectedbitmap) {',
                    'Lightmask.prototype._addSprite = function(x1,y1,selectedbitmap) { if (this._sprites.length === 1 && this._sprites[0].bitmap === selectedbitmap && this._sprites[0].x === x1 && this._sprites[0].y === y1) { this.__hrpgLightMap = $dataMap; return; } this.__hrpgLightMap = $dataMap;'
                ],
                [
                    "this._maskBitmap.fillRect(0, 0, maxX, maxY, 'black');",
                    "if (this._maskBitmap._context && this._maskBitmap._context.__hrpgDrawRadialLights) { __hrpgLightBatchBegin(this._maskBitmap); } else { this._maskBitmap.fillRect(0, 0, maxX, maxY, 'black'); }"
                ],
                [
                    'if (!brightness) { brightness = 0.0; }',
                    'if (this.__hrpgBatch && __hrpgLightBatchPush(this, x1, y1, r1, r2, color1, color2, flicker, brightness, direction, flickerradiusshift, flickercolorshift)) return; if (!brightness) { brightness = 0.0; }'
                ],
                [
                    'Bitmap.prototype.radialgradientFillRect2 = function(x1, y1, r1, r2, color1, color2, direction, flashlength, flashwidth) {',
                    'Bitmap.prototype.radialgradientFillRect2 = function(x1, y1, r1, r2, color1, color2, direction, flashlength, flashwidth) { if (this.__hrpgBatch) __hrpgLightBatchFlush(this);'
                ],
                [
                    'Bitmap.prototype.FillCircle = function(centerX, centerY, xradius, yradius, color1) {',
                    'Bitmap.prototype.FillCircle = function(centerX, centerY, xradius, yradius, color1) { if (this.__hrpgBatch) __hrpgLightBatchFlush(this);'
                ],
                [
                    "ctx.globalCompositeOperation =  'source-over';",
                    "if (this._maskBitmap.__hrpgBatch) __hrpgLightBatchFlush(this._maskBitmap); ctx.globalCompositeOperation = 'source-over';"
                ]
            ]
        },
        {
            // TerraxLighting v1.5.x: same optimizations adapted for v1.5's +20 X
            // margin, #000000 clear, and cached event_note arrays. Batches all
            // radial lights + ambient tint into one native GPU pass, reuses the
            // mask Sprite in place, scales the soft mask to ~0.7x, and caches
            // hex/note lookups.
            file: /(^|[\/\\])TerraxLighting\.js$/,
            swaps: [
                [
                    'this._maskBitmap = new Bitmap(maxX+20,maxY);',
                    'var __ls = ((maxX + 20) * maxY > 300000) ? Math.max(0.5, Math.sqrt(268000 / ((maxX + 20) * maxY))) : 1; this._maskBitmap = new Bitmap(Math.ceil((maxX + 20) * __ls), Math.ceil(maxY * __ls)); this._maskBitmap.__hrpgScale = __ls; this._maskBitmap.smooth = true;'
                ],
                [
                    '/(^#[0-9A-F]{6}$)|(^#[0-9A-F]{3}$)/i.test(colorvalue)',
                    '__hrpgIsHexColor(colorvalue)'
                ],
                [
                    '/(^#[0-9A-F]{6}$)|(^#[0-9A-F]{3}$)/i.test(color1)',
                    '__hrpgIsHexColor(color1)'
                ],
                [
                    '/(^#[0-9A-F]{6}$)|(^#[0-9A-F]{3}$)/i.test(color2)',
                    '__hrpgIsHexColor(color2)'
                ],
                [
                    'function hexToRgb(hex) {',
                    'function hexToRgb(hex) { return __hrpgHexToRgb(hex); } function __hrpgUnusedHexToRgb(hex) {'
                ],
                [
                    'searchdaynight = $dataMap.note.toLowerCase();',
                    'searchdaynight = __hrpgLowerCase($dataMap.note);'
                ],
                [
                    'var mapnote = $dataMap.note.toLowerCase();',
                    'var mapnote = __hrpgLowerCase($dataMap.note);'
                ],
                [
                    "if (searchdaynight.search('daynight') >= 0) {",
                    "if (__hrpgSearch(searchdaynight, 'daynight') >= 0) {"
                ],
                [
                    'event_eventcount = $gameMap.events().length;',
                    'var __tlEvs = $gameMap.events(); event_eventcount = __tlEvs.length;'
                ],
                [
                    'for (var i = 0; i < this._sprites.length; i++) {\t  // remove all old sprites',
                    'this.__hrpgKeep = (this._sprites.length === 1 && this._sprites[0].bitmap === this._maskBitmap); if (!this.__hrpgKeep) for (var i = 0; i < this._sprites.length; i++) {'
                ],
                [
                    'Lightmask.prototype._addSprite = function(x1,y1,selectedbitmap) {',
                    'Lightmask.prototype._addSprite = function(x1,y1,selectedbitmap) { if (this.__hrpgKeep && this._sprites.length === 1 && this._sprites[0].bitmap === selectedbitmap && this._sprites[0].x === x1 && this._sprites[0].y === y1) { this.__hrpgKeep = false; return; } if (this.__hrpgKeep) { this.__hrpgKeep = false; while (this._sprites.length) this._removeSprite(); }'
                ],
                [
                    'var sprite = new Sprite(this.viewport);',
                    'var sprite = (this._hrpgPool && this._hrpgPool.pop()) || new Sprite(this.viewport);'
                ],
                [
                    'sprite.bitmap = selectedbitmap;',
                    'sprite.bitmap = selectedbitmap; if (selectedbitmap && selectedbitmap.__hrpgScale && selectedbitmap.__hrpgScale !== 1) { var __inv = 1 / selectedbitmap.__hrpgScale; sprite.scale.x = __inv; sprite.scale.y = __inv; } else { sprite.scale.x = 1; sprite.scale.y = 1; }'
                ],
                [
                    [
                        'this.removeChild(this._sprites.pop());',
                        'this.removeChild(this._sprites.pop())?.destroy({children: true});'
                    ],
                    'var __sp = this._sprites.pop(); this.removeChild(__sp); (this._hrpgPool || (this._hrpgPool = [])).push(__sp);'
                ],
                [
                    'StopTiming();',
                    'if (this.__hrpgKeep) { this.__hrpgKeep = false; while (this._sprites.length) this._removeSprite(); } StopTiming();'
                ],
                [
                    "this._maskBitmap.fillRect(0, 0, maxX + 20, maxY, '#000000');",
                    "if (this._maskBitmap._context && this._maskBitmap._context.__hrpgDrawRadialLights) { __hrpgLightBatchBegin(this._maskBitmap); } else { this._maskBitmap.fillRect(0, 0, this._maskBitmap.width, this._maskBitmap.height, '#000000'); }"
                ],
                [
                    'ctx.globalCompositeOperation = "multiply";',
                    'if (tile_blocks.length > 0) { if (this._maskBitmap.__hrpgBatch) __hrpgLightBatchFlush(this._maskBitmap); ctx.globalCompositeOperation = "multiply"; }'
                ],
                [
                    "ctx.globalCompositeOperation = 'source-over';",
                    "if (this._maskBitmap.__hrpgBatch) __hrpgLightBatchFlush(this._maskBitmap); ctx.globalCompositeOperation = 'source-over';"
                ],
                [
                    'Bitmap.prototype.FillRect = function(x1, y1, x2, y2, color1) {',
                    'Bitmap.prototype.FillRect = function(x1, y1, x2, y2, color1) { if (this.__hrpgBatch && __hrpgLightBatchTint(this, x1 + 20, y1, color1)) return; if (this.__hrpgScale && this.__hrpgScale !== 1) { var __fs = this.__hrpgScale; x1 = (x1 + 20) * __fs - 20; y1 *= __fs; x2 *= __fs; y2 *= __fs; }'
                ],
                [
                    'Bitmap.prototype.FillCircle = function(centerX, centerY, xradius, yradius, color1) {',
                    'Bitmap.prototype.FillCircle = function(centerX, centerY, xradius, yradius, color1) { if (this.__hrpgBatch) __hrpgLightBatchFlush(this);'
                ],
                [
                    'Bitmap.prototype.radialgradientFillRect2 = function(x1, y1, r1, r2, color1, color2, direction, flashlength, flashwidth) {',
                    'Bitmap.prototype.radialgradientFillRect2 = function(x1, y1, r1, r2, color1, color2, direction, flashlength, flashwidth) { if (this.__hrpgBatch) __hrpgLightBatchFlush(this);'
                ],
                [
                    'if (clip == false) {',
                    'if (clip == false) { if (this.__hrpgBatch && __hrpgLightBatchPush(this, nx1, ny1, Number(r1), nr2, color1, color2, flicker, brightness, direction, flicker ? $gameVariables.GetFireRadius() : 0, flicker ? $gameVariables.GetFireColorshift() : 0)) return;'
                ],
                [
                    'grad = context.createRadialGradient(x1, y1, r1, x1, y1, r2);',
                    '{ var __gs = this.__hrpgScale || 1; grad = context.createRadialGradient(x1 * __gs, y1 * __gs, r1 * __gs, x1 * __gs, y1 * __gs, r2 * __gs); }'
                ],
                [
                    'context.fillRect(x1 - r2, y1 - r2, r2 * 2, r2 * 2);',
                    '{ var __rs = this.__hrpgScale || 1, __nx = +x1, __ny = +y1, __nr = +r2, __x0 = (__nx - __nr) * __rs, __y0 = (__ny - __nr) * __rs, __x1 = (__nx + __nr) * __rs, __y1 = (__ny + __nr) * __rs; if (__x0 < 0) __x0 = 0; if (__y0 < 0) __y0 = 0; if (__x1 > this.width) __x1 = this.width; if (__y1 > this.height) __y1 = this.height; if (__x1 > __x0 && __y1 > __y0) context.fillRect(__x0, __y0, __x1 - __x0, __y1 - __y0); }'
                ],
                [
                    'context.fillRect(x1 - r2, y1 - ph, r2 * 2, r2 * 2);',
                    '{ var __rs = this.__hrpgScale || 1; context.fillRect((x1 - r2) * __rs, (y1 - ph) * __rs, r2 * 2 * __rs, r2 * 2 * __rs); }'
                ],
                [
                    'context.fillRect(x1 - r2, y1 - r2, r2 * 1 + pw, r2 * 2);',
                    '{ var __rs = this.__hrpgScale || 1; context.fillRect((x1 - r2) * __rs, (y1 - r2) * __rs, (r2 + pw) * __rs, r2 * 2 * __rs); }'
                ],
                [
                    'context.fillRect(x1 - r2, y1 - r2, r2 * 2, r2 * 1 + ph);',
                    '{ var __rs = this.__hrpgScale || 1; context.fillRect((x1 - r2) * __rs, (y1 - r2) * __rs, r2 * 2 * __rs, (r2 + ph) * __rs); }'
                ],
                [
                    'context.fillRect(x1 - pw, y1 - r2, r2 * 2, r2 * 2);',
                    '{ var __rs = this.__hrpgScale || 1; context.fillRect((x1 - pw) * __rs, (y1 - r2) * __rs, r2 * 2 * __rs, r2 * 2 * __rs); }'
                ]
            ]
        },
        {
            // YEP_BuffsStatesCore: Sprite_StateIcon.updateTurnAndCounter clears
            // and redraws the turn/counter bitmap for every battler every frame,
            // even when no states/buffs are active or nothing changed. Cache the
            // rendered state/turn/counter key so unchanged frames do zero work.
            file: /(^|[\/\\])YEP_BuffsStatesCore\.js$/,
            swaps: [
                [
                    'Sprite_StateIcon.prototype.updateTurnAndCounter = function() {\r\n    this._turnCounterSprite.bitmap.clear();\r\n    if (!this._battler) return;\r\n    var group = this._battler.statesAndBuffs();\r\n    if (group.length <= 0) return;',
                    'Sprite_StateIcon.prototype.updateTurnAndCounter = function() {\r\n    if (!this._battler) { if (this._hrpgTcKey !== "") { this._turnCounterSprite.bitmap.clear(); this._hrpgTcKey = ""; } return; }\r\n    var group = this._battler.statesAndBuffs();\r\n    if (group.length <= 0) { if (this._hrpgTcKey !== "") { this._turnCounterSprite.bitmap.clear(); this._hrpgTcKey = ""; } return; }\r\n    var __st = group[this._animationIndex];\r\n    var __k = typeof __st === "number" ? ("b:" + __st + ":" + this._battler.buffTurns(__st) + ":" + this._battler.buff(__st)) : (__st ? ("s:" + __st.id + ":" + this._battler.stateTurns(__st.id) + ":" + this._battler.getStateCounter(__st.id)) : "");\r\n    if (this._hrpgTcKey === __k) return;\r\n    this._hrpgTcKey = __k;\r\n    this._turnCounterSprite.bitmap.clear();'
                ]
            ]
        },
        {
            // LF variant of the same YEP_BuffsStatesCore rule.
            file: /(^|[\/\\])YEP_BuffsStatesCore\.js$/,
            swaps: [
                [
                    'Sprite_StateIcon.prototype.updateTurnAndCounter = function() {\n    this._turnCounterSprite.bitmap.clear();\n    if (!this._battler) return;\n    var group = this._battler.statesAndBuffs();\n    if (group.length <= 0) return;',
                    'Sprite_StateIcon.prototype.updateTurnAndCounter = function() {\n    if (!this._battler) { if (this._hrpgTcKey !== "") { this._turnCounterSprite.bitmap.clear(); this._hrpgTcKey = ""; } return; }\n    var group = this._battler.statesAndBuffs();\n    if (group.length <= 0) { if (this._hrpgTcKey !== "") { this._turnCounterSprite.bitmap.clear(); this._hrpgTcKey = ""; } return; }\n    var __st = group[this._animationIndex];\n    var __k = typeof __st === "number" ? ("b:" + __st + ":" + this._battler.buffTurns(__st) + ":" + this._battler.buff(__st)) : (__st ? ("s:" + __st.id + ":" + this._battler.stateTurns(__st.id) + ":" + this._battler.getStateCounter(__st.id)) : "");\n    if (this._hrpgTcKey === __k) return;\n    this._hrpgTcKey = __k;\n    this._turnCounterSprite.bitmap.clear();'
                ]
            ]
        },
        {
            // YEP_BattleEngineCore: Window_EnemyVisualSelect.updateBattlerName
            // is missing braces around its `if`, setting _requestRefresh = true
            // every frame for every enemy and triggering full bitmap clear +
            // text redraw + GPU upload every frame. Also cache textWidth in
            // updateWindowSize and clear _requestRefresh at top of refresh().
            file: /(^|[\/\\])YEP_BattleEngineCore\.js$/,
            swaps: [
                [
                    'Window_EnemyVisualSelect.prototype.updateBattlerName = function() {\n    if (this._battlerName !== this._battler.name())\n    this._battlerName = this._battler.name();\n    this._requestRefresh = true;\n};',
                    'Window_EnemyVisualSelect.prototype.updateBattlerName = function() {\n    var __n = this._battler.name(), __h = this._battler.isHidden();\n    if (this._battlerName !== __n || this._hrpgHidden !== __h) {\n        this._battlerName = __n;\n        this._hrpgHidden = __h;\n        this._requestRefresh = true;\n    }\n};'
                ],
                [
                    'Window_EnemyVisualSelect.prototype.updateWindowSize = function() {\n    var spriteWidth = this._battler.spriteWidth();\n    this.contents.fontSize = Yanfly.Param.BECEnemyFontSize;',
                    'Window_EnemyVisualSelect.prototype.updateWindowSize = function() {\n    var spriteWidth = this._battler.spriteWidth();\n    var __sh = this._battler.spriteHeight(), __nm = this._battler.name();\n    if (this._hrpgSzW === spriteWidth && this._hrpgSzH === __sh && this._hrpgSzN === __nm && this.width > 0 && this.height > 0) return;\n    this._hrpgSzW = spriteWidth; this._hrpgSzH = __sh; this._hrpgSzN = __nm;\n    this.contents.fontSize = Yanfly.Param.BECEnemyFontSize;'
                ],
                [
                    'Window_EnemyVisualSelect.prototype.refresh = function() {\n    this.contents.clear();\n    if (!this._battler) return;\n    if (!this._showEnemyName) return;\n    if (this._battler.isHidden()) return;\n    this._requestRefresh = false;',
                    'Window_EnemyVisualSelect.prototype.refresh = function() {\n    this._requestRefresh = false;\n    this.contents.clear();\n    if (!this._battler) return;\n    if (!this._showEnemyName) return;\n    if (this._battler.isHidden()) return;'
                ]
            ]
        },
        {
            // CRLF variant of YEP_BattleEngineCore Window_EnemyVisualSelect rule.
            file: /(^|[\/\\])YEP_BattleEngineCore\.js$/,
            swaps: [
                [
                    'Window_EnemyVisualSelect.prototype.updateBattlerName = function() {\r\n    if (this._battlerName !== this._battler.name())\r\n    this._battlerName = this._battler.name();\r\n    this._requestRefresh = true;\r\n};',
                    'Window_EnemyVisualSelect.prototype.updateBattlerName = function() {\r\n    var __n = this._battler.name(), __h = this._battler.isHidden();\r\n    if (this._battlerName !== __n || this._hrpgHidden !== __h) {\r\n        this._battlerName = __n;\r\n        this._hrpgHidden = __h;\r\n        this._requestRefresh = true;\r\n    }\r\n};'
                ],
                [
                    'Window_EnemyVisualSelect.prototype.updateWindowSize = function() {\r\n    var spriteWidth = this._battler.spriteWidth();\r\n    this.contents.fontSize = Yanfly.Param.BECEnemyFontSize;',
                    'Window_EnemyVisualSelect.prototype.updateWindowSize = function() {\r\n    var spriteWidth = this._battler.spriteWidth();\r\n    var __sh = this._battler.spriteHeight(), __nm = this._battler.name();\r\n    if (this._hrpgSzW === spriteWidth && this._hrpgSzH === __sh && this._hrpgSzN === __nm && this.width > 0 && this.height > 0) return;\r\n    this._hrpgSzW = spriteWidth; this._hrpgSzH = __sh; this._hrpgSzN = __nm;\r\n    this.contents.fontSize = Yanfly.Param.BECEnemyFontSize;'
                ],
                [
                    'Window_EnemyVisualSelect.prototype.refresh = function() {\r\n    this.contents.clear();\r\n    if (!this._battler) return;\r\n    if (!this._showEnemyName) return;\r\n    if (this._battler.isHidden()) return;\r\n    this._requestRefresh = false;',
                    'Window_EnemyVisualSelect.prototype.refresh = function() {\r\n    this._requestRefresh = false;\r\n    this.contents.clear();\r\n    if (!this._battler) return;\r\n    if (!this._showEnemyName) return;\r\n    if (this._battler.isHidden()) return;'
                ]
            ]
        },
        {
            // FilterController: zero-wait parallel map events frequently call
            // createFilter() every frame, tearing down and recreating PIXI WebGL
            // Filter shader instances 60 times/sec even when CanvasRenderer does
            // not run WebGL filters. Reuse unchanged filter controllers in
            // createFilter and skip WebGL filter instantiation on CanvasRenderer.
            file: /(^|[\/\\])FilterController\.js$/,
            swaps: [
                [
                    'Game_Map.prototype.createFilter = function(id, filter, targetObj, char) {',
                    'Game_Map.prototype.createFilter = function(id, filter, targetObj, char) { targetObj = targetObj || 0; var __hrpgLf = this._filterConArr.get(id); if (__hrpgLf && !__hrpgLf._erase && __hrpgLf._filterType === (filter || "").toLowerCase() && __hrpgLf._targetObj === targetObj && __hrpgLf._character === char) return;'
                ],
                [
                    'Scene_Map.prototype.updateTKMfilters = function() {',
                    'Scene_Map.prototype.updateTKMfilters = function() { if (typeof Graphics !== "undefined" && typeof Graphics.isWebGL === "function" && !Graphics.isWebGL()) { if ($gameMap._filterConArr && $gameMap._filterConArr.size) { $gameMap._filterConArr.forEach(function(FC, key, map) { if (FC._erase) map.delete(key); }); } return; }'
                ],
                [
                    'Scene_Battle.prototype.updateTKMfilters = function() {',
                    'Scene_Battle.prototype.updateTKMfilters = function() { if (typeof Graphics !== "undefined" && typeof Graphics.isWebGL === "function" && !Graphics.isWebGL()) { if ($gameMap._filterConArr && $gameMap._filterConArr.size) { $gameMap._filterConArr.forEach(function(FC, key, map) { if (FC._erase) map.delete(key); }); } return; }'
                ]
            ]
        },
        {
            // PrettySleekGauges: draw gauge trapezoids into a tiny CPU-only
            // scratch Bitmap and blt onto the window contents canvas to avoid
            // triggering full-window GPU->CPU readbacks on every gauge draw.
            file: /(^|[\/\\])PrettySleekGauges\.js$/,
            swaps: [
                [
                    'this.contents.drawTrap(x, gy, width - 2, height, this.gaugeBackColor(), true);',
                    'if (!__hrpgDrawSleekGauge(this.contents, x, gy, width - 2, height, fill_w, this.gaugeBackColor(), c1, c2, gaugeOutColor, typeof barTypeLeft === "string" ? barTypeLeft : null, typeof barTypeRight === "string" ? barTypeRight : null)) { this.contents.drawTrap(x, gy, width - 2, height, this.gaugeBackColor(), true);'
                ],
                [
                    'this.contents.drawTrap(x, gy, width - 2, height, gaugeOutColor);',
                    'this.contents.drawTrap(x, gy, width - 2, height, gaugeOutColor); }'
                ],
                [
                    'this._window.contents.drawTrap(this._x, gy, this._width - 2, this._height, this._window.gaugeBackColor(), true);',
                    'if (!__hrpgDrawSleekGauge(this._window.contents, this._x, gy, this._width - 2, this._height, fill_w, this._window.gaugeBackColor(), this._color[0], this._color[1], gaugeOutColor, typeof barTypeLeft === "string" ? barTypeLeft : null, typeof barTypeRight === "string" ? barTypeRight : null)) { this._window.contents.drawTrap(this._x, gy, this._width - 2, this._height, this._window.gaugeBackColor(), true);'
                ],
                [
                    'this._window.contents.drawTrap(this._x, gy, this._width - 2, this._height, gaugeOutColor);',
                    'this._window.contents.drawTrap(this._x, gy, this._width - 2, this._height, gaugeOutColor); }'
                ]
            ]
        },
        {
            // Galv_ImageCache: defer non-system/title preloads out of Scene_Boot
            // into a low-rate post-boot trickle without permanent system pinning.
            file: /(^|[\/\\])Galv_ImageCache\.js$/,
            swaps: [
                [
                    'Galv.CACHE.load(folder,list[j]);',
                    'window.__hrpgDeferGalvCache(folder,list[j]);'
                ]
            ]
        },
        {
            // Yanfly plugins: obj.note.split(/[\r\n]+/) returns [""] (length 1)
            // for empty notes, forcing 20-50 regex tests per object across
            // thousands of empty DB entries at boot. All Yanfly tags use <...>.
            file: /(^|[\/\\])YEP_[^\/\\]+\.js$/,
            swaps: [
                [
                    'var notedata = obj.note.split(/[\\r\\n]+/);',
                    'var notedata = (obj.note && obj.note.indexOf("<") >= 0) ? obj.note.split(/[\\r\\n]+/) : [];'
                ]
            ]
        },
        {
            // Olivia_OctoBattle: skip split/regex scan on empty enemy notes.
            file: /(^|[\/\\])Olivia_OctoBattle\.js$/,
            swaps: [
                [
                    'var notedata = this.enemy().note.split(/[\\r\\n]+/);',
                    'var __hrpgEn = this.enemy().note; var notedata = (__hrpgEn && __hrpgEn.indexOf("<") >= 0) ? __hrpgEn.split(/[\\r\\n]+/) : [];'
                ]
            ]
        },
        {
            // Olivia_HorrorEffects: skip synchronizeHorrorFiltersWithSource and
            // updateHorrorEffects on every sprite that has no active horror filter.
            file: /(^|[\/\\])Olivia_HorrorEffects\.js$/,
            swaps: [
                [
                    '    this.synchronizeHorrorFiltersWithSource();',
                    '    if (this._horrorFiltersSource) this.synchronizeHorrorFiltersWithSource();'
                ],
                [
                    '    this.updateHorrorEffects();',
                    '    var __hf = this._horrorFilters; if (__hf && (__hf.noiseFilter || __hf.glitchFilter || __hf.tvFilter)) this.updateHorrorEffects();'
                ]
            ]
        },
        {
            // VE_BasicModule: cache VictorEngine.getPageNotes by event.list() reference,
            // in a WeakMap: a field on the event went into every save with the list.
            file: /(^|[\/\\])VE_BasicModule\.js$/,
            swaps: [
                [
                    'VictorEngine.getPageNotes = function(event) {\r\n        var result = (event instanceof Game_CommonEvent) || event.page();\r\n        if (!result || !event.list()) {\r\n            return "";\r\n        }\r\n        return event.list().reduce(function(r, cmd) {',
                    'VictorEngine.getPageNotes = function(event) {\r\n        var result = (event instanceof Game_CommonEvent) || event.page();\r\n        var __l = result ? event.list() : null;\r\n        if (!__l) return "";\r\n        var __pm = VictorEngine.__hrpgPnMemo || (VictorEngine.__hrpgPnMemo = new WeakMap()); var __pv = __pm.get(__l); if (__pv !== undefined) return __pv;\r\n        var __out = __l.reduce(function(r, cmd) {'
                ],
                [
                    '            return r + comment;\r\n        }, "");\r\n    };',
                    '            return r + comment;\r\n        }, "");\r\n        __pm.set(__l, __out); return __out;\r\n    };'
                ]
            ]
        },
        {
            // YEP_EventChasePlayer: skip chase/flee distance checks when event has no chase/flee range.
            file: /(^|[\/\\])YEP_EventChasePlayer\.js$/,
            swaps: [
                [
                    'Game_Event.prototype.updateSelfMovement = function() {\r\n    if (Imported.YEP_StopAllMove && $gameSystem.isEventMoveStopped()) return;\r\n    this.updateChaseDistance();\r\n    this.updateFleeDistance();\r\n    this.updateChaseMovement();\r\n};',
                    'Game_Event.prototype.updateSelfMovement = function() {\r\n    if (Imported.YEP_StopAllMove && $gameSystem.isEventMoveStopped()) return;\r\n    if (!(this._chaseRange > 0) && !(this._fleeRange > 0) && !this._chasePlayer && !this._fleePlayer && !this._returnPhase && !(this._staggerCount > 0)) {\r\n        Yanfly.ECP.Game_Event_updateSelfMovement.call(this); return;\r\n    }\r\n    this.updateChaseDistance();\r\n    this.updateFleeDistance();\r\n    this.updateChaseMovement();\r\n};'
                ]
            ]
        },
        {
            // LF variant of YEP_EventChasePlayer updateSelfMovement.
            file: /(^|[\/\\])YEP_EventChasePlayer\.js$/,
            swaps: [
                [
                    'Game_Event.prototype.updateSelfMovement = function() {\n    if (Imported.YEP_StopAllMove && $gameSystem.isEventMoveStopped()) return;\n    this.updateChaseDistance();\n    this.updateFleeDistance();\n    this.updateChaseMovement();\n};',
                    'Game_Event.prototype.updateSelfMovement = function() {\n    if (Imported.YEP_StopAllMove && $gameSystem.isEventMoveStopped()) return;\n    if (!(this._chaseRange > 0) && !(this._fleeRange > 0) && !this._chasePlayer && !this._fleePlayer && !this._returnPhase && !(this._staggerCount > 0)) {\n        Yanfly.ECP.Game_Event_updateSelfMovement.call(this); return;\n    }\n    this.updateChaseDistance();\n    this.updateFleeDistance();\n    this.updateChaseMovement();\n};'
                ]
            ]
        },
        {
            // KNS_CsvReader: index multi-MB sheet.csv by $map<N> byte offsets
            // and parse only the active map on demand (avoids ~50 MB V8 heap
            // spike in Scene_Boot on games with huge translation CSVs).
            file: /(^|[\/\\])KNS_CsvReader\.js$/,
            swaps: [
                [
                    'this._knsData = new CSV(LoadFileUTF8Escaped(url)).Data;\r\n\t\t\t\tdata[1]();',
                    'if (data[0] === "sheet" && typeof window.__hrpgLazyKnsSheet === "function" && window.__hrpgLazyKnsSheet(url)) { return; }\r\n\t\t\t\tthis._knsData = new CSV(LoadFileUTF8Escaped(url)).Data;\r\n\t\t\t\tdata[1]();'
                ]
            ]
        },
        {
            // LF variant of KNS_CsvReader loadDatabase.
            file: /(^|[\/\\])KNS_CsvReader\.js$/,
            swaps: [
                [
                    'this._knsData = new CSV(LoadFileUTF8Escaped(url)).Data;\n\t\t\t\tdata[1]();',
                    'if (data[0] === "sheet" && typeof window.__hrpgLazyKnsSheet === "function" && window.__hrpgLazyKnsSheet(url)) { return; }\n\t\t\t\tthis._knsData = new CSV(LoadFileUTF8Escaped(url)).Data;\n\t\t\t\tdata[1]();'
                ]
            ]
        },
        {
            // YEP_EventCopier / EventMorpher / EventSpawner: PreloadedMaps[mapId]
            // is set to null while the async read is in flight, so truthiness
            // re-reads/decrypts/parses the same template map 100+ times at boot.
            file: /(^|[\/\\])YEP_Event(Copier|Morpher|Spawner)\.(js|OMORI)$/,
            swaps: [
                [
                    'if (Yanfly.PreloadedMaps[mapId]) return;',
                    'if (Yanfly.PreloadedMaps[mapId] !== undefined) return;'
                ]
            ]
        }
    ];

    // Lazy per-map section parser for KNS_CsvReader's sheet.csv.
    // Keeps raw UTF-8 bytes in an external Buffer (~6.5 MB native, 0 MB V8 heap)
    // and parses each $map<N> section on demand with a 6-map LRU cache.
    window.__hrpgLazyKnsSheet = function(url) {
        try {
            if (typeof $Node === 'undefined' || !$Node || !$Node.fs || typeof CSV !== 'function') return false;
            var buf = $Node.fs.readFileSync(url);
            if (!buf) return false;
            var raw = (buf.__isBuf && buf._b) ? buf._b : (buf instanceof Uint8Array ? buf : new Uint8Array(buf));
            var len = raw.length | 0;
            if (len < 16384) return false; // small CSV: let stock parser handle it
            var ranges = Object.create(null);
            var curMap = null;
            var curStart = 0;
            var inQ = false;
            var atLineStart = true;
            for (var i = 0; i < len; i++) {
                var b = raw[i];
                if (atLineStart && !inQ && b === 36 && i + 4 < len &&
                    raw[i + 1] === 109 && raw[i + 2] === 97 && raw[i + 3] === 112) { // "$map"
                    var j = i + 4;
                    if (raw[j] >= 48 && raw[j] <= 57) {
                        var idStr = '';
                        while (j < len && raw[j] >= 48 && raw[j] <= 57) {
                            idStr += String.fromCharCode(raw[j++]);
                        }
                        if (curMap !== null) {
                            if (!ranges[curMap]) ranges[curMap] = [];
                            ranges[curMap].push([curStart, i]);
                        }
                        curMap = idStr;
                        curStart = i;
                    }
                }
                if (b === 34) inQ = !inQ;
                atLineStart = (b === 10);
            }
            if (curMap !== null) {
                if (!ranges[curMap]) ranges[curMap] = [];
                ranges[curMap].push([curStart, len]);
            }
            var dec = (typeof TextDecoder === 'function') ? new TextDecoder('utf-8') : null;
            var decodeSlice = function(s, e) {
                var sub = raw.subarray(s, e);
                var str = (typeof window.__hrpgUtf8Decode === 'function') ? window.__hrpgUtf8Decode(sub)
                        : (dec ? dec.decode(sub) : '');
                return str.replace(/\r/g, '');
            };
            var lruOrder = [];
            var lruMap = Object.create(null);
            var reEvent = /\$event(\d+)/, rePage = /\$page(\d+)/, reText = /\$text(\d+)/;
            var loadMap = function(key) {
                if (lruMap[key] !== undefined) return lruMap[key];
                var segs = ranges[key];
                if (!segs) return undefined;
                var mapObj = {};
                var eventId = -1, pageId = -1;
                for (var s = 0; s < segs.length; s++) {
                    var rows = new CSV(decodeSlice(segs[s][0], segs[s][1])).Data;
                    for (var r = 0; r < rows.length; r++) {
                        var csv = rows[r];
                        var c0 = csv && csv[0];
                        if (!c0 || c0.length === 0) continue;
                        if (reEvent.test(c0)) { eventId = RegExp.$1; }
                        else if (rePage.test(c0)) { pageId = RegExp.$1; }
                        else if (reText.test(c0)) {
                            var textId = RegExp.$1;
                            if (!mapObj[eventId]) mapObj[eventId] = {};
                            if (!mapObj[eventId][pageId]) mapObj[eventId][pageId] = {};
                            mapObj[eventId][pageId][textId] = csv;
                        }
                    }
                }
                lruMap[key] = mapObj;
                lruOrder.push(key);
                if (lruOrder.length > 6) {
                    delete lruMap[lruOrder.shift()];
                }
                return mapObj;
            };
            window.$csvSheets = new Proxy({}, {
                get: function(t, prop) {
                    if (typeof prop === 'symbol') return t[prop];
                    var k = String(prop);
                    if (k in t) return t[k];
                    return loadMap(k);
                },
                has: function(t, prop) {
                    var k = String(prop);
                    return (k in t) || !!ranges[k];
                }
            });
            console.log('[rewrite] KNS_CsvReader lazy sheet.csv indexed maps=' + Object.keys(ranges).length + ' bytes=' + len);
            return true;
        } catch (e) {
            console.log('[rewrite] KNS_CsvReader lazy sheet fallback: ' + e);
            return false;
        }
    };

    // Terrax 1.5 parses each event's light descriptor every frame. Cache the
    // three plain tokens only. Keep the plugin's switch, movement, flicker,
    // clipping, time and color-cycle logic (and its random draws) in place.
    var simpleLights = new Map();
    window.__hrpgSimpleLight = function(note) {
        if (typeof note !== 'string') return null;
        var entry = simpleLights.get(note);
        if (entry !== undefined) return entry;
        var m = /^(fire|light) ([0-9]+) (#[0-9A-F]{6})$/i.exec(note);
        entry = m ? { command: m[1].toLowerCase(), radius: m[2], color: m[3] } : null;
        if (simpleLights.size >= 256) simpleLights.clear();
        simpleLights.set(note, entry);
        return entry;
    };

    function simpleLightingNotes(text) {
        var start = text.indexOf('var evid = event_id[i];');
        var end = text.indexOf('var lightid = 0;', start);
        if (start < 0 || end <= start) return text;
        var body = text.slice(start, end);
        var h = 2166136261;
        for (var i=0; i<body.length; ++i) h = Math.imul(h ^ body.charCodeAt(i), 16777619) >>> 0;
        if (h !== 2504728026) return text;
        body = body.replace('var note_args = note.split(" ");',
                    'var __plain = __hrpgSimpleLight(note); var note_args = __plain ? null : note.split(" ");')
                   .replace('var note_command = note_args.shift().toLowerCase();',
                    'var note_command = __plain ? __plain.command : note_args.shift().toLowerCase();')
                   .replace('light_radius = note_args.shift();',
                    'light_radius = __plain ? __plain.radius : note_args.shift();')
                   .replace('var colorvalue = note_args.shift();',
                    'if (__plain) { colorvalue = __plain.color; brightness = 0; direction = 0; next_arg = undefined; } else { var colorvalue = note_args.shift();');
        return text.slice(0, start) + body + '} ' + text.slice(end);
    }

    // Single-pass streaming CSV loader for Hendrix_Localization.js: avoids
    // building a 100+ MB 2D JS array of every language column in V8 heap when
    // loading multi-megabyte game_messages.csv files (issue #63).
    window.__hrpgHendrixLoadCsv = function(text, lang, languages, defaultLanguage, translations, wordTranslations) {
        var n = text.length;
        var pos = (n > 0 && text.charCodeAt(0) === 0xFEFF) ? 1 : 0;

        function nextRow(wantMask, hasNonEmpty, wantCols, outVals) {
            if (pos >= n) return -1;
            var col = 0;
            if (outVals) { outVals[0] = ''; outVals[1] = ''; outVals[2] = ''; }
            while (pos <= n) {
                var needStr = wantCols ? (col === wantCols[0] || col === wantCols[1] || col === wantCols[2]) : true;
                var checkEmpty = wantMask && col < wantMask.length && wantMask[col] >= 0 && !hasNonEmpty[wantMask[col]];
                var field = '';
                var nonSpace = false;
                if (pos < n && text.charCodeAt(pos) === 34) { // '"'
                    pos++;
                    var segStart = pos;
                    var hasEsc = false;
                    while (pos < n) {
                        var ch = text.charCodeAt(pos);
                        if (ch === 34) {
                            if (pos + 1 < n && text.charCodeAt(pos + 1) === 34) {
                                if (needStr) {
                                    field += text.slice(segStart, pos) + '"';
                                }
                                hasEsc = true;
                                nonSpace = true;
                                pos += 2;
                                segStart = pos;
                            } else {
                                if (needStr) {
                                    field = hasEsc ? (field + text.slice(segStart, pos)) : text.slice(segStart, pos);
                                } else if (checkEmpty && !nonSpace) {
                                    for (var k = segStart; k < pos; k++) {
                                        var c2 = text.charCodeAt(k);
                                        if (c2 > 32) { nonSpace = true; break; }
                                    }
                                }
                                pos++;
                                break;
                            }
                        } else {
                            if (checkEmpty && !nonSpace && ch > 32) nonSpace = true;
                            pos++;
                        }
                    }
                    // Skip any trailing chars up to ',' or newline
                    while (pos < n) {
                        var ch2 = text.charCodeAt(pos);
                        if (ch2 === 44 || ch2 === 10 || ch2 === 13) break;
                        pos++;
                    }
                } else {
                    var start = pos;
                    while (pos < n) {
                        var c = text.charCodeAt(pos);
                        if (c === 44 || c === 10 || c === 13) break;
                        if (checkEmpty && !nonSpace && c > 32) nonSpace = true;
                        pos++;
                    }
                    if (needStr) field = text.slice(start, pos);
                }
                if (checkEmpty && (nonSpace || (needStr && field.trim() !== ''))) {
                    hasNonEmpty[wantMask[col]] = true;
                }
                if (outVals) {
                    if (col === wantCols[0]) outVals[0] = field;
                    if (col === wantCols[1]) outVals[1] = field;
                    if (col === wantCols[2]) outVals[2] = field;
                } else if (wantCols === null) {
                    // Header mode: caller passes array in hasNonEmpty
                    hasNonEmpty.push(field);
                }
                col++;
                if (pos >= n) break;
                var sep = text.charCodeAt(pos);
                if (sep === 44) { // ','
                    pos++;
                    continue;
                }
                if (sep === 13) { pos++; if (pos < n && text.charCodeAt(pos) === 10) pos++; }
                else if (sep === 10) { pos++; }
                break;
            }
            return col;
        }

        var headers = [];
        if (nextRow(null, headers, null, null) <= 0) {
            return { availableLanguages: [], chosenLanguage: lang || defaultLanguage };
        }
        var yepNameIndex = headers.indexOf('Excluded');
        var originalIndex = headers.indexOf('Original');
        var langIndex = headers.indexOf(lang);
        var langCols = new Array(headers.length);
        for (var i = 0; i < headers.length; i++) langCols[i] = -1;
        var hasNonEmpty = new Array(languages.length);
        for (var li = 0; li < languages.length; li++) {
            hasNonEmpty[li] = false;
            var ci = headers.indexOf(languages[li].Symbol);
            if (ci >= 0) langCols[ci] = li;
        }

        var dataStartPos = pos;
        var wantCols = (originalIndex !== -1 && langIndex !== -1 && yepNameIndex !== -1)
            ? [yepNameIndex, originalIndex, langIndex]
            : [-1, -1, -1];
        var minCols = Math.max(yepNameIndex, originalIndex, langIndex);
        var vals = ['', '', ''];
        while (pos < n) {
            var cols = nextRow(langCols, hasNonEmpty, wantCols, vals);
            if (cols <= 0) break;
            if (wantCols[0] !== -1 && cols > minCols) {
                var orig = vals[1];
                var trans = vals[2];
                if (orig && trans) {
                    if (trans.indexOf('\n') >= 0) trans = trans.replace(/\n/g, '{{LINEBREAK}}');
                    translations[orig] = trans;
                    var yep = vals[0];
                    if (yep) {
                        translations[yep + orig] = trans;
                        wordTranslations[yep] = trans;
                    }
                }
            }
        }

        var availableLanguages = [];
        for (var a = 0; a < languages.length; a++) {
            if (hasNonEmpty[a]) availableLanguages.push(languages[a].Symbol);
        }
        var chosenLanguage = lang;
        if (availableLanguages.indexOf(chosenLanguage) < 0) {
            chosenLanguage = availableLanguages[0] || defaultLanguage;
            var fallbackIdx = headers.indexOf(chosenLanguage);
            if (fallbackIdx !== -1 && fallbackIdx !== langIndex && originalIndex !== -1 && yepNameIndex !== -1) {
                pos = dataStartPos;
                var fbCols = [yepNameIndex, originalIndex, fallbackIdx];
                var fbMin = Math.max(yepNameIndex, originalIndex, fallbackIdx);
                while (pos < n) {
                    var c3 = nextRow(null, null, fbCols, vals);
                    if (c3 <= 0) break;
                    if (c3 > fbMin) {
                        var o2 = vals[1], t2 = vals[2];
                        if (o2 && t2) {
                            if (t2.indexOf('\n') >= 0) t2 = t2.replace(/\n/g, '{{LINEBREAK}}');
                            translations[o2] = t2;
                            if (vals[0]) {
                                translations[vals[0] + o2] = t2;
                                wordTranslations[vals[0]] = t2;
                            }
                        }
                    }
                }
            }
        }
        return { availableLanguages: availableLanguages, chosenLanguage: chosenLanguage };
    };

    function streamHendrixCsv(text) {
        var marker = 'const lines = parseCSV(content);';
        var start = text.indexOf(marker);
        if (start < 0) return text;
        var endMarker = 'originalTexts.length = 0;';
        var end = text.indexOf(endMarker, start);
        if (end < 0) return text;
        if (text.indexOf('availableLanguages = [];', start) < 0 ||
            text.indexOf('wordTranslations[yepName] = translatedText;', start) < 0)
            return text;
        var replacement =
            'var __hRes = window.__hrpgHendrixLoadCsv(content, lang, languages, defaultLanguage, translations, wordTranslations);\n' +
            '        availableLanguages = __hRes.availableLanguages;\n' +
            '        if (!availableLanguages.includes(currentLanguage)) {\n' +
            '            currentLanguage = __hRes.chosenLanguage;\n' +
            '            ConfigManager.language = currentLanguage;\n' +
            '        }\n' +
            '        content = "";\n' +
            '        ';
        return text.slice(0, start) + replacement + text.slice(end);
    }

    // These MZ plugin versions bind a string lookup before its initializer replaces
    // it with the table reader. Every call through the early binding then allocates
    // another identical closure. Bind after the table has been initialized, leaving
    // each plugin callback and the table's initialization order intact.
    var mzLookupBootstraps = {
        VisuMZ_0_CoreEngine:     [694532, 'a6a7c56954f4cf0834df8724db85630f70d7b2e42f4e83d11756d603400338bc'],
        VisuMZ_1_EventsMoveCore: [536958, 'c95d1df7d142f19ac8421bf455c81e09f4eb982183270f1c1bb6f76ec3a00313'],
        VisuMZ_1_MessageCore:    [347092, '841c14879096e4568fff64f9c3c74263ffd6c8693f960c45c734670821f213bb'],
        VisuMZ_4_MapCameraZoom:  [ 61829, '0fd023deb175e2f8a36054e8edf7d820285fa092463f573dac8e28f503eb51d2'],
        VisuMZ_4_ButtonCmnEvts:  [158985, '07b4bfb3a670f3c4a3132fe2593b14d496738ec4591cb2d4feb6725d1362a55d']
    };

    function mzLookupBootstrap(path) {
        var match = /(?:^|[\/\\])(VisuMZ_\w+)\.js$/.exec(path);
        return match && mzLookupBootstraps[match[1]];
    }

    function bindMzLookupAfterInit(path, text, version) {
        if (!version || text.length !== version[0] || typeof window.__hrpgSha256Hex !== 'function' ||
            window.__hrpgSha256Hex(text) !== version[1]) return text;

        // The verified initializers refer to the decoder directly and finish by
        // rotating its backing table. Only move the adjacent alias declaration.
        var bootstrap = /(const _0x[\da-f]+=_0x[\da-f]+;)(\(function\(_0x[\da-f]+,_0x[\da-f]+\)\{[^\r\n]+?\}\(_0x[\da-f]+,0x[\da-f]+\)\);)/;
        var optimized = text.replace(bootstrap, '$2$1');
        if (optimized !== text) console.log('[rewrite] MZ string lookup initialized once: ' + path);
        return optimized;
    }

    window.__hrpgHasPluginRewrite = function(path) {
        if (/(^|[\/\\])Hendrix_Localization\.js$/i.test(path)) return true;
        if (typeof Utils !== 'undefined' && Utils.RPGMAKER_NAME === 'MZ') return !!mzLookupBootstrap(path);
        for (var r = 0; r < rules.length; r++) {
            if (rules[r].file.test(path)) return true;
        }
        return false;
    };

    window.__hrpgRewritePluginSource = function(path, text) {
        if (typeof Utils !== 'undefined' && Utils.RPGMAKER_NAME === 'MZ') {
            text = bindMzLookupAfterInit(path, text, mzLookupBootstrap(path));
            if (/(^|[\/\\])Hendrix_Localization\.js$/i.test(path)) {
                var nextMzText = streamHendrixCsv(text);
                if (nextMzText !== text) {
                    text = nextMzText;
                    if (typeof console !== 'undefined') console.log('[rewrite] ' + path + ' (streaming CSV)');
                }
            }
            return text;
        }
        for (var r = 0; r < rules.length; r++) {
            var rule = rules[r];
            if (!rule.file.test(path)) continue;
            var ok = true;
            var matched = [];
            for (var i = 0; i < rule.swaps.length; i++) {
                var pat = rule.swaps[i][0];
                if (Array.isArray(pat)) {
                    var found = null;
                    for (var k = 0; k < pat.length; k++) {
                        if (text.indexOf(pat[k]) >= 0) { found = pat[k]; break; }
                    }
                    if (!found) { ok = false; break; }
                    matched.push(found);
                } else {
                    if (text.indexOf(pat) < 0) { ok = false; break; }
                    matched.push(pat);
                }
            }
            if (!ok || (rule.check && !rule.check(text))) continue;
            for (var j = 0; j < rule.swaps.length; j++)
                text = text.split(matched[j]).join(rule.swaps[j][1]);
            if (typeof console !== 'undefined') console.log('[rewrite] ' + path);
        }
        if (/(^|[\/\\])TerraxLighting\.js$/.test(path)) text = simpleLightingNotes(text);
        if (/(^|[\/\\])Hendrix_Localization\.js$/i.test(path)) {
            var nextText = streamHendrixCsv(text);
            if (nextText !== text) {
                text = nextText;
                if (typeof console !== 'undefined') console.log('[rewrite] ' + path + ' (streaming CSV)');
            }
        }
        return text;
    };
})();
