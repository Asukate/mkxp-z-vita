/* Avoid redundant depth sorting in RPG Maker MV/MZ tile maps.
 * Load after the engine scripts, before game plugins register their hooks.
 */
(function () {
    'use strict';
    const tp = Tilemap.prototype, sort = tp._sortChildren, compare = tp._compareChildOrder;
    const arraySort = Array.prototype.sort;
    tp._sortChildren = function () {
        const children = this.children;
        if (this._compareChildOrder !== compare || children.sort !== arraySort)
            return sort.apply(this, arguments);
        let pz, py, pi;
        for (let i = 0; i < children.length; i++) {
            const child = children[i], z = child.z, y = child.y, id = child.spriteId;
            // Non-numeric keys can make the stock comparator non-transitive.
            if (typeof z !== 'number' || z !== z || typeof y !== 'number' || y !== y ||
                (i && (pz > z || (pz === z && py > y))))
                return sort.apply(this, arguments);
            if (i && pz === z && py === y) {
                // Layers with no spriteId compare as equal at the same depth.
                // Mixed groups and explicit ID properties keep the stock path.
                const missingIds = pi === undefined && id === undefined &&
                    !('spriteId' in children[i - 1]) && !('spriteId' in child);
                if (!missingIds && (typeof pi !== 'number' || pi !== pi ||
                    typeof id !== 'number' || id !== id || pi > id))
                    return sort.apply(this, arguments);
            }
            pz = z; py = y; pi = id;
        }
    };
    tp._sortChildren.__hrpgSortHelper = true;

    // Pre-register every enabled plugin's parameters before PluginManager.setup
    // evaluates any script. In Chromium/NW.js, <script> tags execute after the
    // setup loop finishes, so multi-part plugins (e.g. Part 1 reading Part 2's
    // parameters at eval time) expect all parameters to be populated up front.
    if (typeof PluginManager !== 'undefined' &&
        typeof PluginManager.setup === 'function' &&
        typeof PluginManager.setParameters === 'function') {
        const origSetup = PluginManager.setup;
        const extract = (typeof Utils !== 'undefined' && typeof Utils.extractFileName === 'function')
            ? Utils.extractFileName.bind(Utils)
            : function (name) { return name; };
        PluginManager.setup = function (plugins) {
            if (Array.isArray(plugins)) {
                const seen = new Set();
                for (let i = 0; i < plugins.length; i++) {
                    const p = plugins[i];
                    if (p && p.status && p.name) {
                        const key = extract(p.name);
                        if (!seen.has(key)) {
                            seen.add(key);
                            this.setParameters(key, p.parameters);
                        }
                    }
                }
            }
            return origSetup.apply(this, arguments);
        };
    }
})();

/* Event loops that only wait for a button or a switch.
 * "Loop { If OK is pressed: Break Loop }" with no Wait inside runs until
 * checkFreeze stops it: 100,000 commands every frame. A PC browser does that
 * in a few milliseconds; the Vita needs seconds per frame, so the game looks
 * frozen and a short button press is lost (Escaped Chasm, issue 64).
 * When the body only reads state (conditional branches other than Script,
 * comments, Break Loop), nothing it reads can change before the next frame,
 * so running it once per frame gives the same result as running it 100,000
 * times. Such a loop yields at Repeat Above.
 */
(function () {
    'use strict';
    if (typeof Game_Interpreter === 'undefined') return;
    const proto = Game_Interpreter.prototype, repeat = proto.command413;
    if (typeof repeat !== 'function') return;
    // 0 end, 108/408 comment, 111 branch, 411 else, 412 end branch, 113 break, 112 loop.
    const READ_ONLY = new Set([0, 108, 408, 111, 411, 412, 113, 112]);
    const pureLoops = new WeakMap();   // list -> Map(loop index -> bool)

    function readOnlyBody(list, start) {
        const loop = list[start];
        if (!loop || loop.code !== 112) return false;
        for (let i = start + 1; i < list.length; i++) {
            const c = list[i];
            if (!c) return false;
            if (c.code === 413 && c.indent === loop.indent) return true;
            if (!READ_ONLY.has(c.code)) return false;
            if (c.code === 111 && (!c.parameters || c.parameters[0] === 12)) return false;
        }
        return false;
    }

    proto.command413 = function () {
        const result = repeat.apply(this, arguments);
        const list = this._list, index = this._index;
        if (!result || !Array.isArray(list)) return result;
        let known = pureLoops.get(list);
        if (!known) pureLoops.set(list, known = new Map());
        let pure = known.get(index);
        if (pure === undefined) known.set(index, pure = readOnlyBody(list, index));
        // false ends this frame's update; the loop resumes at its start next frame.
        return pure ? false : result;
    };
})();
