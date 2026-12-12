// Exercise the event grid independently of a renderer or game assets.
// Run with node tests/test_event_grid.js from backends/mvmz/runtime.
'use strict';
const assert = require('assert').strict;
const fs = require('fs');
const vm = require('vm');
const source = fs.readFileSync(require('path').resolve(__dirname, '../src/mv_logic_fast.js'), 'utf8');
const start = source.indexOf('        var gridByMap = new WeakMap();');
const end = source.indexOf('        var evXySrc = ', start);
assert(start >= 0 && end > start);
function Character(x, y) { this._x = x; this._y = y; }
Character.prototype.locate = function(x, y) { this._x = x; this._y = y; };
const env = {
    cbP0: Character.prototype,
    geProto0: null,
    Graphics: {frameCount: 0},
    $dataMap: {width: 5, height: 3}
};
vm.runInNewContext(source.slice(start, end), env);
const a = new Character(1, 1);
const b = new Character(1, 1);
const c = new Character(1.5, 0);
const map = {_events: [null, a, b, null, c]};
function verify() {
    const grid = env.ensureGrid(map);
    const byKey = new Map();
    const events = map._events.filter(Boolean);
    events.forEach(ev => {
        const x = ev._x, y = ev._y, w = grid.w;
        const k = Number.isInteger(x) && Number.isInteger(y) && x >= 0 && y >= 0 &&
            x < w && y < grid.h ? x + y * w : -1;
        if (!byKey.has(k)) byKey.set(k, []);
        byKey.get(k).push(ev);
    });
    for (let k = -1; k < grid.w * grid.h; k++) {
        const bucket = k < 0 ? grid.oob : grid.g[k];
        const actual = Array.isArray(bucket) ? bucket : bucket ? [bucket] : [];
        const expected = byKey.get(k) || [];
        assert.equal(actual.length, expected.length);
        expected.forEach(ev => assert(actual.includes(ev)));
    }
}
verify();
a.locate(2, 1); // Movement hooks synchronize even within the same frame.
verify();
a._x = 1; // A script may write coordinates without calling a movement hook.
env.Graphics.frameCount++;
verify();
b.locate(-1, 1);
verify();
c.locate(1, 1);
verify();
map._events.push(new Character(3, 2));
verify();
[map._events[1], map._events[2]] = [b, a];
env.Graphics.frameCount++;
verify();
for (let i = 0; i < 1000; i++) {
    const ev = [a, b, c][i % 3];
    if (i % 7 === 0) ev.locate(i % 5, i % 3);
    else { ev._x = i % 6 - 1; ev._y = i % 9 === 0 ? 0.5 : i % 3; }
    env.Graphics.frameCount++;
    verify();
}
env.$dataMap.width++;
verify();
map._events = map._events.slice();
verify();
assert.equal(JSON.stringify(map).includes('entries'), false);
console.log('Event grid movement and identity checks passed');
