'use strict';
const fs = require('node:fs'), vm = require('node:vm'), assert = require('node:assert/strict');
const source = fs.readFileSync(__dirname + '/resource_stress_probe.js', 'utf8');

async function run(mode, fault) {
    let clock = 0, output, stored, transfer = null, pending = null, gold = 25, aborting = false;
    const keys = new Set(), transitions = [];
    class Scene_Map {}
    class Scene_Menu {}
    class Scene_Battle {}
    class Scene_Load { onLoadSuccess() { sm.goto(Scene_Map); } }
    function scene(Type) {
        const s = new Type(); s.isStarted = () => true; s.isFading = () => false;
        if (Type === Scene_Battle) s._messageWindow = {pause: true};
        return s;
    }
    const player = {x: 3, y: 4, isTransferring: () => !!transfer,
        reserveTransfer: (map, x, y) => { transfer = {map, x, y}; }};
    const map = {_id: 7, mapId() { return this._id; }};
    const actor = {actorId: () => 1, hp: 80, mp: 20, level: 2, _states: []};
    const party = {_items: {1: 2}, _weapons: {}, _armors: {}, gold: () => gold,
        gainGold: delta => { gold += delta; }, members: () => [actor]};
    const sm = {_scene: scene(Scene_Menu), isSceneChanging: () => false,
        goto: Type => { pending = Type; }, push: Type => { pending = Type; }, catchException: () => {},
        updateMain() {
            if (pending) { this._scene = scene(pending); pending = null; transitions.push(this._scene.constructor.name); }
            if (keys.has(27)) { this._scene = scene(this._scene instanceof Scene_Menu ? Scene_Map : Scene_Menu); }
            if (keys.has(13) && this._scene._messageWindow) this._scene._messageWindow.pause = false;
            if (aborting && !this._scene._messageWindow.pause) {
                aborting = false; bm.endBattle(1); pending = Scene_Map;
            }
            if (transfer) { map._id = transfer.map; player.x = transfer.x; player.y = transfer.y; transfer = null; }
        }};
    const result = value => mode === 'promise' ? Promise.resolve(value) : value;
    const dm = {
        saveGame(id) {
            assert.equal(id, 91); stored = {map: map._id, x: player.x, y: player.y, gold};
            if (fault === 'save-reject') return Promise.reject(Error('disk full'));
            return result(fault !== 'save-false');
        },
        loadGame() {
            assert.ok(sm._scene instanceof Scene_Load, 'map teardown precedes replacement of game data');
            map._id = stored.map; player.x = stored.x; player.y = stored.y;
            if (fault !== 'bad-load') gold = stored.gold;
            return result(true);
        }};
    const bm = {setup: () => {}, endBattle: () => {}, abort() { aborting = true; }};
    const context = vm.createContext({console, Promise, Date: {now: () => clock},
        SceneManager: sm, Scene_Map, Scene_Battle, Scene_Menu, Scene_Load, BattleManager: bm, DataManager: dm,
        $gameMap: map, $gamePlayer: player, $gameParty: party,
        $gameSystem: {onBeforeSave() {}, onAfterLoad() {}}, $dataTroops: [null, {members: [1]}],
        $gameMessage: {choices: () => fault === 'battle-choice' ? ['Yes', 'No'] : []},
        Input: {_onKeyDown: e => keys.add(e.keyCode), _onKeyUp: e => keys.delete(e.keyCode)},
        require: () => ({writeFileSync: (path, data) => { output = JSON.parse(data); }}),
        __vitaStressOpeningReady: true,
        __vitaResourceStressConfig: {enabled: true, output: 'test.json', saveId: 91, cycles: 3,
            troopId: 1, maps: [{map: 8, x: 1, y: 2}, {map: 9, x: 2, y: 3}],
            deadlineMs: 10000, firstBattleHoldMs: 200, battleHoldMs: 200, mapHoldMs: 200}});
    vm.runInContext(source, context);
    for (let i = 0; i < 150 && !(output && output.status !== 'running'); i++) {
        clock += 100; sm.updateMain(); await Promise.resolve(); await Promise.resolve();
    }
    assert.equal(keys.size, 0, 'native-style single-frame keys are released');
    assert.ok(output, 'probe publishes state');
    if (fault) {
        assert.equal(output.status, 'failed');
        assert.match(output.error, fault === 'save-reject' ? /disk full/ : fault === 'bad-load' ? /checkpoint restores/ :
            fault === 'battle-choice' ? /blocked by a choice/ : /save completed/);
    } else {
        assert.equal(output.status, 'complete-held-menu');
        assert.equal(output.cycle, 3); assert.equal(output.mapResults.length, 2);
        assert.equal(output.inputs, 5, 'both menu inputs and all three paused battle messages are consumed');
        assert.equal(transitions.filter(x => x === 'Scene_Battle').length, 3);
        assert.equal(map._id, 7); assert.equal(player.x, 3); assert.equal(gold, 25);
        assert.ok(output.checks.length < 40, 'render dwell does not grow assertion storage per frame');
    }
}
(async () => {
    await run('sync'); await run('promise'); await run('promise', 'save-reject');
    await run('sync', 'save-false'); await run('promise', 'bad-load');
    await run('promise', 'battle-choice');
    console.log('resource stress: MV sync, MZ async, save failure and restore mismatch checks passed');
})().catch(e => { console.error(e); process.exitCode = 1; });
