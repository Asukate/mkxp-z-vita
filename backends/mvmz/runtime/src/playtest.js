// Packaged MV playtest driver. Native boot loads this only when
// ux0:/data/runtime_playtest.flag is enabled. No game assets or saves are edited.
(function (G) {
    'use strict';
    var sm = G.SceneManager, input = G.Input;
    if (!sm || !input || typeof sm.updateInputData !== 'function' ||
        typeof sm.updateScene !== 'function') {
        console.log('[playtest] FAIL missing MV update hooks');
        G.__vitaPlaytestDone = true;
        return;
    }
    var keys = ['left', 'right', 'up', 'down', 'escape', 'ok'];
    var dirs = [{key:'left', d:4}, {key:'right', d:6},
                {key:'up', d:8}, {key:'down', d:2}];
    var phase = 'title', started = Date.now(), mapStart = null, lastBeat = 0;
    var step = 0, movement = null, menus = 0, menuPulse = false;
    var interact = null, interacted = false, interactionChecked = false;
    var updates = 0, inputUpdates = 0, sceneMs = 0, maxSceneMs = 0;
    var directions = {}, failed = [], origin = null, startGraphics = 0;
    var activeKey = null, pulseUp = false, done = false;
    var lastGameTick = now(), monitorBeat = 0;
    var result = {version:2, startedAt:started, saveSlot:1, durationMs:60000};
    function now() { return Date.now(); }
    function sceneName() {
        var sc = sm._scene;
        return sc && sc.constructor ? sc.constructor.name : 'none';
    }
    function pos() {
        var p = G.$gamePlayer, m = G.$gameMap;
        return p && m ? {map:m.mapId(), x:p.x, y:p.y} : null;
    }
    function log(event, data) {
        console.log('[playtest] ' + event + ' ' + JSON.stringify(data || {}));
    }
    function release() {
        keys.forEach(function(k) { input._currentState[k] = false; });
        activeKey = null;
    }
    function hold(key) { input._currentState[key] = true; activeKey = key; }
    // Leave an actual Input.update with key up between pulses, regardless of
    // native frame rate. No isTriggered/isRepeated overrides consume events.
    function pulse(key) {
        if (pulseUp) { pulseUp = false; return; }
        hold(key); pulseUp = true;
    }
    function ready() {
        return sm._scene && sm.isCurrentSceneStarted() &&
               (!sm.isSceneChanging || !sm.isSceneChanging());
    }
    function windowReady(w) {
        return w && w.active && (typeof w.isOpen !== 'function' || w.isOpen());
    }
    function busy() { return G.$gameMessage && G.$gameMessage.isBusy(); }
    function movable() {
        return ready() && sceneName() === 'Scene_Map' && G.$gamePlayer &&
            G.$gamePlayer.canMove() && !G.$gamePlayer.isMoving() && !busy();
    }
    function finish(reason) {
        if (done) return;
        done = true; release();
        result.finishedAt = now();
        result.reason = reason;
        result.elapsedMs = mapStart === null ? 0 : now() - mapStart;
        result.loadMs = mapStart === null ? now() - started : mapStart - started;
        result.directions = directions;
        result.menuCycles = menus;
        result.interaction = interacted ? 'text-observed' :
            (interact ? 'attempted-no-text' : 'no-nearby-text-event');
        result.gameUpdates = updates;
        result.inputUpdates = inputUpdates;
        result.graphicsFrames = G.Graphics ? G.Graphics.frameCount - startGraphics : 0;
        result.gameUpdatesPerSecond = result.elapsedMs ? updates * 1000 / result.elapsedMs : 0;
        result.sceneUpdateMeanMs = updates ? sceneMs / updates : 0;
        result.sceneUpdateMaxMs = maxSceneMs;
        result.origin = origin; result.end = pos(); result.failures = failed;
        result.pass = reason === 'one-minute-complete' &&
            dirs.every(function(d) { return directions[d.key] === true; }) &&
            menus >= 3 && (!interact || interacted) && failed.length === 0;
        log('RESULT', result);
        try {
            var fs = require('fs');
            fs.writeFileSync('ux0:/data/runtime_playtest_result.json', JSON.stringify(result));
        } catch (e) { log('result-write-error', {error:String(e)}); }
        G.__vitaPlaytestDone = true;
    }
    function startMove(dir, purpose) {
        movement = {dir:dir, from:pos(), at:now(), purpose:purpose};
        hold(dir.key);
    }
    function driveMove() {
        var p = G.$gamePlayer, to = pos(), mv = movement;
        if (!p || !to || to.map !== mv.from.map) {
            failed.push('unexpected-map-transfer'); finish('route-failed'); return;
        }
        if (to.x !== mv.from.x || to.y !== mv.from.y) {
            if (!p.isMoving()) {
                log('movement', {direction:mv.dir.key, from:mv.from, to:to,
                    elapsedMs:now()-mv.at, purpose:mv.purpose});
                if (mv.purpose === 'required') directions[mv.dir.key] = true;
                movement = null;
                if (mv.purpose === 'required' || mv.purpose === 'walk') step++;
                else if (mv.purpose === 'interact-path') interact.path.shift();
            }
            return; // Release as soon as a tile transition starts.
        }
        if (now() - mv.at > 3500) {
            log('movement-blocked', {direction:mv.dir.key, at:to, purpose:mv.purpose});
            if (mv.purpose === 'required') directions[mv.dir.key] = false;
            movement = null;
            if (mv.purpose === 'required' || mv.purpose === 'walk') step++;
            else { interact.path = []; interact.blocked = true; }
            return;
        }
        if (p.canMove() && !busy()) hold(mv.dir.key);
    }
    // Find an action-button event with text within four normal movement steps.
    // Passability comes from the game. Do not teleport or start events directly,
    // cross touch-event tiles, select dialogue choices, or invoke save methods.
    function nearbyTextEvent() {
        var p = G.$gamePlayer, m = G.$gameMap, q = [{x:p.x,y:p.y,path:[]}];
        var seen = {}; seen[p.x+','+p.y] = true;
        var events = m.events().filter(function(e) {
            return e && !e._erased && e.isTriggerIn([0]) && e.list() &&
                e.list().some(function(c) { return c.code === 101; });
        });
        for (var i=0; i<q.length; i++) {
            var at = q[i];
            for (var j=0; j<dirs.length; j++) {
                var d = dirs[j], x = m.roundXWithDirection(at.x,d.d);
                var y = m.roundYWithDirection(at.y,d.d);
                var e = events.filter(function(ev) {
                    return ev.x === x && ev.y === y && ev.isNormalPriority();
                })[0];
                if (e) return {event:e.eventId(), path:at.path, face:d,
                    at:{x:at.x,y:at.y}, started:null};
                if (at.path.length >= 4 || seen[x+','+y] || !p.canPass(at.x,at.y,d.d)) continue;
                if (m.eventsXy(x,y).some(function(ev) { return ev.isTriggerIn([1,2]); })) continue;
                seen[x+','+y] = true;
                q.push({x:x,y:y,path:at.path.concat([d])});
            }
        }
        return null;
    }
    function tick() {
        if (done) return;
        lastGameTick = now(); release(); inputUpdates++;
        if (now() - started > 290000 && mapStart === null) { finish('load-timeout'); return; }
        var sc = sm._scene, name = sceneName(), elapsed = mapStart === null ? 0 : now()-mapStart;
        if (mapStart !== null && now() - lastBeat >= 5000) {
            log('heartbeat', {elapsedMs:elapsed, phase:phase, scene:name,
                position:pos(), gameUpdates:updates, inputUpdates:inputUpdates,
                graphicsFrames:G.Graphics.frameCount-startGraphics});
            lastBeat = now();
        }
        if (mapStart !== null && elapsed >= 60000) { finish('one-minute-complete'); return; }
        if (phase === 'title') {
            if (name !== 'Scene_Title' || !ready() || !windowReady(sc._commandWindow)) return;
            var w = sc._commandWindow, index = w.findSymbol('continue');
            if (index < 0 || !w.isCommandEnabled(index)) {
                failed.push('Continue-disabled'); finish('route-failed'); return;
            }
            w.select(index); phase = 'load'; log('continue', {scene:name}); w.processOk();
            return;
        }
        if (phase === 'load') {
            if (name !== 'Scene_Load' || !ready() || !windowReady(sc._listWindow)) return;
            // Some games prepend autosaves. Resolve File 1 through the scene's
            // own slot mapping rather than assuming list index zero means 1.
            var list = sc._listWindow, selected = false;
            for (var i=0; i<list.maxItems(); i++) {
                list.select(i);
                if (sc.savefileId() === 1) { selected = true; break; }
            }
            if (!selected) { failed.push('File1-not-listed'); finish('route-failed'); return; }
            phase = 'wait-map'; log('load-file-1', {scene:name, index:list.index(), savefileId:sc.savefileId()});
            list.processOk();
            return;
        }
        if (phase === 'wait-map') {
            if (!movable()) return;
            mapStart = lastBeat = now(); origin = pos(); startGraphics = G.Graphics.frameCount;
            updates = inputUpdates = sceneMs = maxSceneMs = 0;
            phase = 'directions'; log('in-game', {position:origin, graphicsFrame:startGraphics});
        }
        if (movement) { driveMove(); return; }
        if (phase === 'directions') {
            if (!movable()) return;
            if (step < dirs.length) { startMove(dirs[step], 'required'); return; }
            phase = 'menus'; menuPulse = false;
        }
        if (phase === 'menus') {
            if (name === 'Scene_Map' && movable()) {
                if (menuPulse) {
                    menus++; menuPulse = false; log('menu-closed', {cycle:menus});
                    if (menus >= 3) { phase = 'interaction'; return; }
                }
                pulse('escape');
            } else if (name === 'Scene_Menu' && ready() && windowReady(sc._commandWindow)) {
                if (!menuPulse) { log('menu-opened', {cycle:menus+1}); menuPulse = true; }
                pulse('escape');
            }
            return;
        }
        if (phase === 'interaction') {
            if (!interactionChecked && movable()) {
                interactionChecked = true; interact = nearbyTextEvent();
                log('interaction-target', interact || {available:false});
                if (!interact) { phase = 'walk'; step = 0; return; }
            }
            if (!interact) return;
            if (interact.path.length && movable()) { startMove(interact.path[0], 'interact-path'); return; }
            if (interact.blocked) { phase = 'walk'; step = 0; return; }
            if (!interact.started && movable()) {
                // Facing changes are ordinary character input semantics; no event.start().
                G.$gamePlayer.setDirection(interact.face.d);
                interact.started = now(); pulse('ok'); log('interaction-pressed', {event:interact.event});
            }
            if (busy()) {
                if (G.$gameMessage.hasText() && !interacted) {
                    interacted = true; log('interaction-text', {event:interact.event,
                        characters:G.$gameMessage.allText().length});
                }
                if (G.$gameMessage.isChoice()) {
                    failed.push('interaction-choice-requires-user'); finish('route-failed'); return;
                }
                if (sc._messageWindow && sc._messageWindow.pause) pulse('ok');
            } else if (interact.started && (interacted || now()-interact.started > 5000) && movable()) {
                log('interaction-finished', {textObserved:interacted}); phase = 'walk'; step = 0;
            }
            return;
        }
        if (phase === 'walk' && movable()) startMove(dirs[step % dirs.length], 'walk');
    }
    var originalInput = sm.updateInputData, originalScene = sm.updateScene;
    sm.updateInputData = function() {
        try { tick(); } catch(e) {
            failed.push(String(e)); log('driver-error', {error:String(e),stack:e.stack});
            finish('driver-error');
        }
        return originalInput.apply(this, arguments);
    };
    sm.updateScene = function() {
        var measuring = mapStart !== null && !done;
        var at = measuring ? G.performance.now() : 0;
        var ret = originalScene.apply(this, arguments);
        if (measuring) {
            var ms = G.performance.now()-at;
            updates++; sceneMs += ms; maxSceneMs = Math.max(maxSceneMs,ms);
        }
        return ret;
    };
    // Independent rAF only observes liveness; all driving remains in MV input
    // updates. A stopped engine otherwise prevents its own hook from reporting.
    var originalCatch = sm.catchException, originalStop = sm.stop;
    if (typeof originalCatch === 'function') sm.catchException = function(e) {
        log('engine-exception', {error:String(e), stack:e && e.stack});
        failed.push('engine-exception: '+String(e));
        return originalCatch.apply(this, arguments);
    };
    if (typeof originalStop === 'function') sm.stop = function() {
        log('engine-stop', {stack:(new Error('SceneManager.stop')).stack});
        return originalStop.apply(this, arguments);
    };
    function monitor() {
        if (done) return;
        if (now()-monitorBeat >= 5000) {
            monitorBeat = now();
            var sc = sm._scene, w = sc && (sc._listWindow || sc._commandWindow);
            var pending = [], items = G.ImageManager && G.ImageManager._imageCache && G.ImageManager._imageCache._items;
            if (items) Object.keys(items).forEach(function(k) {
                var b = items[k] && items[k].bitmap;
                if (b && !b.isReady()) pending.push({url:b._url,state:b._loadingState});
            });
            log('liveness', {phase:phase, scene:sceneName(), stopped:sm._stopped,
                sceneStarted:sm._sceneStarted, sceneActive:sc && sc._active,
                nextScene:sm._nextScene && sm._nextScene.constructor.name,
                lastGameTickMs:now()-lastGameTick, inputUpdates:inputUpdates,
                graphicsFrame:G.Graphics && G.Graphics.frameCount,
                window:w && {active:w.active,visible:w.visible,openness:w.openness,
                    index:typeof w.index==='function' ? w.index() : null},
                pendingImages:pending.slice(0,12)});
        }
        if (now()-lastGameTick > 15000) {
            failed.push('engine-update-stalled'); finish('engine-update-stalled'); return;
        }
        G.requestAnimationFrame(monitor);
    }
    G.requestAnimationFrame(monitor);
    log('armed', {driver:'MV updateInputData', saveSlot:1, durationMs:60000,
        menuCycles:3, logging:'unchanged', writesSaves:false});
})(typeof globalThis !== 'undefined' ? globalThis : this);
