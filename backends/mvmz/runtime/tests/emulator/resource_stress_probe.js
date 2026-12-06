/* Opt-in isolated MV/MZ fixture: persistence, battle abort/return and transfers.
 * Forced battle setup/abort and transfers are renderer tests, not gameplay wins.
 * Set __vitaResourceStressConfig before loading; never ship with a game.
 */
(function () {
    'use strict';
    const config = globalThis.__vitaResourceStressConfig;
    if (!config || config.enabled !== true) return;
    const fs = require('fs');
    if (!config.output || config.saveId < 90 || config.saveId > 999 ||
        config.cycles < 1 || config.cycles > 8 || (config.maps || []).length > 8)
        throw Error('Invalid isolated resource-stress configuration');
    const start = Date.now(), deadline = config.deadlineMs || 900000;
    if (deadline < 1000 || deadline > 1800000) throw Error('Invalid stress deadline');
    let phase = 'opening', phaseAt = start, frame = 0, phaseFrame = 0;
    let cycle = 0, mapIndex = 0, held = null, error = null, terminal = false;
    let expected = null, battleSeen = false, battleEnded = null, holdAt = 0;
    let lastWrite = 0;
    let inputs = 0;
    const checks = [], events = [], mapResults = [];
    function name() { return SceneManager._scene ? SceneManager._scene.constructor.name : 'none'; }
    function ready() {
        const s = SceneManager._scene;
        return !!(s && (s.isStarted ? s.isStarted() : SceneManager._sceneStarted) &&
            !(s.isFading ? s.isFading() : s._fadeDuration > 0) && !SceneManager.isSceneChanging());
    }
    function snap() {
        return {map: $gameMap.mapId(), x: $gamePlayer.x, y: $gamePlayer.y,
            gold: $gameParty.gold(), items: $gameParty._items,
            weapons: $gameParty._weapons, armors: $gameParty._armors,
            actors: $gameParty.members().map(a => ({id: a.actorId(), hp: a.hp, mp: a.mp,
                level: a.level, states: a._states.slice()}))};
    }
    function write() {
        lastWrite = Date.now();
        const state = {status: terminal ? (error ? 'failed' : 'complete-held-menu') : 'running',
            phase, cycle, plannedCycles: config.cycles, mapIndex, frame,
            elapsedMs: lastWrite - start, phaseMs: lastWrite - phaseAt, error,
            checks, events, mapResults, inputs, scene: name(), ready: ready(),
            map: globalThis.$gameMap ? $gameMap.mapId() : 0,
            player: globalThis.$gamePlayer ? {x: $gamePlayer.x, y: $gamePlayer.y} : null};
        globalThis.__vitaResourceStressState = state;
        fs.writeFileSync(config.output, JSON.stringify(state));
    }
    function enter(next, detail) {
        if (events.length >= 128) throw Error('Stress event budget');
        events.push({phase: next, cycle, frame, elapsedMs: Date.now() - start, detail: detail || null});
        phase = next; phaseAt = Date.now(); phaseFrame = frame; write();
    }
    function fail(e) {
        if (terminal) return;
        error = String(e) + (e && e.stack ? '\n' + String(e.stack) : '');
        terminal = true; phase = 'failed';
        if (held !== null) { Input._onKeyUp({keyCode: held}); held = null; }
        write();
    }
    function check(ok, label) {
        if (!ok) throw Error(label);
        if (checks.length >= 128) throw Error('Stress assertion budget');
        checks.push({cycle, label});
    }
    function key(code) {
        if (++inputs > 64) throw Error('Stress input budget');
        Input._onKeyDown({keyCode: code, preventDefault: function () {}}); held = code;
    }
    function loadCheckpoint() {
        // Dispose the current map while its original game data is still live.
        // Loading into an active map lets termination hooks observe a mixture
        // of old sprites and the newly deserialized map/plugin state.
        enter('enter-load-scene');
        SceneManager.goto(Scene_Load);
    }
    function performLoadCheckpoint() {
        enter('loading-checkpoint');
        const loadScene = SceneManager._scene;
        Promise.resolve(DataManager.loadGame(config.saveId)).then(value => {
            if (terminal) return;
            check(value !== false, 'load completed');
            check(JSON.stringify(snap()) === expected, 'checkpoint restores map, position, party and inventory');
            loadScene.onLoadSuccess(); enter('loaded-map');
        }).catch(fail);
    }
    function saveCheckpoint() {
        expected = JSON.stringify(snap());
        $gameSystem.onBeforeSave(); enter('saving-checkpoint');
        Promise.resolve(DataManager.saveGame(config.saveId)).then(value => {
            if (terminal) return;
            check(value !== false, 'save completed');
            $gameParty.gainGold($gameParty.gold() ? -1 : 1);
            check(JSON.stringify(snap()) !== expected, 'transient gold change made');
            loadCheckpoint();
        }).catch(fail);
    }
    function nextMap() {
        const maps = config.maps || [];
        if (mapIndex >= maps.length) { loadCheckpoint(); enterAfterLoad = 'finish'; return; }
        const m = maps[mapIndex];
        enter('map-transfer', {map: m.map, x: m.x, y: m.y});
        $gamePlayer.reserveTransfer(m.map, m.x, m.y, 2, 0);
    }
    let enterAfterLoad = 'battle';
    const endBattle = BattleManager.endBattle;
    BattleManager.endBattle = function (result) {
        if (!terminal && (phase === 'battle-entry' || phase === 'battle-hold' || phase === 'battle-return'))
            battleEnded = result;
        return endBattle.apply(this, arguments);
    };
    const catchException = SceneManager.catchException;
    SceneManager.catchException = function (e) { fail(e); return catchException.apply(this, arguments); };
    function step() {
        if (terminal) return;
        if (globalThis.__vitaStressOpeningError) throw Error(globalThis.__vitaStressOpeningError);
        if (Date.now() - start > deadline || frame > 54000) throw Error('Stress total deadline');
        if (phase !== 'opening' && Date.now() - phaseAt > (config.phaseDeadlineMs || 180000))
            throw Error('Stress phase deadline: ' + phase);
        if (name() === 'Scene_Gameover' && phase !== 'opening') throw Error('Unexpected game over');
        if (phase === 'opening') {
            if (!globalThis.__vitaStressOpeningReady) return;
            check(name() === 'Scene_Menu' && ready(), 'ordinary opening reached held menu');
            enter('exit-opening-menu'); key(27); return;
        }
        if (phase === 'exit-opening-menu' && name() === 'Scene_Map' && ready()) { saveCheckpoint(); return; }
        if (phase === 'enter-load-scene' && name() === 'Scene_Load' && ready()) {
            performLoadCheckpoint(); return;
        }
        if (phase === 'loaded-map' && name() === 'Scene_Map' && ready()) {
            if (enterAfterLoad === 'finish') { enter('final-menu'); key(27); return; }
            if (cycle >= config.cycles) { nextMap(); return; }
            check(!!($dataTroops[config.troopId] && $dataTroops[config.troopId].members.length), 'configured troop exists');
            battleSeen = false; battleEnded = null;
            enter('battle-entry', {troop: config.troopId});
            BattleManager.setup(config.troopId, true, true); SceneManager.push(Scene_Battle); return;
        }
        if (phase === 'battle-entry' && name() === 'Scene_Battle' && ready()) {
            battleSeen = true; holdAt = Date.now(); enter('battle-hold'); return;
        }
        if (phase === 'battle-hold') {
            if (name() !== 'Scene_Battle') throw Error('Battle left during render dwell');
            // Keep the first battle stationary long enough for a hardware capture.
            const dwell = cycle === 0 ? (config.firstBattleHoldMs || 5000) : (config.battleHoldMs || 2000);
            if (Date.now() - holdAt >= dwell && frame - phaseFrame >= 8) {
                enter('battle-return'); BattleManager.abort();
            }
            return;
        }
        if (phase === 'battle-return' && name() === 'Scene_Map' && ready()) {
            check(battleSeen && battleEnded !== null, 'rendered battle abort returns to map');
            cycle++; enterAfterLoad = 'battle'; loadCheckpoint(); return;
        }
        if (phase === 'battle-return' && name() === 'Scene_Battle') {
            const message = SceneManager._scene._messageWindow;
            if (message && message.pause) {
                if ($gameMessage.choices().length) throw Error('Battle abort blocked by a choice');
                key(13);
            }
            return;
        }
        if (phase === 'map-transfer' && name() === 'Scene_Map' && ready() && !$gamePlayer.isTransferring()) {
            const m = config.maps[mapIndex];
            check($gameMap.mapId() === m.map, 'transfer arrives on requested map');
            enter('map-dwell', {map: m.map}); return;
        }
        if (phase === 'map-dwell') {
            const m = config.maps[mapIndex];
            if (name() !== 'Scene_Map' || $gameMap.mapId() !== m.map)
                throw Error('Map redirected during render dwell');
            if (Date.now() - phaseAt >= (config.mapHoldMs || 3000) && frame - phaseFrame >= 8) {
                mapResults.push({map: m.map, frames: frame - phaseFrame, elapsedMs: Date.now() - phaseAt});
                mapIndex++; nextMap();
            }
            return;
        }
        if (phase === 'final-menu' && name() === 'Scene_Menu' && ready()) {
            terminal = true; enter('complete'); return;
        }
    }
    const update = SceneManager.updateMain;
    SceneManager.updateMain = function () {
        const result = update.apply(this, arguments); frame++;
        if (held !== null) { Input._onKeyUp({keyCode: held}); held = null; }
        else { try { step(); } catch (e) { fail(e); } }
        // Bounded state replaces itself; no per-frame trace or heap walk.
        if (!terminal && Date.now() - lastWrite >= 2000) write();
        return result;
    };
})();
