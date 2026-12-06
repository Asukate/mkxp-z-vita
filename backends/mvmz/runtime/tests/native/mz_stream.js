// Run against an imported MZ rmmz_core.js; no engine source is bundled here.
const fs = require("node:fs");
const vm = require("node:vm");
const assert = require("node:assert/strict");
const core = fs.readFileSync(process.argv[2], "utf8");
const begin = core.indexOf("function WebAudio()");
const end = core.indexOf("function Video()", begin);
assert(begin >= 0 && end > begin);
const adapter = fs.readFileSync(require("node:path").join(__dirname,
    "../../src/mz/mz_webaudio_stream.js"), "utf8");
function environment(customLoader) {
    let next = 1;
    const live = new Set();
    class Audio {
        load() {
            this.__streamId = next++;
            live.add(this.__streamId);
            this.readyState = this.src.includes("missing") ? 0 : 4;
            this.duration = 517.55;
            this.__nativeSampleRate = 44100;
            this.__nativeLoopStart = 1;
            this.__nativeLoopLength = 516.55;
        }
        dispose() { live.delete(this.__streamId); this.__streamId = 0; }
        play() { this.played = true; }
    }
    const context = vm.createContext({Audio, console, setTimeout, clearTimeout,
        Utils: {canPlayOgg: () => true, hasEncryptedAudio: () => true, isLocal: () => true}});
    context.window = context;
    vm.runInContext(core.slice(begin, end), context);
    const w = context.WebAudio;
    function gainNode() {
        return {connect() {}, gain: {value: 1,
            setValueAtTime(v) { this.value = v; },
            linearRampToValueAtTime(v) { this.value = v; }}};
    }
    w._context = {currentTime: 0, createGain: gainNode,
        createPanner: () => ({connect() {}, setPosition() {}})};
    w._masterGainNode = gainNode();
    let shortLoads = 0;
    w.prototype._startXhrLoading = () => shortLoads++;
    vm.runInContext(adapter, context);
    if (customLoader) w.prototype._startLoading = customLoader;
    return {context, w, live, shortLoads: () => shortLoads};
}
const {context, w, live, shortLoads} = environment();
assert.equal(context.__vitaInstallMzAudioStreams(), true);
const bgm = new w("audio/bgm/SafePlace.ogg");
assert.equal(bgm.isReady(), true);
assert.equal(bgm._vitaAudio.src, "audio/bgm/SafePlace.ogg_");
assert.equal(bgm._buffers.length, 0);
bgm.volume = 0.7;
bgm.play(true, 60);
assert.equal(bgm.seek(), 60);
assert.equal(bgm._vitaAudio.played, true);
assert.equal(bgm._vitaAudio.__nativeGain.value, 0.7);
assert.equal(bgm._vitaAudio.__nativeMasterGain, w._masterGainNode.gain);
bgm._vitaAudio.__nativeGain.linearRampToValueAtTime(0.25, 1);
assert.equal(bgm._gainNode.gain.value, 0.25);
let stopped = 0;
bgm.addStopListener(() => stopped++);
bgm.stop();
assert.equal(stopped, 1);
assert.equal(live.size, 0);
bgm.play(true, 12);
assert.equal(live.size, 1);
bgm.clear();
assert.equal(live.size, 0);
const me = new w("audio/me/Victory.ogg");
me.play(false, 0);
me._vitaAudio.onended();
assert.equal(me.isPlaying(), false);
assert.equal(live.size, 0);
const se = new w("audio/se/Click.ogg");
assert.equal(shortLoads(), 1);
const missing = new w("audio/bgm/missing.ogg");
assert.equal(missing.isError(), true);
missing.destroy();
const custom = function() {};
const guarded = environment(custom);
assert.equal(guarded.context.__vitaInstallMzAudioStreams(), false);
assert.equal(guarded.w.prototype._startLoading, custom);
console.log("MZ stream lifecycle/custom-loader PASS");
