// Opt-in scripted profiler. Native boot loads it after the game scripts only
// when ux0:/data/runtime_profile.flag exists. Game files are never changed.
//
// It drives the game through the stock scenes (load a save, enter a map via
// the game's own event, idle, walk, menus, a battle) and times each phase on
// its own: frames, logic updates and, when wrapping is on, every engine and
// plugin method (class.method labels, self/total ms). One JSON file is
// written at the end: ux0:/data/runtime_profile.json.
//
// Config (ux0:/data/runtime_profile_cfg.json), every key optional:
// {"loadSlot":1, "enterMap":74, "enterEvent":15, "warmupMs":20000,
//  "wrap":true, "phases":[["idle",30000],["walk",40000],["menu",60000],
//  ["battle",60000]], "troopId":0}
(function (G) {
    'use strict';
    var OUT = 'ux0:/data/runtime_profile.json';
    var fs = (typeof require === 'function') ? require('fs') : null;
    var clock = performance.now.bind(performance), now = function () { return clock(); };
    var cfg = {};
    function asText(r) {   // the desktop build's raw fs hands back bytes, not text
        if (typeof r === 'string' || r == null) return r;
        var b = r.__isBuf ? r._b : new Uint8Array(r), s = '';
        for (var i = 0; i < b.length; i++) s += String.fromCharCode(b[i]);
        return s;
    }
    try { if (fs) cfg = JSON.parse(asText(fs.readFileSync('ux0:/data/runtime_profile_cfg.json', 'utf8'))) || {}; } catch (e) { cfg = {}; }
    var warmupMs = cfg.warmupMs || 15000, minSource = 80, doWrap = cfg.wrap !== false;
    var phases = cfg.phases || [['idle', 30000], ['walk', 40000], ['menu', 60000], ['battle', 60000]];
    var sm = G.SceneManager;
    if (!sm) return;

    // ---- manual mode: the owner plays, nothing is driven ------------------
    if (cfg.manual) {
        var t0 = clock(), lastT = clock();
        var keys = ['ok', 'cancel', 'shift', 'menu', 'pageup', 'pagedown', 'up', 'down', 'left', 'right', 'escape', 'tab', 'control'];
        var down = {}, lastScene = '', lastMap = -1, lastEv = false, lastMsg = false, lastChoice = false;
        var win = { at: clock(), frames: 0, max: 0, over20: 0, over33: 0 };
        var ts = function () { return ((clock() - t0) / 1000).toFixed(2); };
        var P = function (s) { console.log('[play] ' + ts() + ' ' + s); };
        var where = function () {
            if (!G.$gameMap || !G.$gamePlayer) return '';
            return 'map=' + $gameMap.mapId() + ' at ' + $gamePlayer.x.toFixed(2) + ',' + $gamePlayer.y.toFixed(2) + ' dir=' + $gamePlayer.direction();
        };
        var sceneOf = function () { var sc = sm._scene; return sc && sc.constructor ? sc.constructor.name : '?'; };
        var runningEvent = function () {
            var it = G.$gameMap && $gameMap._interpreter;
            if (!it || !it.isRunning()) return 0;
            return it._eventId || -1;
        };
        P('manual logging on; cfg ' + JSON.stringify(cfg));
        if (G.Graphics && Graphics.playVideo) {
            var pv = Graphics.playVideo;
            Graphics.playVideo = function (src) { P('movie play ' + src + ' ' + where()); return pv.apply(this, arguments); };
        }
        if (G.BattleManager) {
            var bs = BattleManager.setup;
            BattleManager.setup = function (troopId) { P('battle setup troop=' + troopId + ' ' + where()); return bs.apply(this, arguments); };
            var be = BattleManager.endBattle;
            BattleManager.endBattle = function (result) { P('battle end result=' + result); return be.apply(this, arguments); };
        }
        if (G.Game_Player) {
            var rt = Game_Player.prototype.reserveTransfer;
            Game_Player.prototype.reserveTransfer = function (mapId, x, y) {
                P('transfer reserved -> map ' + mapId + ' ' + x + ',' + y + ' from ' + where());
                return rt.apply(this, arguments);
            };
        }
        if (G.DataManager) {
            var sg = DataManager.saveGame, lg = DataManager.loadGame;
            DataManager.saveGame = function (id) { P('save slot ' + id + ' ' + where()); return sg.apply(this, arguments); };
            DataManager.loadGame = function (id) { var r = lg.apply(this, arguments); P('load slot ' + id + ' ok=' + r + ' ' + where()); return r; };
        }
        var smUpdate = sm.updateMain;
        sm.updateMain = function () {
            var t = clock(), dt = t - lastT;
            lastT = t;
            win.frames++;
            if (dt > win.max) win.max = dt;
            if (dt > 20) win.over20++;
            if (dt > 33) win.over33++;
            if (dt > 100) P('slow frame ' + dt.toFixed(0) + 'ms scene=' + sceneOf() + ' ' + where());
            try {
                var cs = G.Input && Input._currentState;
                if (cs) for (var i = 0; i < keys.length; i++) {
                    var k = keys[i], d = !!cs[k];
                    if (d !== !!down[k]) { down[k] = d; P((d ? 'press ' : 'release ') + k + ' ' + where()); }
                }
                var sn = sceneOf();
                if (sn !== lastScene) { P('scene ' + lastScene + ' -> ' + sn + ' ' + where()); lastScene = sn; }
                var mid = G.$gameMap ? $gameMap.mapId() : -1;
                if (mid !== lastMap && mid > 0) { P('map ' + lastMap + ' -> ' + mid + ' ' + where()); lastMap = mid; }
                var ev = runningEvent();
                if (ev !== lastEv) { P(ev ? 'event ' + ev + ' runs ' + where() : 'event ' + lastEv + ' ended'); lastEv = ev; }
                var msg = G.$gameMessage && $gameMessage.hasText() ? $gameMessage._texts.join(' / ').slice(0, 120) : false;
                if (msg !== lastMsg) { if (msg) P('message "' + msg + '"'); lastMsg = msg; }
                var ch = G.$gameMessage && $gameMessage.isChoice() ? $gameMessage._choices.join(' | ') : false;
                if (ch !== lastChoice) {
                    if (ch) P('choice [' + ch + ']');
                    else if (lastChoice) P('choice closed');
                    lastChoice = ch;
                }
                if (t - win.at >= 2000) {
                    var secs = (t - win.at) / 1000;
                    P('fps=' + (win.frames / secs).toFixed(1) + ' max=' + win.max.toFixed(0) + 'ms >20ms=' + win.over20 +
                      ' >33ms=' + win.over33 + ' scene=' + sn + ' ' + where());
                    win = { at: t, frames: 0, max: 0, over20: 0, over33: 0 };
                }
            } catch (e) { P('logger error ' + e); }
            return smUpdate.apply(this, arguments);
        };
        if (G.Window_ChoiceList) {
            var cok = Window_ChoiceList.prototype.callOkHandler;
            Window_ChoiceList.prototype.callOkHandler = function () { P('choice picked ' + this.index() + ' "' + this.commandName(this.index()) + '"'); return cok.apply(this, arguments); };
        }
        return;
    }

    // ---- player transparency trace (diagnostic) ---------------------------
    // Logs every change of the player's transparency and who made it.
    if (G.Game_CharacterBase) {
        var setT = Game_CharacterBase.prototype.setTransparent;
        Game_CharacterBase.prototype.setTransparent = function (t) {
            if (G.$gamePlayer && this === $gamePlayer && t !== this._transparent) {
                var st = String(new Error().stack || '').split('\n').slice(2, 7).join(' | ');
                console.log('[transparent] player ' + this._transparent + ' -> ' + t + ' map=' +
                    (G.$gameMap ? $gameMap.mapId() : 0) + ' scene=' + sceneName() + ' at ' + st);
            }
            return setT.call(this, t);
        };
        var dmLoad = DataManager.loadGame;
        DataManager.loadGame = function (id) {
            var ok = dmLoad.apply(this, arguments);
            console.log('[transparent] after loadGame(' + id + ') ok=' + ok + ' player=' +
                (G.$gamePlayer ? $gamePlayer._transparent : '?') + ' file=' +
                (StorageManager.isLocalMode && StorageManager.isLocalMode() && StorageManager.localFilePath ? StorageManager.localFilePath(id) : 'web:' + id));
            return ok;
        };
    }

    // ---- per-phase measurement --------------------------------------------
    var cur = null, results = [], stack = [], aStack = [], wrapped = 0, skipped = 0, log = [];
    var doAlloc = !!cfg.allocProbe && typeof G.__hrpgNewSpaceUsed === 'function';
    var getNewSpace = doAlloc ? G.__hrpgNewSpaceUsed : null;
    function flushProgress() {
        try { if (fs) fs.writeFileSync('ux0:/data/runtime_profile_progress.txt', log.join('\n')); } catch (e) {}
    }
    function note(s) {
        log.push(Math.round(now()) + ' ' + s); console.log('[profile] ' + s);
        // Never write to the memory card mid-phase (synchronous I/O stalls).
        if (!cur) flushProgress();
    }
    function sceneName() { return sm._scene ? sm._scene.constructor.name : ''; }
    function beginPhase(name) {
        cur = {name: name, startAt: now(), frames: 0, updates: 0, updateMs: 0, maxUpdateMs: 0,
            dts: [], hwDts: [], lastRenderAt: 0,
            gfStart: G.Graphics ? Graphics.frameCount : 0, scenes: {}, stats: {}, map: G.$gameMap ? $gameMap.mapId() : 0};
        note('phase ' + name + ' begins on map ' + cur.map + ' scene ' + sceneName());
        try { census(); } catch (e) { note('census error ' + e); }
    }
    // One-time count of the scene's display tree: per class, how many nodes
    // are hidden, empty (no frame) or fully off-screen, to see what the
    // render walk visits for nothing.
    var censusIds = 0;
    function census() {
        var root = sm._scene; if (!root) return;
        var W = G.Graphics ? Graphics.width : 816, H = G.Graphics ? Graphics.height : 624;
        var by = {}, total = 0, big = [];
        (function walk(n, hiddenAbove) {
            total++;
            var k = (n.constructor && n.constructor.name) || '?';
            var r = by[k] || (by[k] = [0, 0, 0, 0, 0]); // count hidden empty offscreen drawn
            r[0]++;
            var hidden = hiddenAbove || !n.visible || !n.renderable || n.alpha <= 0;
            var tex = n._texture, fr = tex && tex._frame;
            if (hidden) r[1]++;
            else if (tex && (!fr || fr.width <= 0 || fr.height <= 0 || !tex.valid)) r[2]++;
            else if (tex && n.transform && n.transform.worldTransform) {
                var wt = n.transform.worldTransform, ax = n.anchor ? n.anchor.x : 0, ay = n.anchor ? n.anchor.y : 0;
                var x0 = wt.tx - ax * fr.width * wt.a, y0 = wt.ty - ay * fr.height * wt.d;
                var x1 = x0 + fr.width * wt.a, y1 = y0 + fr.height * wt.d;
                if (Math.max(x0, x1) <= 0 || Math.min(x0, x1) >= W || Math.max(y0, y1) <= 0 || Math.min(y0, y1) >= H) r[3]++;
                else {
                    r[4]++;
                    // on-screen area in kilopixels (clipped to the screen)
                    var cw = Math.min(W, Math.max(x0, x1)) - Math.max(0, Math.min(x0, x1));
                    var chh = Math.min(H, Math.max(y0, y1)) - Math.max(0, Math.min(y0, y1));
                    r[5] = (r[5] || 0) + Math.round(cw * chh / 1000);
                    // Remember the biggest draws: what fills the most pixels.
                    var bm = n.bitmap, src = tex.baseTexture && (tex.baseTexture.source || (tex.baseTexture.resource && tex.baseTexture.resource.source));
                    var url = (bm && (bm._url || bm.url)) || (src && src.src) || '';
                    var chain = [], pp = n.parent;
                    for (var d = 0; pp && d < 3; d++, pp = pp.parent) chain.push((pp.constructor && pp.constructor.name) || '?');
                    var mf = n._frame && n._frame.width !== undefined ? ' f' + n._frame.x + ',' + n._frame.y + ',' + n._frame.width + 'x' + n._frame.height : '';
                    var bid = bm ? (bm.__censusId || (bm.__censusId = ++censusIds)) : 0;
                    big.push([Math.round(cw * chh / 1000), k + '<' + chain.join('<') + mf + ' bm' + bid + (url ? ' ' + String(url).replace(/^.*\/img\//, '') : '') +
                        ' ' + fr.width + 'x' + fr.height + ' s' + wt.a.toFixed(2) + ',' + wt.d.toFixed(2) +
                        ' a' + (+n.worldAlpha).toFixed(2) + ' b' + (n.blendMode | 0) + (n.tint !== undefined && n.tint !== 0xFFFFFF ? ' tint' : '')]);
                }
            }
            var ch = n.children; if (ch) for (var i = 0; i < ch.length; i++) walk(ch[i], hidden);
        })(root, false);
        var rows = Object.keys(by).sort(function(a, b) { return by[b][0] - by[a][0]; }).slice(0, 18)
            .map(function(k) { var r = by[k]; return k + ' ' + r.slice(0, 5).join('/') + (r[5] ? ' ' + r[5] + 'kpx' : ''); });
        note('census nodes=' + total + ' (class n/hidden/empty/offscreen/drawn): ' + rows.join(', '));
        big.sort(function(a, b) { return b[0] - a[0]; });
        note('census biggest draws (kpx, screen ' + W + 'x' + H + '): ' + big.slice(0, 24).map(function(e) { return e[0] + ' ' + e[1]; }).join(' | '));
    }
    function summarizeFrametimes(dts) {
        var n = dts.length;
        if (!n) return {n: 0, p50: 0, p95: 0, p99: 0, max: 0, onePctLow: 0, over17: 0, over17Pct: 0, over20: 0, over20Pct: 0, over33: 0, over33Pct: 0};
        var s = dts.slice().sort(function (a, b) { return a - b; });
        var o17 = 0, o20 = 0, o33 = 0;
        for (var i = 0; i < n; i++) {
            var d = s[i];
            if (d > 17.0) { o17++; if (d > 20.0) { o20++; if (d > 33.4) o33++; } }
        }
        var p50 = s[Math.floor((n - 1) * 0.50)];
        var p95 = s[Math.floor((n - 1) * 0.95)];
        var p99 = s[Math.floor((n - 1) * 0.99)];
        var max = s[n - 1];
        var tail = Math.max(1, Math.ceil(n * 0.01)), tsum = 0;
        for (var j = n - tail; j < n; j++) tsum += s[j];
        var onePctLow = tsum > 0 ? (1000 * tail / tsum) : 0;
        return {
            n: n, p50: +p50.toFixed(2), p95: +p95.toFixed(2), p99: +p99.toFixed(2), max: +max.toFixed(2),
            onePctLow: +onePctLow.toFixed(1),
            over17: o17, over17Pct: +(100 * o17 / n).toFixed(1),
            over20: o20, over20Pct: +(100 * o20 / n).toFixed(1),
            over33: o33, over33Pct: +(100 * o33 / n).toFixed(1)
        };
    }
    function endPhase(extra) {
        if (!cur) return;
        var rows = [], el = now() - cur.startAt;
        for (var k in cur.stats) {
            var s = cur.stats[k];
            var row = {fn: k, calls: s.calls, selfMs: +s.self.toFixed(3), totalMs: +s.total.toFixed(3)};
            if (doAlloc) {
                row.aSelfKB = +(s.aSelf / 1024).toFixed(1);
                row.aTotalKB = +(s.aTotal / 1024).toFixed(1);
            }
            rows.push(row);
        }
        rows.sort(function (a, b) { return b.selfMs - a.selfMs; });
        var ft = summarizeFrametimes(cur.dts);
        var hwFt = cur.hwDts.length ? summarizeFrametimes(cur.hwDts) : null;
        var avgFps = el > 0 ? cur.frames * 1000 / el : 0;
        results.push({phase: cur.name, elapsedMs: el, frames: cur.frames, updates: cur.updates,
            graphicsFrames: G.Graphics ? Graphics.frameCount - cur.gfStart : 0,
            fps: +avgFps.toFixed(2), updatesPerSec: +(el > 0 ? cur.updates * 1000 / el : 0).toFixed(2),
            updateMeanMs: +(cur.updates ? cur.updateMs / cur.updates : 0).toFixed(2), updateMaxMs: +cur.maxUpdateMs.toFixed(2),
            ft: ft, hwFt: hwFt, map: G.$gameMap ? $gameMap.mapId() : cur.map, scenes: cur.scenes, note: extra || '',
            flags: cur.flags || '{}', rows: rows.slice(0, 250)});
        var hwStr = hwFt ? (' || hw p50=' + hwFt.p50 + ' p95=' + hwFt.p95 + ' >17=' + hwFt.over17 + ' (' + hwFt.over17Pct + '%) >20=' + hwFt.over20 + ' >33=' + hwFt.over33) : '';
        note('phase ' + cur.name + ' done: ' + cur.frames + ' frames (' + cur.updates + ' upd) in ' + Math.round(el) +
            ' ms | fps=' + avgFps.toFixed(2) + ' p50=' + ft.p50 + ' p95=' + ft.p95 + ' p99=' + ft.p99 +
            ' 1%low=' + ft.onePctLow + ' | >17ms=' + ft.over17 + ' (' + ft.over17Pct + '%) >20ms=' + ft.over20 +
            ' (' + ft.over20Pct + '%) >33ms=' + ft.over33 + ' (' + ft.over33Pct + '%) max=' + ft.max + 'ms' + hwStr);
        try {
            var fp = {}, w = G.window || G;
            ['__hrpgIdleEventStats', '__hrpgSkillMemoStats', '__hrpgAnimSkipStats', '__hrpgPureMemoStats', '__hrpgVSyncDampStats'].forEach(function(k) {
                if (typeof w[k] === 'function') fp[k.replace('__hrpg', '')] = w[k]();
            });
            if (w.__hrpgMapRefresh) fp.mapRefresh = w.__hrpgMapRefresh;
            if (w.__hrpgWalkFast) fp.sc = {skip: w.__hrpgWalkFast.offscreenSkipped, full: w.__hrpgWalkFast.offscreenFull, pos: w.__hrpgWalkFast.offscreenPos, posRefused: w.__hrpgWalkFast.offscreenPosRefused};
            note('fast-path counters (cumulative): ' + JSON.stringify(fp));
        } catch (e) {}
        cur = null;
        flushProgress();
        writeAll(); // keep finished phases even if a later one crashes
    }
    function writeAll(error) {
        var out = {version: 2, wrapEnabled: doWrap, wrapped: wrapped, skippedSmall: skipped, cfg: cfg,
            phases: results, log: log};
        if (error) out.error = String(error);
        try { if (fs) fs.writeFileSync(OUT, JSON.stringify(out)); } catch (e) {}
        console.log('[profile] wrote ' + OUT);
    }

    // ---- method wrapping ----------------------------------------------------
    function wrapFn(owner, key, label) {
        var d = Object.getOwnPropertyDescriptor(owner, key);
        if (!d || typeof d.value !== 'function' || !d.writable && !d.configurable) return;
        var f = d.value;
        if (f.__profWrapped || key === 'constructor') return;
        var src;
        try { src = Function.prototype.toString.call(f); } catch (e) { return; }
        if (src.indexOf('[native code]') >= 0) return;
        // Constructors (class syntax, capitalized names, or real prototypes)
        // must keep working with `new`; leave them alone.
        if (/^class[\s{]/.test(src) || /^[A-Z]/.test(key) ||
            (f.prototype && Object.getOwnPropertyNames(f.prototype).length > 1)) return;
        if (src.length < minSource) { skipped++; return; }
        var w = function () {
            if (!cur) return f.apply(this, arguments);
            var s = cur.stats[label] || (cur.stats[label] = {calls: 0, self: 0, total: 0, aSelf: 0, aTotal: 0});
            var t0 = now(), depth = stack.length;
            var a0 = doAlloc ? getNewSpace() : 0;
            stack.push(0);
            if (doAlloc) aStack.push(0);
            try { return f.apply(this, arguments); }
            finally {
                var el = now() - t0, child = stack.pop();
                s.calls++; s.total += el; s.self += el - child;
                if (depth) stack[depth - 1] += el;
                if (doAlloc) {
                    var aChild = aStack.pop();
                    var aDelta = getNewSpace() - a0;
                    if (aDelta >= 0) {
                        var aSelf = aDelta - aChild;
                        if (aSelf < 0) aSelf = 0;
                        s.aTotal += aDelta;
                        s.aSelf += aSelf;
                        if (depth) aStack[depth - 1] += aDelta;
                    }
                }
            }
        };
        w.__profWrapped = true; w.__profOriginal = f;
        for (var p in f) { try { w[p] = f[p]; } catch (e) {} }
        if (f.prototype) w.prototype = f.prototype;
        try { Object.defineProperty(owner, key, {value: w, writable: true, configurable: true, enumerable: d.enumerable}); wrapped++; }
        catch (e) {}
    }
    function wrapObject(obj, name) {
        if (!obj || (typeof obj !== 'object' && typeof obj !== 'function')) return;
        Object.getOwnPropertyNames(obj).forEach(function (k) { wrapFn(obj, k, name + '.' + k); });
    }
    var builtin = /^(Object|Function|Array|Number|String|Boolean|Symbol|Error|\w*Error|Math|JSON|Date|RegExp|Map|Set|WeakMap|WeakSet|Promise|Proxy|Reflect|ArrayBuffer|SharedArrayBuffer|DataView|\w+Array|BigInt|Atomics|Intl|WebAssembly|console|performance|require|process|globalThis|window|self|document|navigator|location|localStorage|Image|HTMLCanvasElement|HTMLImageElement|XMLHttpRequest|Audio|AudioContext|webkitAudioContext|setTimeout|setInterval|clearTimeout|clearInterval|requestAnimationFrame|cancelAnimationFrame|eval|isNaN|isFinite|parseInt|parseFloat|escape|unescape|encodeURI|encodeURIComponent|decodeURI|decodeURIComponent|PIXI|Performance|global|module|exports|Buffer)$/;
    // "wrapOnly": ["Game_Map.update", "SceneManager.static.renderScene",
    // "@lightmask._updateMask", ...] times just these (cheap enough for the
    // Vita). "@lightmask" is TerraxLighting's private class, reached through
    // the live map spriteset.
    function installOnly(list) {
        list.forEach(function (spec) {
            var parts = spec.split('.'), owner = null, key = parts[parts.length - 1];
            if (parts[0] === '@lightmask') {
                var ss = sm._scene && sm._scene._spriteset, lm = ss && ss._lightmask;
                owner = lm ? Object.getPrototypeOf(lm) : null;
            } else if (parts.length === 3 && parts[0] === 'PIXI') {
                owner = G.PIXI && G.PIXI[parts[1]] && G.PIXI[parts[1]].prototype;
            } else if (parts.length === 3 && parts[1] === 'static') {
                owner = G[parts[0]];
            } else if (parts.length === 2 && G[parts[0]]) {
                owner = G[parts[0]].prototype;
            }
            var before = wrapped;
            if (owner) { var keep = minSource; minSource = 0; wrapFn(owner, key, spec); minSource = keep; }
            if (wrapped === before) note('wrapOnly: could not wrap ' + spec);
        });
        note('wrapped ' + wrapped + ' selected functions');
    }
    function install() {
        if (cfg.wrapOnly) return installOnly(cfg.wrapOnly);
        Object.getOwnPropertyNames(G).forEach(function (name) {
            if (builtin.test(name) || name.indexOf('__') === 0 || name.charAt(0) === '$') return;
            var v;
            try { v = G[name]; } catch (e) { return; }
            if (typeof v === 'function') {
                if (v.prototype) wrapObject(v.prototype, name);
                wrapObject(v, name + '.static');
            } else if (v && typeof v === 'object' && !Array.isArray(v)) {
                wrapObject(v, name);
                Object.getOwnPropertyNames(v).forEach(function (k) {
                    var c; try { c = v[k]; } catch (e) { return; }
                    if (typeof c === 'function' && c.prototype) wrapObject(c.prototype, name + '.' + k);
                });
            }
        });
        if (G.PIXI) Object.getOwnPropertyNames(PIXI).forEach(function (k) {
            var c; try { c = PIXI[k]; } catch (e) { return; }
            if (typeof c === 'function' && c.prototype) wrapObject(c.prototype, 'PIXI.' + k);
            else if (c && typeof c === 'object' && k !== 'utils') wrapObject(c, 'PIXI.' + k);
        });
        note('wrapped ' + wrapped + ' functions, skipped ' + skipped + ' small');
    }

    // ---- input helpers (stock Input state, one key at a time) ---------------
    var held = null, pulseState = false;
    function release() { if (held && G.Input) Input._currentState[held] = false; held = null; }
    function hold(key) { if (held !== key) { release(); Input._currentState[key] = true; held = key; } }
    function pulse(key) {   // down one update, up the next
        pulseState = !pulseState;
        if (pulseState) { release(); Input._currentState[key] = true; held = key; } else release();
    }

    // ---- scenario driver ----------------------------------------------------
    var st = {stage: 'boot', loadAsked: false, loadChosen: false, enterSince: 0, entered: !cfg.enterEvent,
        mapSince: 0, phaseIdx: -1, phaseAt: 0, sub: 0, subAt: 0, lastPos: null, posAt: 0, dirIdx: 0,
        lastInteractAt: 0, transferSent: false, transferSettledAt: 0, menuItemsGiven: false, menuUsedItem: false,
        battleStarted: false, battleAborted: false, battlePulseTick: 0, done: false};
    var doCapture = !!cfg.captureCheckpoints && typeof G.__hrpgCaptureFrame === 'function';
    var captured = {}, pendingCapture = null;
    function requestCapture(tag) {
        if (!doCapture || !tag || captured[tag] || pendingCapture) return;
        captured[tag] = true;
        pendingCapture = tag;
    }
    var dirs = ['up', 'left', 'down', 'right'];
    var menuSteps = [['Scene_Menu', null], ['Scene_Item', 'down'], ['Scene_Equip', 'down'], ['Scene_Status', null]];
    var menuFullSteps = [
        ['Scene_Menu', 'down', 3000],
        ['Scene_Item', 'use', 5500],
        ['Scene_Skill', 'down', 4000],
        ['Scene_Equip', 'down', 4000],
        ['Scene_Status', null, 3000]
    ];

    function busyMessage() { return G.$gameMessage && $gameMessage.isBusy(); }
    function onMap() { return sm._scene && sm._scene.constructor === G.Scene_Map; }
    // MV: SceneManager.isCurrentSceneStarted(); MZ: Scene_Base.isStarted().
    function sceneStarted() {
        var sc = sm._scene;
        if (!sc) return false;
        if (typeof sm.isCurrentSceneStarted === 'function') return sm.isCurrentSceneStarted();
        return typeof sc.isStarted === 'function' ? sc.isStarted() : true;
    }
    function started() { return sm._scene && sceneStarted() && !sm.isSceneChanging(); }

    function nextPhase() {
        release();
        if (st.phaseIdx >= 0) endPhase();
        st.phaseIdx++; st.sub = 0; st.subAt = Date.now();
        st.battleStarted = false; st.battleAborted = false; st.battleLogAt = 0; st.battlePulseTick = 0;
        st.transferSent = false; st.transferSettledAt = 0; st.lastInteractAt = 0;
        st.menuItemsGiven = false; st.menuUsedItem = false; st.lastPos = null; st.posAt = Date.now();
        if (st.phaseIdx >= phases.length) {
            st.done = true; writeAll(); note('scenario complete'); return;
        }
        st.phaseAt = Date.now();
        // A/B inside one run: a phase may carry {flags: {...}}; they replace
        // window.__hrpgFlags for that phase (fast paths read them per call).
        var opt = phases[st.phaseIdx][2], F = G.__hrpgFlags || (G.__hrpgFlags = {});
        Object.keys(F).forEach(function(k) { delete F[k]; });
        if (opt && opt.flags) Object.keys(opt.flags).forEach(function(k) { F[k] = opt.flags[k]; });
        beginPhase(phases[st.phaseIdx][0]);
        if (cur) cur.flags = JSON.stringify(F);
    }

    function driveMenu() {
        // Even sub: open menuSteps[sub/2] from the map. Odd sub: stay ~6 s
        // (moving the cursor where useful), then close back to the map.
        var stepIdx = Math.floor(st.sub / 2), opening = st.sub % 2 === 0;
        if (stepIdx >= menuSteps.length) { stepIdx = 0; st.sub = 0; opening = true; }
        var step = menuSteps[stepIdx], target = G[step[0]];
        if (opening) {
            if (!onMap() || !started()) return;
            if (target === G.Scene_Equip || target === G.Scene_Status) $gameParty.setMenuActor($gameParty.leader());
            note('menu open ' + step[0]); sm.push(target); st.sub++; st.subAt = Date.now();
        } else {
            if (!sm._scene || sm._scene.constructor !== target || !started()) return;
            if (step[1] && Date.now() - st.subAt < 6000) { pulse(step[1]); return; }
            if (Date.now() - st.subAt < 6000) return;
            release(); note('menu close ' + step[0]); sm.pop(); st.sub++; st.subAt = Date.now();
        }
    }

    function phaseKind(ph) {
        var opt = ph[2];
        if (opt && opt.kind) return opt.kind;
        var nm = String(ph[0] || '');
        if (nm === 'still' || nm === 'idle' || nm.indexOf('still_') === 0 || nm.indexOf('idle_') === 0) return 'idle';
        if (nm === 'walk' || nm.indexOf('walk_') === 0) return 'walk';
        if (nm === 'interact' || nm.indexOf('interact_') === 0) return 'walk';
        if (nm === 'menu_full' || nm.indexOf('menu_full') === 0) return 'menu_full';
        if (nm === 'menu' || nm.indexOf('menu_') === 0) return 'menu';
        if (nm === 'battle' || nm.indexOf('battle_') === 0) return 'battle';
        if (nm === 'transfer' || nm.indexOf('transfer_') === 0) return 'transfer';
        return nm;
    }

    function driveTransfer(opt) {
        if (!opt || !opt.mapId) { nextPhase(); return; }
        if (busyMessage()) { pulse('ok'); return; }
        if (!st.transferSent) {
            if (!onMap() || !started()) return;
            if (opt.switches && G.$gameSwitches) {
                for (var i = 0; i < opt.switches.length; i++) {
                    var sw = opt.switches[i];
                    $gameSwitches.setValue(sw[0], !!sw[1]);
                }
            }
            note('transfer -> map ' + opt.mapId + ' (' + (opt.x || 1) + ',' + (opt.y || 1) + ')');
            $gamePlayer.reserveTransfer(opt.mapId, opt.x || 1, opt.y || 1, opt.dir || 2, 0);
            st.transferSent = true;
            st.transferSettledAt = 0;
            return;
        }
        if (onMap() && started() && $gameMap.mapId() === opt.mapId &&
            !$gamePlayer.isTransferring() && !$gameMap.isEventRunning()) {
            if (!st.transferSettledAt) st.transferSettledAt = Date.now();
            if (Date.now() - st.transferSettledAt >= (opt.settleMs || 1500)) {
                nextPhase();
            }
        } else {
            st.transferSettledAt = 0;
        }
    }

    function driveMenuFull(opt) {
        var stepIdx = Math.floor(st.sub / 2), opening = st.sub % 2 === 0;
        if (stepIdx >= menuFullSteps.length) { stepIdx = 0; st.sub = 0; opening = true; }
        var step = menuFullSteps[stepIdx], target = G[step[0]], stayMs = step[2] || 4000;
        if (opening) {
            if (!onMap() || !started()) return;
            if (!st.menuItemsGiven && opt && opt.giveItems && G.$gameParty && G.$dataItems) {
                st.menuItemsGiven = true;
                for (var gi = 0; gi < opt.giveItems.length; gi++) {
                    var it = $dataItems[opt.giveItems[gi]];
                    if (it) $gameParty.gainItem(it, 2);
                }
                var ld = $gameParty.leader();
                if (ld && ld.hp >= ld.mhp && ld.mhp > 20) ld.setHp(ld.mhp - 15);
            }
            if (target === G.Scene_Equip || target === G.Scene_Status || target === G.Scene_Skill) {
                if (G.$gameParty && $gameParty.leader()) $gameParty.setMenuActor($gameParty.leader());
            }
            note('menu_full open ' + step[0]); sm.push(target); st.sub++; st.subAt = Date.now();
        } else {
            var el = Date.now() - st.subAt;
            if (onMap() && started() && el > 1200) {
                // Using an item with a common event returns to Scene_Map automatically.
                release(); note('menu_full returned to map from ' + step[0]);
                st.sub++; st.subAt = Date.now();
                return;
            }
            if (!sm._scene || sm._scene.constructor !== target || !started()) return;
            if (step[0] === 'Scene_Menu' && el >= 900 && !st.menuWinDiag) {
                st.menuWinDiag = true;
                try {
                    var wl = sm._scene._windowLayer, ch = wl && wl.children || [];
                    for (var wi = 0; wi < ch.length; wi++) {
                        var w = ch[wi];
                        if (!w || !w._isWindow) continue;
                        var bs = w._windowBackSprite, bbm = bs && bs.bitmap;
                        var px = (bbm && bbm.width > 12 && bbm.height > 12 && bbm.getAlphaPixel) ? (bbm.getPixel(10, 10) + '/a=' + bbm.getAlphaPixel(10, 10)) : 'none';
                        note('win-diag ' + (w.constructor && w.constructor.name) + ' ' + w.x + ',' + w.y + ' ' + w.width + 'x' + w.height +
                            ' op=' + w.opacity + ' bop=' + w.backOpacity + ' vis=' + w.visible + ' open=' + w.openness +
                            ' bDirty=' + !!w._hrpgBackDirty + ' bs=' + (bs ? ('vis=' + bs.visible + ' a=' + (+bs.alpha).toFixed(2) + ' bm=' + (bbm ? bbm.width + 'x' + bbm.height : 'null')) : 'null') +
                            ' px10=' + px);
                    }
                } catch (e) { note('win-diag err ' + e); }
            }
            if (doCapture && el >= 900 && !captured['menu_' + step[0]]) {
                requestCapture('menu_' + step[0]);
            }
            if (step[1] === 'use' && el < stayMs) {
                if (!st.menuUsedItem && el > 1200 && el < 3800) {
                    pulse('ok');
                    if (el > 3200) st.menuUsedItem = true;
                } else {
                    pulse('down');
                }
                return;
            }
            if (step[1] && step[1] !== 'use' && el < stayMs) { pulse(step[1]); return; }
            if (el < stayMs) return;
            release(); note('menu_full close ' + step[0]); sm.pop(); st.sub++; st.subAt = Date.now();
        }
    }

    function driveWalk(opt) {
        if (sm._scene && sm._scene.constructor === G.Scene_Battle) {
            if (started() && BattleManager._phase === 'input') {
                release(); BattleManager.abort();
            } else {
                pulse('ok');
            }
            return;
        }
        if (!onMap() || !started()) return;
        if (busyMessage()) { pulse('ok'); return; }
        var p = $gamePlayer, pos = p.x + ',' + p.y, nowMs = Date.now();
        if (pos !== st.lastPos) { st.lastPos = pos; st.posAt = nowMs; }
        else if (nowMs - st.posAt > (opt && opt.turnMs || 1500)) { st.dirIdx = (st.dirIdx + 1) % 4; st.posAt = nowMs; }
        if (opt && opt.interact && nowMs - st.lastInteractAt > 2200) {
            st.lastInteractAt = nowMs;
            pulse('ok');
            return;
        }
        hold(dirs[st.dirIdx]);
    }

    function pickTroop(opt) {
        if (opt && opt.troopId) return opt.troopId;
        if (cfg.troopId) return cfg.troopId;
        var list = $gameMap.encounterList ? $gameMap.encounterList() : [];
        for (var i = 0; i < list.length; i++) if (list[i] && list[i].troopId && $dataTroops[list[i].troopId]) return list[i].troopId;
        for (var t = 1; t < $dataTroops.length; t++) if ($dataTroops[t] && $dataTroops[t].members.length) return t;
        return 0;
    }

    function driveBattle(phaseLen, opt) {
        if (!st.battleStarted) {
            if (!onMap() || !started()) return;
            if (busyMessage()) { pulse('ok'); return; }
            var troop = pickTroop(opt);
            if (!troop) { note('no troop found'); st.battleStarted = true; return; }
            note('battle troop ' + troop + (G.$dataTroops && $dataTroops[troop] ? ' (' + $dataTroops[troop].name + ')' : ''));
            if (opt && opt.giveSkills && G.$gameParty && $gameParty.leader()) {
                var ld = $gameParty.leader();
                for (var si = 0; si < opt.giveSkills.length; si++) ld.learnSkill(opt.giveSkills[si]);
            }
            BattleManager.setup(troop, true, true);   // can escape, can lose (no game over)
            $gamePlayer.makeEncounterCount();
            sm.push(G.Scene_Battle);
            st.battleStarted = true; return;
        }
        if (sm._scene && sm._scene.constructor === G.Scene_Battle) {
            // Keep the party alive & unrestricted: test harness only, saves untouched.
            if (G.$gameParty) $gameParty.members().forEach(function (a) {
                if (a.isDead()) a.revive();
                if (a.hp < a.mhp) a.setHp(a.mhp);
                if (a.mp < a.mmp) a.setMp(a.mmp);
                if (a.states) {
                    var sts = a.states();
                    for (var k = 0; k < sts.length; k++) {
                        if (sts[k] && sts[k].restriction >= 2) a.removeState(sts[k].id);
                    }
                }
            });
            // End the battle only between turns: aborting while an action
            // sequence plays (YEP Battle Engine) can leave it waiting forever.
            var late = Date.now() - st.phaseAt - (phaseLen - 3000);
            if (!st.battleLogAt || Date.now() - st.battleLogAt > 10000) {
                st.battleLogAt = Date.now();
                note('battle state phase=' + BattleManager._phase + ' msgBusy=' + busyMessage() +
                     ' busy=' + (sm._scene._spriteset ? sm._scene._spriteset.isBusy() : '?') +
                     ' log=' + (sm._scene._logWindow ? sm._scene._logWindow.isBusy() : '?'));
            }
            if (!st.battleAborted && late > 0 && BattleManager._phase !== 'battleEnd' &&
                (BattleManager._phase === 'input' || late > 45000)) {
                st.battleAborted = true; release();
                note('battle abort phase=' + BattleManager._phase + ' late_ms=' + Math.round(late));
                BattleManager.abort(); return;
            }
            if (!st.battleAborted) {
                st.battlePulseTick++;
                if (opt && opt.useSkills && sm._scene._actorCommandWindow && sm._scene._actorCommandWindow.active && (st.battlePulseTick % 6) === 2) {
                    pulse('down');
                } else {
                    pulse('ok');
                }
            }
        }
    }

    // One-time render probe: what the screen-overlay layers look like
    // (TerraxLighting darkness etc.). Written to its own file.
    function probe() {
        var out = {map: $gameMap.mapId(), scene: sceneName()};
        try {
            var r = Graphics._renderer;
            out.renderer = r ? (r.type + ' ' + (r.constructor && r.constructor.name)) : null;
            if (r && r.blendModes && G.PIXI) out.multiplyBlend = r.blendModes[PIXI.BLEND_MODES.MULTIPLY];
            if (G.PIXI && PIXI.CanvasTinter) out.canUseMultiply = PIXI.CanvasTinter.canUseMultiply;
            var ss = sm._scene._spriteset;
            out.spritesetChildren = ss ? ss.children.map(function (c) { return c.constructor.name; }) : null;
            var lm = ss && ss._lightmask;
            if (lm) {
                out.lightmask = {visible: lm.visible, alpha: lm.alpha, children: lm.children.length,
                    sprites: (lm._sprites || []).map(function (s) {
                        return {blendMode: s.blendMode, visible: s.visible, opacity: s.opacity, alpha: s.alpha,
                            w: s.bitmap && s.bitmap.width, h: s.bitmap && s.bitmap.height, sameMask: s.bitmap === lm._maskBitmap};
                    })};
                var b = lm._maskBitmap;
                if (b) {
                    var w = b.width, h = b.height, pts = [[w / 2, h / 2], [w / 2 + 100, h / 2], [w / 2 + 200, h / 2],
                        [w / 2 + 300, h / 2], [20, 20], [w - 20, h - 20]];
                    out.maskSize = [w, h];
                    out.maskSamples = pts.map(function (p) {
                        var d = b._context.getImageData(Math.floor(p[0]), Math.floor(p[1]), 1, 1).data;
                        return [Math.floor(p[0]), Math.floor(p[1]), d[0], d[1], d[2], d[3]];
                    });
                }
            }
            out.tint = $gameVariables.valueTintValueSave ? $gameVariables.valueTintValueSave() : null;
            out.scriptActive = $gameVariables.valueScriptActive ? $gameVariables.valueScriptActive() : null;
        } catch (e) { out.error = String(e && e.stack || e); }
        try { if (fs) fs.writeFileSync('ux0:/data/runtime_probe.json', JSON.stringify(out)); } catch (e) {}
        note('probe written');
    }

    function drive() {
        if (st.done) return;
        var sc = sm._scene;
        if (!sc || !sceneStarted()) return;
        if (st.stage === 'boot') {
            // Advance past HIME_PreTitleEvents language/warning prompts (e.g. Saihate Map 109).
            if (sc.constructor && sc.constructor.name === 'Scene_PretitleMap') {
                if (busyMessage() || (G.$gameMessage && $gameMessage.isChoice && $gameMessage.isChoice())) {
                    pulse('ok');
                }
                return;
            }
            // "newGame": true starts a new game from the title instead of loading.
            if (cfg.newGame && !st.loadAsked && sc.constructor === G.Scene_Title && sc._commandWindow) {
                st.loadAsked = true; note('title -> new game'); sc._commandWindow.close(); sc.commandNewGame(); return;
            }
            if (cfg.newGame && !st.loadAsked && sc.constructor && sc.constructor.name === 'Scene_OmoriTitleScreen' && sc._commandActive && typeof sc.commandNewGame === 'function') {
                st.loadAsked = true; note('omori title -> new game'); sc.commandNewGame(); return;
            }
            var wantLoad = cfg.loadSlot || typeof cfg.loadFileId === 'number';
            if (wantLoad && !st.loadAsked && sc.constructor === G.Scene_Title) {
                st.loadAsked = true; note('title -> Scene_Load'); sm.push(G.Scene_Load); return;
            }
            if (wantLoad && st.loadAsked && !st.loadChosen && sc.constructor === G.Scene_Load && sc._listWindow) {
                st.loadChosen = true;
                // "loadFileId" (MZ): the save file id itself; 0 is the autosave.
                if (typeof cfg.loadFileId === 'number' && sc._listWindow.selectSavefile) sc._listWindow.selectSavefile(cfg.loadFileId);
                else sc._listWindow.select(cfg.loadSlot - 1);
                note('load ' + (typeof cfg.loadFileId === 'number' ? 'file ' + cfg.loadFileId : 'slot ' + cfg.loadSlot));
                sc.onSavefileOk(); return;
            }
            if (!onMap()) return;
            if (cfg.enterMap && !st.enterSince && $gameMap.mapId() === cfg.enterMap) st.enterSince = Date.now();
            if (busyMessage()) { pulse('ok'); return; }
            release();
            // The game may move the player off enterMap on its own (an
            // autorun intro); that counts as entering.
            if (!st.entered && st.enterSince && $gameMap.mapId() !== cfg.enterMap) {
                st.entered = true; note('left map ' + cfg.enterMap + ' by game event');
            }
            if (!st.entered && $gameMap.mapId() === cfg.enterMap) {
                if (!st.enterSince) st.enterSince = Date.now();
                if (Date.now() - st.enterSince > 3000 && !$gameMap.isEventRunning() && !$gamePlayer.isMoving()) {
                    var ev = $gameMap.event(cfg.enterEvent);
                    if (ev) { st.entered = true; note('start event ' + cfg.enterEvent + ' on map ' + cfg.enterMap); ev.start(); }
                }
                return;
            }
            if (!st.entered || (cfg.enterMap && $gameMap.mapId() === cfg.enterMap)) return;
            // "settleMs": wait until the game itself stops moving the player
            // (no event running, same map) for that long before warming up,
            // so a save inside a scripted sequence is measured where it ends.
            if (cfg.settleMs) {
                var mid = $gameMap.mapId();
                if ($gameMap.isEventRunning() || $gamePlayer.isTransferring() || st.settleMap !== mid) {
                    if (st.settleMap !== mid && st.settleMap !== undefined) note('settle: now on map ' + mid);
                    st.settleMap = mid; st.settleSince = Date.now(); return;
                }
                if (Date.now() - st.settleSince < cfg.settleMs) return;
            }
            if (!st.mapSince) { st.mapSince = Date.now(); note('on map ' + $gameMap.mapId() + ', warming up'); }
            if (!st.probed && Date.now() - st.mapSince > Math.min(10000, warmupMs / 2)) { st.probed = true; probe(); }
            if (Date.now() - st.mapSince < warmupMs) return;
            if (doWrap) {
                try { install(); } catch (e) { st.done = true; writeAll(e && e.stack || e); return; }
            }
            st.stage = 'scenario'; nextPhase(); return;
        }
        var ph = phases[st.phaseIdx], name = ph[0], len = ph[1], opt = ph[2] || {}, kind = phaseKind(ph);
        if (cur) cur.scenes[sceneName()] = (cur.scenes[sceneName()] || 0) + 1;
        var timeUp = Date.now() - st.phaseAt > len;
        if ((kind === 'menu' || kind === 'menu_full') && timeUp) {
            // Finish on the map: close whatever menu is open first.
            if (!onMap()) { if (started()) { release(); sm.pop(); } return; }
            nextPhase(); return;
        }
        if (kind === 'battle' && timeUp) {
            if (!onMap()) {
                if (sc.constructor === G.Scene_Battle) driveBattle(len, opt);
                return;
            }
            nextPhase(); return;
        }
        if (timeUp) { nextPhase(); return; }
        if (kind === 'idle') {
            if (busyMessage()) pulse('ok'); else release();
            if (doCapture && Date.now() - st.phaseAt >= 1500) requestCapture(name);
        }
        else if (kind === 'walk') driveWalk(opt);
        else if (kind === 'menu') driveMenu();
        else if (kind === 'menu_full') driveMenuFull(opt);
        else if (kind === 'battle') {
            driveBattle(len, opt);
            if (doCapture && sc.constructor === G.Scene_Battle && Date.now() - st.phaseAt >= 2500) requestCapture(name);
        }
        else if (kind === 'transfer') driveTransfer(opt);
        else if (kind === 'verify_roundtrip') {
            if (!st.verifiedRt) {
                st.verifiedRt = true;
                var rt = { jsonEx: null, cheats: null };
                try {
                    if (G.DataManager && G.JsonEx && typeof DataManager.makeSaveContents === 'function') {
                        var t0 = now();
                        var contents = DataManager.makeSaveContents();
                        var sFast = JsonEx.stringify(contents);
                        var t1 = now();
                        var parsed = JsonEx.parse(sFast);
                        var t2 = now();
                        var reStr = JsonEx.stringify(parsed);
                        var t3 = now();
                        var mapOk = !!(parsed && parsed.map && typeof parsed.map.mapId === 'function' && parsed.map.mapId() === $gameMap.mapId());
                        var partyOk = !!(parsed && parsed.party && typeof parsed.party.gold === 'function' && parsed.party.gold() === $gameParty.gold());
                        var playerOk = !!(parsed && parsed.player && typeof parsed.player.x === 'number' && parsed.player.x === $gamePlayer.x);
                        var swOk = !!(parsed && parsed.switches && typeof parsed.switches.value === 'function');
                        rt.jsonEx = {
                            ok: mapOk && partyOk && playerOk && swOk && sFast.length > 100 && reStr.length === sFast.length,
                            bytes: sFast.length, reBytes: reStr.length,
                            stringifyMs: +(t1 - t0).toFixed(2), parseMs: +(t2 - t1).toFixed(2),
                            reStringifyMs: +(t3 - t2).toFixed(2),
                            mapOk: mapOk, partyOk: partyOk, playerOk: playerOk, swOk: swOk
                        };
                    }
                } catch (e) { rt.jsonEx = { ok: false, err: String(e && e.stack || e) }; }
                try {
                    if (G.HardRPGCheats && typeof HardRPGCheats.request === 'function') {
                        var ch = {};
                        var r0 = JSON.parse(HardRPGCheats.request('open', 0));
                        if (r0.page === 'warning') r0 = JSON.parse(HardRPGCheats.request('ok', 2));
                        ch.mainRows = r0.rows ? r0.rows.length : 0;
                        var gBefore = $gameParty.gold();
                        HardRPGCheats.request('set:' + (gBefore + 777), 0);
                        ch.goldOk = ($gameParty.gold() === gBefore + 777);
                        HardRPGCheats.request('set:' + gBefore, 0);
                        // Party -> god mode toggle
                        var rParty = JSON.parse(HardRPGCheats.request('ok', 1));
                        ch.partyRows = rParty.rows ? rParty.rows.length : 0;
                        if ($gameParty.allMembers().length > 0) {
                            var a0 = $gameParty.allMembers()[0];
                            HardRPGCheats.request('ok', 1); // god on
                            var hpBefore = a0.hp;
                            a0.setHp(1);
                            ch.godOk = (a0.hp === a0.mhp && a0.mhp > 0);
                            HardRPGCheats.request('ok', 1); // god off
                            a0.setHp(hpBefore);
                        } else ch.godOk = 'no_party';
                        HardRPGCheats.request('back', 0);
                        // Movement -> walk through walls + speed + no encounters
                        var rMove = JSON.parse(HardRPGCheats.request('ok', 6));
                        HardRPGCheats.request('ok', 0); // through on
                        HardRPGCheats.request('right', 1); // speed = 4
                        HardRPGCheats.request('ok', 2); // noEncounters on
                        ch.throughOk = !!$gamePlayer.isThrough();
                        ch.noEncOk = !$gamePlayer.canEncounter();
                        // Toggle back off cleanly
                        HardRPGCheats.request('ok', 0);
                        HardRPGCheats.request('left', 1);
                        HardRPGCheats.request('ok', 2);
                        HardRPGCheats.request('back', 0);
                        // Rules -> allowSave / allowMenu
                        var rCare = JSON.parse(HardRPGCheats.request('ok', 10));
                        var rRules = (rCare.page === 'careful') ? JSON.parse(HardRPGCheats.request('ok', 2)) : rCare;
                        HardRPGCheats.request('ok', 3); // allowSave on
                        HardRPGCheats.request('ok', 4); // allowMenu on
                        ch.allowSaveOk = !!$gameSystem.isSaveEnabled();
                        ch.allowMenuOk = !!$gameSystem.isMenuEnabled();
                        HardRPGCheats.request('ok', 3);
                        HardRPGCheats.request('ok', 4);
                        HardRPGCheats.request('back', 0);
                        ch.ok = !!(ch.goldOk && (ch.godOk === true || ch.godOk === 'no_party') && ch.throughOk && ch.noEncOk && ch.allowSaveOk && ch.allowMenuOk);
                        rt.cheats = ch;
                    }
                } catch (e) { rt.cheats = { ok: false, err: String(e && e.stack || e) }; }
                note('verify_roundtrip: ' + JSON.stringify(rt));
                nextPhase(); return;
            }
        }
        // Test: "touchBigBitmaps": read a pixel of every big loaded bitmap once
        // in battle, which makes MV create its canvas (the tint-flash path).
        if (cfg.touchBigBitmaps && name === 'battle' && !st.touchedBig &&
            sc.constructor === G.Scene_Battle && Date.now() - st.phaseAt > 3000) {
            st.touchedBig = true;
            var cache = ImageManager._imageCache && ImageManager._imageCache._items, n = 0;
            for (var key in cache) {
                var b = cache[key] && cache[key].bitmap;
                if (!b || !b.isReady() || b.width * b.height < 1000000) continue;
                var px = b.getPixel(b.width >> 1, b.height >> 1), sh = !!(b._image && b.__canvas === b._image.__canvas);
                note('touch ' + b.width + 'x' + b.height + ' ' + key.slice(-40) + ' pixel=' + px + ' shared=' + sh);
                n++;
            }
            note('touched ' + n + ' big bitmaps');
        }
    }

    // ---- slow-frame trace ("traceSlowFrames": true) -------------------------
    // Times every own method of MV's classes and managers from now on; for a
    // frame over 1 s it logs the methods with the most self and total time.
    // Heavy (every call is timed): a diagnostic for loading stalls only.
    if (cfg.traceSlowFrames) (function () {
        var frame = {}, stack = [], classRe = /^(Scene_|Spriteset_|Sprite|Window|Game_|Tilemap|ShaderTilemap|Bitmap|Weather|ToneSprite|TilingSprite|ScreenSprite|Stage|WebAudio|Html5Audio)/;
        var statics = ['DataManager', 'ImageManager', 'AudioManager', 'SceneManager', 'PluginManager', 'Graphics', 'SoundManager', 'BattleManager', 'ConfigManager', 'StorageManager', 'Utils', 'JsonEx'];
        var wrapped = 0;
        function wrapFn(obj, key, label) {
            var d = Object.getOwnPropertyDescriptor(obj, key);
            if (!d || typeof d.value !== 'function' || !d.writable || d.value.__sft || key === 'constructor') return;
            var f = d.value;
            var w = function () {
                var rec = {child: 0}, t0 = now();
                stack.push(rec);
                try { return f.apply(this, arguments); }
                finally {
                    stack.pop();
                    var el = now() - t0, s = frame[label] || (frame[label] = {self: 0, total: 0, n: 0});
                    s.total += el; s.self += el - rec.child; s.n++;
                    if (stack.length) stack[stack.length - 1].child += el;
                }
            };
            w.__sft = true;
            for (var k in f) if (Object.prototype.hasOwnProperty.call(f, k)) w[k] = f[k];
            if (f.prototype) w.prototype = f.prototype;
            obj[key] = w;
            wrapped++;
        }
        Object.getOwnPropertyNames(G).forEach(function (name) {
            if (!classRe.test(name)) return;
            var C = G[name];
            if (typeof C !== 'function' || !C.prototype) return;
            Object.getOwnPropertyNames(C.prototype).forEach(function (k) { wrapFn(C.prototype, k, name + '.' + k); });
        });
        statics.forEach(function (name) {
            var O = G[name];
            if (O) Object.getOwnPropertyNames(O).forEach(function (k) {
                if (k !== 'updateMain') wrapFn(O, k, name + '.' + k);
            });
        });
        var um = sm.updateMain, count = 0;
        sm.updateMain = function () {
            var t0 = now();
            frame = {};
            try { return um.apply(this, arguments); }
            finally {
                var el = now() - t0;
                if (el > 1000 && count++ < 40) {
                    var rows = Object.keys(frame).map(function (k) { return [k, frame[k]]; });
                    var top = function (key, n) {
                        return rows.slice().sort(function (a, b) { return b[1][key] - a[1][key]; }).slice(0, n)
                            .map(function (r) { return r[0] + '=' + r[1][key].toFixed(0) + '/' + r[1].n; }).join(' ');
                    };
                    console.log('[slow-frame] ' + el.toFixed(0) + ' ms scene=' + sceneName() + ' self: ' + top('self', 12));
                    console.log('[slow-frame] total: ' + top('total', 10));
                }
            }
        };
        note('slow-frame trace on: ' + wrapped + ' methods');
    })();

    // ---- hooks (installed before any wrapping, so they are never timed) -----
    var stockUpdateMain = sm.updateMain, stockUpdateScene = sm.updateScene, stockRender = sm.renderScene;
    sm.updateMain = function () {
        // One error stops the driver: note() rewrites the progress file, so a
        // per-tick error made every frame slower than the last.
        try { drive(); } catch (e) { st.done = true; release(); note('driver error, driver stopped: ' + (e && e.stack || e)); }
        return stockUpdateMain.apply(this, arguments);
    };
    sm.updateScene = function () {
        if (!cur) return stockUpdateScene.apply(this, arguments);
        var t0 = now();
        try { return stockUpdateScene.apply(this, arguments); }
        finally { var el = now() - t0; if (cur) { cur.updates++; cur.updateMs += el; if (el > cur.maxUpdateMs) cur.maxUpdateMs = el; } }
    };
    function recordRenderedFrame() {
        if (!cur) return;
        cur.frames++;
        var rt = now();
        if (cur.lastRenderAt > 0) {
            cur.dts.push(rt - cur.lastRenderAt);
            if (typeof G.__hrpgLastFrameUs === 'function') {
                var hwUs = G.__hrpgLastFrameUs();
                if (hwUs > 0) cur.hwDts.push(hwUs / 1000.0);
            }
        }
        cur.lastRenderAt = rt;
    }
    function flushPendingCapture() {
        if (!pendingCapture) return;
        var tag = pendingCapture;
        pendingCapture = null;
        try {
            G.__hrpgCaptureFrame(tag);
            note('captured ' + tag);
        } catch (e) {
            note('capture error ' + tag + ': ' + e);
        }
        if (cur) cur.lastRenderAt = 0; // exclude capture I/O from next dt
    }
    if (typeof stockRender === 'function') {
        sm.renderScene = function () {
            recordRenderedFrame();
            var r = stockRender.apply(this, arguments);
            if (pendingCapture) flushPendingCapture();
            return r;
        };
        sm.renderScene.__profWrapped = true;
    } else if (G.Graphics && typeof Graphics._onTick === 'function') {
        var stockOnTick = Graphics._onTick;
        Graphics._onTick = function () {
            var r = stockOnTick.apply(this, arguments);
            if (Graphics._canRender && Graphics._canRender()) {
                recordRenderedFrame();
                if (pendingCapture) flushPendingCapture();
            }
            return r;
        };
        Graphics._onTick.__profWrapped = true;
    }
    // Our hooks must not be wrapped (they would time themselves).
    sm.updateMain.__profWrapped = sm.updateScene.__profWrapped = true;
    note('armed: ' + JSON.stringify(cfg));
})(this);
