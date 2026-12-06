const assert = require('assert'), fs = require('fs'), vm = require('vm');
let builds = 0, draws = 0, direct = 0, clears = 0, restores = 0, fail = false;
function context(off) {
    return {globalCompositeOperation: 'source-over',
        setTransform() {}, save() {}, restore() { restores++; },
        clearRect() { clears++; }, fillRect() {},
        drawImage() { if (off && fail) throw Error('image failed'); if (off) builds++; else draws++; }};
}
function Layer() {
    this._elements = [[0,0,0,0,0,24,24], [-1,0,0,12,0,12,24]];
    this._images = [{}]; this._bitmaps = [{_baseTexture: {dirtyId: 0}}];
    this.visible = true; this.worldAlpha = 1;
    this.worldTransform = {a:1,b:0,c:0,d:1,tx:0,ty:0};
}
Layer.prototype._renderCanvas = function () { direct++; };
Layer.prototype.isReady = () => true;
Layer.prototype.destroy = function () { this.destroyed = true; };
const globals = {__vitaGpuCanvas: true, Tilemap: {Layer}, document: {createElement() {
    const c = context(true); return {width:0,height:0,getContext: () => c};
}}};
vm.runInNewContext(fs.readFileSync(__dirname + '/../../src/mz/mz_canvas_tiles.js', 'utf8'), globals);
const layer = new Layer(), renderer = {context: context(false)};
layer._renderCanvas(renderer); layer._renderCanvas(renderer);
assert.strictEqual(builds, 1); assert.strictEqual(draws, 2); assert.strictEqual(clears, 1);
// In-place geometry/source edits and moving layers must not show stale tiles.
layer._elements[0][1] = 24; layer._renderCanvas(renderer);
layer._bitmaps[0]._baseTexture.dirtyId++; layer._renderCanvas(renderer);
layer._images[0] = {}; layer._renderCanvas(renderer);
assert.strictEqual(builds, 4);
layer.worldTransform.tx = 42; layer._renderCanvas(renderer); assert.strictEqual(builds, 4);
layer.worldAlpha = 0.5; layer._renderCanvas(renderer);
layer.worldAlpha = 1; renderer.context.globalCompositeOperation = 'lighter'; layer._renderCanvas(renderer);
renderer.context.globalCompositeOperation = 'source-over'; layer.worldTransform.a = 2; layer._renderCanvas(renderer);
layer.worldTransform.a = 1; layer._elements[0][5] = 2048; layer._renderCanvas(renderer);
assert.strictEqual(direct, 4);
layer._elements[0][5] = 24; layer._elements[0][1]++; fail = true; layer._renderCanvas(renderer);
assert.strictEqual(direct, 5); assert.strictEqual(layer._vitaTileCache, null);
fail = false; layer._renderCanvas(renderer); assert.strictEqual(builds, 5);
const canvas = layer._vitaTileCache.canvas;
layer.destroy(); assert.strictEqual(layer._vitaTileCache, null);
assert.strictEqual(canvas.width, 24); assert.strictEqual(canvas.height, 24);
assert.strictEqual(layer.destroyed, true); assert.strictEqual(restores, draws);
const large = () => { const l = new Layer(); l._elements = [[0,0,0,0,0,1024,1024]]; return l; };
const big = [large(), large(), large()];
big.forEach(l => l._renderCanvas(renderer));
assert.ok(big[0]._vitaTileCache && big[1]._vitaTileCache);
assert.strictEqual(big[2]._vitaTileCache, undefined); // the third surface exceeds the shared 8 MiB limit
big[0].destroy(); big[2]._renderCanvas(renderer); assert.ok(big[2]._vitaTileCache);
big[1].destroy(); big[2].destroy();
vm.runInNewContext(fs.readFileSync(__dirname + '/../../src/mz/mz_canvas_tiles.js', 'utf8'), {});
// A cache hit still checks every field, without refetching the row for each one.
const stable = new Layer();
stable._images.push({});
stable._renderCanvas(renderer);
let rowReads = 0;
stable._vitaTileCache.elements = new Proxy(stable._vitaTileCache.elements, {
    get(target, key, receiver) {
        if (/^\d+$/.test(String(key))) rowReads++;
        return Reflect.get(target, key, receiver);
    }
});
stable._renderCanvas(renderer);
assert.ok(rowReads <= stable._elements.length, 'cache validation must fetch each saved row once');
stable.destroy();
for (let field = 0; field < 7; field++) {
    const changed = new Layer();
    changed._images.push({});
    changed._renderCanvas(renderer);
    const before = clears;
    changed._elements[0][field]++;
    changed._renderCanvas(renderer);
    assert.equal(clears, before + 1, 'in-place edit of tile field ' + field + ' must rebuild');
    assert.equal(changed._vitaTileCache.elements[0][field], changed._elements[0][field]);
    changed.destroy();
}
console.log('MZ tile cache invalidation, compositing fallback, bounds, recovery, and disposal PASS');
