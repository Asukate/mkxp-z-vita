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
