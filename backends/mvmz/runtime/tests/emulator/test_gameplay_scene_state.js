const assert = require('assert'), fs = require('fs'), vm = require('vm');
let clock = 2000, state;
const scene = {constructor: {name:'Scene_Title'}, _fadeDuration:0,
    _windowLayer: {children:[]}};
const sm = {_scene:scene, _sceneStarted:true, isSceneChanging: () => false,
    updateMain() {}, catchException() {}};
const context = {SceneManager:sm, Scene_Map:function(){}, Scene_Gameover:function(){},
    BattleManager:{startAction(){},endBattle(){}}, Input:{_currentState:{}},
    Date:{now: () => clock}, require: () => ({writeFileSync(path, json) {state = JSON.parse(json);}})};
vm.runInNewContext(fs.readFileSync(__dirname + '/mz_gameplay_probe.js','utf8'), context);
sm.updateMain(); assert.strictEqual(state.ready, true); // MV's manager-owned started flag
clock += 500; scene._fadeDuration = 1;
sm.updateMain(); assert.strictEqual(state.ready, false); // MV has no isFading method
clock += 500; sm._sceneStarted = false; scene.isStarted = () => true; scene.isFading = () => false;
sm.updateMain(); assert.strictEqual(state.ready, true); // MZ owns readiness on the scene
clock += 500; scene.isFading = () => true;
sm.updateMain(); assert.strictEqual(state.ready, false);
assert.strictEqual(state.error, null);
console.log('MV/MZ scene start and fade readiness PASS');
