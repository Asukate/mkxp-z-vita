// Exercises the installed adapter against real, unmodified MZ animation code.
// node tests/native/mz_animation_timing.js /path/to/game/js
const assert=require('node:assert/strict'),fs=require('node:fs'),vm=require('node:vm'),path=require('node:path');
const js=process.argv[2];
if (!js) throw Error('Pass the directory containing stock rmmz_sprites.js and rmmz_managers.js');
function section(file,begin,end) {
    const source=fs.readFileSync(path.join(js,file),'utf8');
    const start=source.indexOf(begin),stop=source.indexOf(end,start+begin.length);
    assert(start>=0 && stop>start);
    return source.slice(start,stop);
}
const context=vm.createContext({console,require,Promise});
vm.runInContext(`
globalThis.window=globalThis;
Array.prototype.clone=function(){return this.slice();};
function Sprite(){};Sprite.prototype.initialize=function(){};Sprite.prototype.update=function(){};
Sprite.prototype.destroy=function(){};
const Graphics={effekseer:null};
const Utils={canUseWebGL:()=>false,isMobileDevice:()=>true,encodeURI:encodeURIComponent};
const sounds=[],flashes=[];
const AudioManager={playSe:se=>sounds.push(se.name)};
const PIXI={CanvasRenderer:function(){}};
const Tilemap={Layer:function(){}};function WindowLayer(){};
const document={fonts:{},body:{}};
globalThis.location={href:'file:///index.html'};
globalThis.__vitaMzFileStore={create:()=>({keysSync:()=>[]}),driver:{}};
const localforage={config:()=>({}),_driverSet:Promise.resolve(),defineDriver:()=>Promise.resolve(),setDriver:()=>Promise.resolve(),ready:()=>Promise.resolve()};
const StorageManager={};
`,context);
vm.runInContext(section('rmmz_managers.js','function EffectManager()','function AudioManager()'),context);
vm.runInContext(section('rmmz_sprites.js','function Sprite_Animation()','function Sprite_AnimationMV()'),context);
const runCase=`
sounds.length=0;flashes.length=0;
(function(){
const previous={active:true,isPlaying(){return this.active;}};
const target={setBlendColor:color=>flashes.push(color.slice())};
const animation={effectName:'MissingNativeRenderer',scale:100,speed:100,rotation:{x:0,y:0,z:0},
 soundTimings:[{frame:1,se:{name:'first'}},{frame:4,se:{name:'last'}}],
 flashTimings:[{frame:2,color:[255,0,0,200],duration:3}]};
const sprite=new Sprite_Animation();
sprite.setup([target],animation,true,2,previous);
globalThis.result={setupPlaying:sprite.isPlaying()};
sprite.update();sprite.update();sprite.update();
result.waited=(!sprite._started && sounds.length===0);
previous.active=false;
const timeline=[];
for(let i=0;i<10 && sprite.isPlaying();i++){sprite.update();timeline.push({frame:sprite._frameIndex,playing:sprite.isPlaying()});}
result.sounds=sounds.slice();result.flashes=flashes.slice();result.timeline=timeline;
result.finished=!sprite.isPlaying();result.frame=sprite._frameIndex;
})();
`;
vm.runInContext(runCase,context);
const stock=JSON.parse(JSON.stringify(context.result));
vm.runInContext(fs.readFileSync(path.join(__dirname,'../../src/mz/mz_adapter_late.js'),'utf8'),context);
vm.runInContext(runCase,context);
const result=JSON.parse(JSON.stringify(context.result));
assert.equal(result.setupPlaying,true,'MZ animation must retain its timing lifecycle without particles');
assert.deepEqual(result,stock,'adapter preserves this MZ version’s stock timing and ordering');
assert.deepEqual(result.sounds,['first','last'],'each scheduled sound runs once');
assert.equal(result.flashes.length,3,'flash duration is retained');
assert.equal(result.finished,true,'animation eventually releases battle/event waits');
assert(result.frame>=5,'completion follows the final timing and flash');
console.log('MZ stock animation delay, ordering, sound/flash timing and completion PASS');
