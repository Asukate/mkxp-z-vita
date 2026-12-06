/* Isolated test fixture only. Aggregate phase timing; never log per frame. */
(function () {
    const fs = require('fs'), buckets = Object.create(null);
    let lastWrite = 0, renderDepth = 0;
    function bucket() {
        const scene = SceneManager._scene;
        const name = scene ? scene.constructor.name : 'none';
        const map = name === 'Scene_Map' && globalThis.$gameMap ? $gameMap.mapId() : 0;
        const steady = scene && scene._started && !SceneManager.isSceneChanging() &&
            (!scene.isFading || !scene.isFading()) &&
            !(globalThis.$gamePlayer && $gamePlayer.isTransferring());
        const key = name + ':' + map + ':' + (steady ? 'steady' : 'transition');
        return buckets[key] || (buckets[key] = {
            scene: name, map: map, steady: !!steady,
            logicCalls: 0, logicMs: 0, renderCalls: 0, renderMs: 0,
            first: Date.now(), last: Date.now()
        });
    }
    const update = SceneManager.updateScene;
    SceneManager.updateScene = function () {
        const b = bucket(), start = Date.now();
        try { return update.apply(this, arguments); }
        finally { b.logicCalls++; b.logicMs += Date.now() - start; b.last = Date.now(); }
    };
    const render = PIXI.CanvasRenderer.prototype.render;
    PIXI.CanvasRenderer.prototype.render = function () {
        // Snapshots can recursively render. Charge their cost to the outer render.
        if (renderDepth) return render.apply(this, arguments);
        const b = bucket(), start = Date.now(); renderDepth++;
        try { return render.apply(this, arguments); }
        finally {
            renderDepth--; b.renderCalls++; b.renderMs += Date.now() - start; b.last = Date.now();
            if (b.last - lastWrite >= 1000) {
                lastWrite = b.last;
                fs.writeFileSync('ux0:/data/canvas_timing.json', JSON.stringify({
                    clock: 'Date.now milliseconds', time: b.last,
                    buckets: Object.values(buckets)
                }));
            }
        }
    };
})();
