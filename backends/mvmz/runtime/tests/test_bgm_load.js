// node tests/test_bgm_load.js /path/to/MV/www/js
// Exercise the embedded stock WebAudio patch with the user's installed engine.
// Native loading completes manually to cover stop and replacement races.
'use strict';
const fs = require('fs'), vm = require('vm'), assert = require('assert');
const read = name => fs.readFileSync(name, 'utf8');
function section(s, from, to) {
    const start = s.indexOf(from), end = s.indexOf(to, start);
    assert(start >= 0 && end > start);
    return s.slice(start, end);
}
const dir = process.argv[2];
const core = section(read(dir+'/rpg_core.js'), 'function WebAudio()', 'function Html5Audio()');
const manager = section(read(dir+'/rpg_managers.js'), 'function AudioManager()', 'function SoundManager()');
const main = read(__dirname+'/../src/vita_main.cpp');
const patch = section(main.slice(main.indexOf('static bool installVitaStockWebAudioStreamPatch() {')),
                      '(function() {', ')JS"');
let asyncEnabled = true;
class Audio {
    constructor() { this.paused = true; this.plays = 0; this.events = {}; }
    addEventListener(k, f) { this.events[k] = f; }
    __loadBgm() { this.queued = asyncEnabled; return this.queued; }
    load() { this.duration = 73; this.__nativeLoopStart = 3; this.__nativeLoopLength = 66; this.events.loadeddata(); }
    play() { this.paused = false; this.plays++; }
    pause() { this.paused = true; }
}
const scope = {Audio, console, clearTimeout, Decrypter: {
    hasEncryptedAudio: true, extToEncryptExt: s => s.replace(/\.ogg$/, '.rpgmvo')
}};
scope.window = scope;
vm.createContext(scope);
vm.runInContext(core + '\n' + manager, scope);
const {WebAudio, AudioManager: am} = scope, p = WebAudio.prototype;
WebAudio._initialized = true;
WebAudio._context = {currentTime: 1};
am.shouldUseHtml5Audio = () => false;
am.audioFileExt = () => '.ogg';
scope.__vitaStockWebAudioHooks = {load: p._load, xhr: p._onXhrLoad, loading: p._loading};
vm.runInContext(patch, scope);
function start(name) {
    am.playBgm({name, volume: 80, pitch: 110, pan: 0}, 5);
    return am._bgmBuffer._vitaNativeAudio;
}
const first = start('one');
assert(first.queued && !am._bgmBuffer.isReady());
const second = start('two');
second.load(); first.load();
assert.strictEqual(first.plays, 0);
assert.strictEqual(second.plays, 1);
assert(second.loop && am._bgmBuffer.isReady() && am._bgmBuffer.isPlaying());
assert.strictEqual(second.currentTime, 5);
assert.strictEqual(second.playbackRate, 1.1);
assert.strictEqual(am._bgmBuffer._loopStart, 3);
assert.strictEqual(am._bgmBuffer._loopLength, 66);
const stopped = start('three');
am.stopBgm(); stopped.load();
assert.strictEqual(stopped.plays, 0);
const cleared = start('four');
am._bgmBuffer.clear(); cleared.load(); cleared.events.error();
assert(!am._bgmBuffer.isReady() && !am._bgmBuffer._hasError && !cleared.plays);
const faded = start('five');
am._bgmBuffer.fadeOut(1); faded.load();
assert.strictEqual(faded.plays, 0);
const broken = start('six');
broken.events.error();
assert(am._bgmBuffer._hasError && !broken.plays);
for (const folder of ['me','bgs']) {
    const w = new WebAudio('audio/'+folder+'/sync.ogg');
    assert(w.isReady() && !w._vitaNativeAudio.queued);
}
asyncEnabled = false;
assert.strictEqual(start('sync').plays, 1);
console.log('PASS replacement, metadata, loop, offset, pitch, stop, clear, fade, error and fallback');
