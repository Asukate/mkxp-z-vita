const assert = require("node:assert/strict");
const fs = require("node:fs");
const vm = require("node:vm");
const path = require("node:path");

// MZ's static Input API is a function, not a plain object.
function Input() {}
Input._currentState = {ok: true, down: false};
let output;
let now = 1000;
const context = vm.createContext({
    Input,
    Date: {now: () => now},
    console,
    SceneManager: {updateMain() {}, _scene: {
        _started: true, isFading: () => false,
        constructor: {name: "Scene_Title"}
    }},
    require: () => ({writeFileSync: (_file, text) => { output = text; }})
});
vm.runInContext(fs.readFileSync(path.join(__dirname, "lookoutside_observer.js"), "utf8"), context);
context.SceneManager.updateMain();
assert.deepEqual(JSON.parse(output).keysDown, ["ok"]);
Input._currentState.ok = false;
now += 300;
context.SceneManager.updateMain();
assert.deepEqual(JSON.parse(output).keysDown, []);
context.SceneManager._scene.isFading = () => true;
now += 300;
context.SceneManager.updateMain();
assert.equal(JSON.parse(output).ready, false);
// Retaining a map while a menu is open must not run gameplay pathfinding.
let paths = 0;
context.$gamePlayer = {
    x: 8, y: 9, _direction: 2, isMoving: () => false, canMove: () => true,
    findDirectionTo: () => { paths++; return 2; }
};
context.$gameMap = {
    _mapId: 2, event: () => null, events: () => [], _interpreter: null
};
context.SceneManager._scene = {
    _started: true, isFading: () => false, constructor: {name: "Scene_Menu"}
};
now += 300;
context.SceneManager.updateMain();
assert.equal(paths, 0, "menu observation must not calculate navigation paths");
context.SceneManager._scene.constructor.name = "Scene_Map";
now += 300;
context.SceneManager.updateMain();
assert.equal(paths, 3, "the autoplay map route still receives its navigation guides");
context.SceneManager._scene.isFading = () => true;
now += 300;
context.SceneManager.updateMain();
assert.equal(paths, 3, "transition observation must not calculate navigation paths");
console.log("observer static Input/release/fade PASS");
