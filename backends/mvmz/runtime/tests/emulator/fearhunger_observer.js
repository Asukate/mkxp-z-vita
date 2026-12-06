/* Test-profile plugin: observe real MV gameplay without changing game state. */
(function () {
    'use strict';
    var fs = require('fs'), frame = 0, tick = 0, last = 0, error = null;
    var caught = SceneManager.catchException;
    SceneManager.catchException = function (e) {
        error = String(e) + '\n' + String(e.stack || '');
        write();
        return caught.apply(this, arguments);
    };
    function write() {
        var sc = SceneManager._scene, p = globalThis.$gamePlayer;
        var message = globalThis.$gameMessage, map = globalThis.$gameMap;
        var windows = sc && sc._windowLayer ? sc._windowLayer.children : [];
        var interpreter = map && map._interpreter;
        fs.writeFileSync('ux0:/data/fear_state.json', JSON.stringify({
            tick: ++tick, frame: frame, error: error,
            scene: sc ? sc.constructor.name : 'none',
            ready: !!(sc && SceneManager._sceneStarted && !SceneManager.isSceneChanging() && !(sc._fadeDuration > 0)),
            stopped: !!SceneManager._stopped,
            map: map ? map.mapId() : 0,
            player: p ? {x:p.x, y:p.y, moving:p.isMoving(), movable:p.canMove(), transparent:p.isTransparent()} : null,
            brightness: globalThis.$gameScreen ? $gameScreen.brightness() : null,
            tone: globalThis.$gameScreen ? $gameScreen.tone() : null,
            pictures: globalThis.$gameScreen ? $gameScreen._pictures.filter(Boolean).map(function (p) {
                return {name:p.name(), opacity:p.opacity(), x:p.x(), y:p.y()};
            }) : [],
            keysDown: Object.keys(Input._currentState).filter(function (k) { return Input._currentState[k]; }),
            text: message ? message.allText() : '', choices: message ? message.choices() : [],
            paused: !!(sc && sc._messageWindow && sc._messageWindow.pause),
            event: interpreter ? {id:interpreter._eventId, index:interpreter._index, wait:interpreter._waitMode, running:interpreter.isRunning()} : null,
            windows: windows.filter(function (w) { return w.active && w.visible && typeof w.index === 'function'; }).map(function (w) {
                return {name:w.constructor.name, index:w.index(), open:w.openness,
                    cols:w.maxCols ? w.maxCols() : 1, list:w._list || [],
                    data:Array.isArray(w._data) ? w._data.map(function (d) { return d && (typeof d === 'string' ? d : d.id); }) : []};
            })
        }));
    }
    var update = SceneManager.updateMain;
    SceneManager.updateMain = function () {
        var value = update.apply(this, arguments); frame++;
        if (Date.now() - last >= 250) { last = Date.now(); write(); }
        return value;
    };
})();
