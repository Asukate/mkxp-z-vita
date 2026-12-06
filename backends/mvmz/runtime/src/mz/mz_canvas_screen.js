// MZ's screen fade uses ColorFilter, which Pixi CanvasRenderer does not apply.
// Map/battle spritesets cover the viewport; a black overlay gives their screen
// brightness fade the same RGB attenuation. Message windows remain above it.
(function () {
    'use strict';
    // An inherited renderCanvas is looked up per call, so a faster
    // Container.renderCanvas installed later (pixi_walk_fast.js) is used.
    const own = Object.prototype.hasOwnProperty.call(Spriteset_Base.prototype, 'renderCanvas') ?
        Spriteset_Base.prototype.renderCanvas : null;
    const parent = Object.getPrototypeOf(Spriteset_Base.prototype);
    const render = function (renderer) {
        (own || parent.renderCanvas).call(this, renderer);
        if (!(renderer instanceof PIXI.CanvasRenderer) || !this.visible ||
            !this.renderable || this.worldAlpha <= 0) return;
        const brightness = Math.max(0, Math.min(255, $gameScreen.brightness()));
        if (brightness >= 255) return;
        // Batched sprite draws (pixi_walk_fast.js) must reach the screen first.
        if (window.__hrpgDrawFlush) window.__hrpgDrawFlush();
        const ctx = renderer.context, view = renderer.view;
        ctx.save();
        try {
            ctx.setTransform(1, 0, 0, 1, 0, 0);
            ctx.globalCompositeOperation = 'source-over';
            ctx.globalAlpha = (1 - brightness / 255) * this.worldAlpha;
            ctx.fillStyle = '#000000';
            ctx.fillRect(0, 0, view.width, view.height);
        } finally { ctx.restore(); }
    };
    // Flushes batched draws itself before touching the context.
    render.__hrpgBatchSafe = true;
    Spriteset_Base.prototype.renderCanvas = render;
})();
