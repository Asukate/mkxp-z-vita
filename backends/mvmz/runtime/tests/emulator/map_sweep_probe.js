/* Test-fixture only. Append after plugins.js; no production installation. */
(function () {
    const fs = require('fs');
    const root = 'ux0:/data/';
    let seed = null, current = null, tick = 0, frame = 0, last = 0;
    function snapshot() {
        const s = SceneManager._scene, p = globalThis.$gamePlayer;
        return {tick: ++tick, frame: frame, seq: current ? current.seq : 0,
            phase: current ? current.phase : 'idle', loaded: current ? !!current.loaded : false, error: current ? current.error : null,
            scene: s ? s.constructor.name : 'none', map: globalThis.$gameMap ? $gameMap.mapId() : 0,
            x: p ? p.x : 0, y: p ? p.y : 0, transferring: !!(p && p.isTransferring()),
            brightness: globalThis.$gameScreen ? $gameScreen.brightness() : null,
            canMove: !!(p && p.canMove()),
            events: globalThis.$gameMap ? $gameMap.events().length : 0,
            ready: !!(s && s instanceof Scene_Map && s._started && !s.isFading()),
            seen: current ? current.seen : false, dwellFrames: current ? current.dwellFrames : 0,
            elapsed: current && current.entered ? (Date.now() - current.entered) / 1000 : 0,
            text: globalThis.$gameMessage ? $gameMessage._texts.join('\n').slice(0, 512) : '',
            interpreter: globalThis.$gameMap && $gameMap._interpreter ? {
                event: $gameMap._interpreter._eventId, index: $gameMap._interpreter._index,
                wait: $gameMap._interpreter._waitMode} : null};
    }
    function request(c) {
        if (!Number.isInteger(c.seq) || c.seq <= (current ? current.seq : 0)) return;
        current = {seq: c.seq, phase: 'loading', seen: false, dwellFrames: 0, error: null};
        try {
            if (!Number.isInteger(c.map) || !$dataMapInfos[c.map] ||
                !Number.isInteger(c.x) || !Number.isInteger(c.y) || c.x < 0 || c.y < 0 ||
                !Number.isFinite(c.dwell) || c.dwell < 1 || c.dwell > 60) throw new Error('Invalid map request');
            if (!seed) seed = JsonEx.stringify(DataManager.makeSaveContents());
            current.map = c.map; current.x = c.x; current.y = c.y; current.dwell = c.dwell;
            // Do not replace $gameMap while the old Scene_Map can still update.
            // It owns events whose event() lookup uses the global $dataMap.
            const departing = SceneManager._scene;
            SceneManager.goto(Scene_MapSweep);
            // The measured dwell has ended. A pending encounter effect only
            // decrements while Scene_Battle is next; replacing it would hold
            // the old scene busy forever. Permit this test boundary to unload.
            if (departing) departing.isBusy = function () { return false; };
        } catch (e) { current.phase = 'error'; current.error = (String(e) + '\n' + String(e.stack || '')).slice(0, 2048); }
    }
    function Scene_MapSweep() { this.initialize.apply(this, arguments); }
    Scene_MapSweep.prototype = Object.create(Scene_Base.prototype);
    Scene_MapSweep.prototype.constructor = Scene_MapSweep;
    Scene_MapSweep.prototype.start = function () {
        Scene_Base.prototype.start.call(this);
        try {
            AudioManager.stopAll();
            DataManager.extractSaveContents(JsonEx.parse(seed));
            $gameMessage.clear();
            $gamePlayer.reserveTransfer(current.map, current.x, current.y, 2, 0);
            $gamePlayer.requestMapReload();
            SceneManager.goto(Scene_Map);
        } catch (e) {
            current.phase = 'error'; current.error = (String(e) + '\n' + String(e.stack || '')).slice(0, 2048);
        }
    };
    const setupMap = Game_Map.prototype.setup;
    Game_Map.prototype.setup = function (mapId) {
        const value = setupMap.apply(this, arguments);
        if (current && current.map === mapId) current.loaded = true;
        return value;
    };
    const catchException = SceneManager.catchException;
    SceneManager.catchException = function (error) {
        if (current) {
            current.phase = 'engine-error';
            current.error = (String(error) + '\n' + String(error.stack || '')).slice(0, 4096);
            try {
                fs.writeFileSync(root + 'map_error.json', JSON.stringify(snapshot()));
                fs.writeFileSync(root + 'map_state.json', JSON.stringify(snapshot()));
            } catch (_) {}
        }
        return catchException.apply(this, arguments);
    };
    const original = SceneManager.updateMain;
    SceneManager.updateMain = function () {
        // Let engine exceptions reach its normal handler; host watchdog retains the active request.
        const value = original.apply(this, arguments); frame++;
        if (current && ['loading', 'dwelling', 'departing'].includes(current.phase)) {
            const s = this._scene;
            const settled = s && s._started && !s.isFading() &&
                !this.isSceneChanging() && !$gamePlayer.isTransferring();
            if (settled && s instanceof Scene_Map && $gameMap.mapId() === current.map) {
                if (!current.seen && !s.isFading()) {
                    current.seen = true; current.entered = Date.now(); current.phase = 'dwelling';
                    if (!$gameMap.isValid($gamePlayer.x, $gamePlayer.y)) {
                        current.phase = 'error'; current.error = 'Landing coordinate outside map';
                    }
                }
                if (current.phase === 'dwelling') current.dwellFrames++;
                if (current.phase === 'departing') current.phase = 'dwelling';
            } else if (settled && current.loaded &&
                (!(s instanceof Scene_Map) || $gameMap.mapId() !== current.map)) {
                current.phase = 'redirected';
            } else if (current.seen) {
                // A reserved transfer is not yet a settled destination. Do not
                // issue the next test while its map/window objects are loading.
                current.phase = 'departing';
            }
            if (current.phase === 'dwelling' && current.dwellFrames >= 60 &&
                Date.now() - current.entered >= current.dwell * 1000) current.phase = 'complete';
        }
        if (Date.now() - last >= 250) {
            last = Date.now();
            try {
                if (fs.existsSync(root + 'map_request.json')) {
                    const c = JSON.parse(fs.readFileSync(root + 'map_request.json', 'utf8'));
                    fs.unlinkSync(root + 'map_request.json'); request(c);
                }
                fs.writeFileSync(root + 'map_state.json', JSON.stringify(snapshot()));
            } catch (e) {
                if (current) {current.phase = 'error'; current.error = String(e).slice(0, 2048);}
            }
        }
        return value;
    };
})();
