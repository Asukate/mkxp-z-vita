const assert = require('assert');
const fs = require('fs');
const vm = require('vm');
let clock = 2000, writes = [], nested = false, fail = false;
function Renderer() {}
Renderer.prototype.render = function () {
    clock += 4;
    if (fail) throw Error('render failed');
    if (!nested) {
        nested = true; this.render(); nested = false;
    }
    return 'render value';
};
const sm = {
    _scene: {_started: true, constructor: {name: 'Scene_Map'}, isFading: () => false},
    isSceneChanging: () => false,
    updateScene: function () { assert.strictEqual(this, sm); clock += 3; return 'logic value'; }
};
const ctx = {SceneManager: sm, PIXI: {CanvasRenderer: Renderer},
    Date: {now: () => clock}, $gameMap: {mapId: () => 2},
    $gamePlayer: {isTransferring: () => false},
    require: () => ({writeFileSync: (path, value) => writes.push(JSON.parse(value))})};
vm.runInNewContext(fs.readFileSync(__dirname + '/canvas_timing_probe.js', 'utf8'), ctx);
assert.strictEqual(sm.updateScene(), 'logic value');
assert.strictEqual(new Renderer().render(), 'render value');
let b = writes[0].buckets[0];
assert.strictEqual(b.logicCalls, 1); assert.strictEqual(b.logicMs, 3);
assert.strictEqual(b.renderCalls, 1); assert.strictEqual(b.renderMs, 8);
fail = true; assert.throws(() => new Renderer().render(), /render failed/);
fail = false; clock += 1100;
new Renderer().render();
b = writes[1].buckets[0];
assert.strictEqual(b.renderCalls, 3); assert.strictEqual(b.renderMs, 20);
assert.strictEqual(writes.length, 2); // bounded output, including recovery after a thrown render
console.log('Canvas phase timing accounting PASS');
