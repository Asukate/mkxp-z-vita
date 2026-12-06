// HardRPG: free a TilingSprite's old pattern canvas as soon as it is replaced.
//
// On the canvas renderer, Pixi's TilingSprite._renderCanvas makes a new
// canvas (the texture frame's size) and pattern every time the sprite's
// texture frame or tint changes, and drops the old one. Animated parallax
// layers (Look Outside's GALV layers) do that every few frames: ~64 dead
// 1200x480 canvases on one map. A browser frees them at once; V8 keeps them
// until its next full GC, which costs about a second on the Vita, so they
// piled up until the game ran out of memory.
//
// Only the canvas this sprite's own previous pattern was made from is
// released, after the new pattern is in place. A released canvas stays a
// valid blank 1x1 canvas, so a late use draws nothing instead of failing.
(function() {
    if (typeof PIXI === 'undefined' || !PIXI.TilingSprite) return;
    var proto = PIXI.TilingSprite.prototype;
    var render = proto._renderCanvas, destroy = proto.destroy;
    if (typeof render !== 'function') return;
    var stats = window.__hrpgPatternRelease = { released: 0, direct: 0 };

    function release(pattern, keep) {
        if (!pattern || pattern.__hrpgDirectSource) return;
        var canvas = pattern.__patternSource;
        if (!canvas || canvas === keep || canvas.__hrpgShared || typeof canvas.__hrpgRelease !== 'function') return;
        if (canvas.__hrpgRelease()) stats.released++;
    }

    proto._renderCanvas = function(renderer) {
        var tex = this._texture;
        if (!tex || !tex.baseTexture || !tex.baseTexture.valid ||
            this._width <= 0 || this._height <= 0) return;
        var bt = tex.baseTexture, fr = tex._frame, res = bt.resolution || 1;
        if (!fr || fr.width <= 0 || fr.height <= 0) return;
        var before = this._canvasPattern;
        if (this._textureID !== tex._updateID || this._cachedTint !== this.tint) {
            if (this.tint === 0xFFFFFF && fr.x === 0 && fr.y === 0) {
                var src = bt.getDrawableSource ? bt.getDrawableSource() : bt.source;
                if (src && src.width > 0 && src.height > 0 &&
                    src.width <= 2048 && src.height <= 2048 &&
                    fr.width * res === src.width && fr.height * res === src.height) {
                    var pat = renderer.context.createPattern(src, 'repeat');
                    if (pat) {
                        pat.__hrpgDirectSource = true;
                        this._textureID = tex._updateID;
                        this._cachedTint = this.tint;
                        this._canvasPattern = pat;
                        if (before && before !== pat) release(before, pat.__patternSource);
                        before = pat;
                        stats.direct++;
                    }
                }
            }
        }
        var result = render.call(this, renderer);
        var after = this._canvasPattern;
        if (before && after !== before)
            release(before, after && after.__patternSource);
        return result;
    };
    if (typeof destroy === 'function') {
        proto.destroy = function(options) {
            var pattern = this._canvasPattern;
            var result = destroy.call(this, options);
            release(pattern, null);
            this._canvasPattern = null;
            return result;
        };
    }
    console.log('[pattern-release] on');
})();
