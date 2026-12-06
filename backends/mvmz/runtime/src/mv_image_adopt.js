// HardRPG: let a big loaded Bitmap use its image's own canvas.
//
// The first access to bitmap.canvas / .context (blt, getPixel, a sprite's
// tint flash, ...) makes stock MV create a second canvas the size of the
// image and copy the image into it. Our Image already holds its pixels in a
// native canvas (Image.__canvas), so for a big sheet (F&H's 2074x1382 side
// view battlers) that copy is 11 MB of GPU or heap memory for nothing, and on
// a fragmented heap the copy itself ran the Vita out of memory.
//
// Sharing is safe: the image canvas belongs to that Image alone, and an Image
// put back in Bitmap._reuseImages gets a new canvas object when its src is set
// again, so the bitmap keeps its pixels. Applied only while _createCanvas is
// still the stock one (checked at the first Scene_Boot start, after plugins).
(function() {
    if (typeof Bitmap === 'undefined' || typeof Scene_Boot === 'undefined') return;
    var stock = Bitmap.prototype._createCanvas;
    var kMinPixels = 131072;
    var stats = window.__hrpgImageAdopt = { adopted: 0 };

    function adopt(bitmap) {
        var image = bitmap._image;
        if (!image || bitmap.__canvas) return false;
        var canvas = image.__canvas;
        if (!canvas || typeof canvas.getContext !== 'function') return false;
        var w = image.width | 0, h = image.height | 0;
        if (w * h < kMinPixels || canvas.width !== w || canvas.height !== h) return false;
        bitmap.__canvas = canvas;
        bitmap.__context = canvas.getContext('2d');
        bitmap._createBaseTexture(canvas);
        bitmap._setDirty();
        stats.adopted++;
        if (stats.adopted <= 20)
            console.log('[img-adopt] ' + w + 'x' + h + ' ' + (bitmap._url || ''));
        return true;
    }

    // Checked once, after plugins load: at SceneManager.run and as fallback at
    // Scene_Boot.start (handles splash-screen plugins that replace Scene_Boot.start).
    function applyOnce() {
        if (Bitmap.__hrpgAdoptApplied) return;
        Bitmap.__hrpgAdoptApplied = true;
        if (Bitmap.prototype._createCanvas === stock) {
            Bitmap.prototype._createCanvas = function(width, height) {
                if (width === undefined && height === undefined && adopt(this)) return;
                return stock.call(this, width, height);
            };
            console.log('[img-adopt] on');
        } else {
            console.log('[img-adopt] off: _createCanvas replaced by a plugin');
        }
    }
    if (typeof SceneManager !== 'undefined' && typeof SceneManager.run === 'function') {
        var run = SceneManager.run;
        SceneManager.run = function() {
            applyOnce();
            return run.apply(this, arguments);
        };
    }
    var bootStart = Scene_Boot.prototype.start;
    Scene_Boot.prototype.start = function() {
        applyOnce();
        return bootStart.apply(this, arguments);
    };
})();
