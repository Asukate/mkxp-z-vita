// Exercise the stock window child loop with and without Olivia filter activity.
// Run with node tests/test_olivia_window_children.js from backends/mvmz/runtime.
'use strict';
const assert = require('assert').strict;
const fs = require('fs');
const vm = require('vm');
const source = fs.readFileSync(require('path').resolve(__dirname, '../src/mv_logic_fast.js'), 'utf8');
const from = source.indexOf('    var loopFastCount = 0;');
const to = source.indexOf("    if (typeof WindowLayer === 'function'", from);
assert(from >= 0 && to > from);

function Sprite() { this.children = []; }
function Window() { this.children = []; this.active = true; this._animationCount = 0; }
const Olivia = { HorrorEffects: { ___Sprite_update___: function() {
    this.children.forEach(function(child) { if (child.update) { child.update(); } });
} } };
Sprite.prototype.update = function() {
    this.synchronizeHorrorFiltersWithSource();
    Olivia.HorrorEffects.___Sprite_update___.call(this);
    this.updateHorrorEffects();
};
const log = [];
Sprite.prototype.synchronizeHorrorFiltersWithSource = function() { log.push('sync'); };
Sprite.prototype.updateHorrorEffects = function() { log.push('fx'); };
Window.prototype.update = function() {
    if (this.active) { this._animationCount++; }
    this.children.forEach(function(child) { if (child.update) { child.update(); } });
};
const prior = Window.prototype.update;
const srcLet = fn => String(fn).replace(/\s+/g, '');
vm.runInNewContext(source.slice(from, to), { Sprite, Window, Olivia, srcLet });
assert.notEqual(Window.prototype.update, prior);
const w = new Window();
function check(fields, expected) {
    const s = Object.defineProperties(new Sprite(), Object.getOwnPropertyDescriptors(fields));
    const count = w._animationCount;
    w.children = [s];
    log.length = 0;
    w.update();
    assert.deepEqual(log, expected);
    assert.equal(w._animationCount, count + Number(w.active));
}
check({}, []);
check({_horrorFilters: {}}, []);
check({_horrorFiltersSource: {}}, ['sync', 'fx']);
for (const key of ['noiseFilter', 'glitchFilter', 'tvFilter']) {
    check({_horrorFilters: {[key]: {}}}, ['sync', 'fx']);
}
w.active = false;
check({children: [{update() { log.push('child'); }}]}, ['child']);
check({update() { log.push('custom'); }, get _horrorFilters() { throw Error('unexpected filter access'); }}, ['custom']);
check({synchronizeHorrorFiltersWithSource() { log.push('custom'); }}, ['custom', 'fx']);
check({updateHorrorEffects() { log.push('custom'); }}, ['sync', 'custom']);
console.log('Olivia window sprite checks passed');
